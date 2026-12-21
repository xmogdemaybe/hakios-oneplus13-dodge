/*
 * HakiosGPU memory management, buffer pools, and deferred BO teardown.
 *
 * Included by BoardGPU.cpp after HakiosGPUUserClient declaration.
 */

static inline bool
gpuGarbageAny(const struct gpu_garbage * garbage)
{
	return garbage != NULL && (garbage->nmaps != 0 || garbage->nmems != 0 || garbage->nsurfs != 0);
}

static inline bool
gpuGarbageNearFull(const struct gpu_garbage * garbage)
{
	return garbage != NULL &&
	    (garbage->nmaps >= GPU_GARBAGE_CAP - 1 ||
	    garbage->nmems >= GPU_GARBAGE_CAP - 1 ||
	    garbage->nsurfs >= GPU_GARBAGE_CAP - 1);
}

static inline bool
gpuGarbageFull(const struct gpu_garbage * garbage)
{
	return garbage != NULL &&
	    (garbage->nmaps >= GPU_GARBAGE_CAP ||
	    garbage->nmems >= GPU_GARBAGE_CAP ||
	    garbage->nsurfs >= GPU_GARBAGE_CAP);
}

static void
gpuGarbageReleaseMap(struct gpu_garbage * garbage, IOMemoryMap * map)
{
	if (map == NULL) {
		return;
	}
	if (garbage != NULL && garbage->nmaps < GPU_GARBAGE_CAP) {
		garbage->maps[garbage->nmaps++] = map;
		return;
	}
	map->release();
}

static void
gpuGarbageReleaseMemory(struct gpu_garbage * garbage, IOMemoryDescriptor * memory)
{
	if (memory == NULL) {
		return;
	}
	if (garbage != NULL && garbage->nmems < GPU_GARBAGE_CAP) {
		garbage->mems[garbage->nmems++] = memory;
		return;
	}
	memory->release();
}

static void
gpuGarbageDropSurface(struct gpu_garbage * garbage, MiniIOSurface * surface)
{
	if (surface == NULL) {
		return;
	}
	if (garbage != NULL && garbage->nsurfs < GPU_GARBAGE_CAP) {
		garbage->surfs[garbage->nsurfs++] = surface;
		return;
	}
	MiniIOSurfaceDrop(surface);
}

/*
 * Release deferred maps, memory descriptors, and surfaces strictly outside gGPULock.
 * Release order:
 *   1. maps[] (IOMemoryMap::release)
 *   2. mems[] (IOMemoryDescriptor::release)
 *   3. surfs[] (MiniIOSurfaceDrop)
 * Counts are reset to 0 so the same struct can be safely reused across batches.
 */
static void
gpuGarbageFlush(struct gpu_garbage * garbage)
{
	if (garbage == NULL || !gpuGarbageAny(garbage)) {
		return;
	}
	uint32_t nmaps = garbage->nmaps;
	uint32_t nmems = garbage->nmems;
	uint32_t nsurfs = garbage->nsurfs;
	uint64_t began = mach_absolute_time();

	for (uint32_t i = 0; i < nmaps; i++) {
		garbage->maps[i]->release();
		garbage->maps[i] = NULL;
	}
	garbage->nmaps = 0;
	for (uint32_t i = 0; i < nmems; i++) {
		garbage->mems[i]->release();
		garbage->mems[i] = NULL;
	}
	garbage->nmems = 0;
	for (uint32_t i = 0; i < nsurfs; i++) {
		MiniIOSurfaceDrop(garbage->surfs[i]);
		garbage->surfs[i] = NULL;
	}
	garbage->nsurfs = 0;

	uint64_t elapsed = mach_absolute_time() - began;
	__atomic_fetch_add(&gGPUDeferred.flushes, 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(&gGPUDeferred.maps, nmaps, __ATOMIC_RELAXED);
	__atomic_fetch_add(&gGPUDeferred.mems, nmems, __ATOMIC_RELAXED);
	__atomic_fetch_add(&gGPUDeferred.surfs, nsurfs, __ATOMIC_RELAXED);
	__atomic_fetch_add(&gGPUDeferred.flushTime, elapsed, __ATOMIC_RELAXED);
}

/*
 * With the lock held, and the GPU done with everything it has been given (`idle`). If it is
 * not -- it has stopped answering -- the buffer's memory stays the GPU's for good: it may yet be
 * written, and must not be somebody else's by then.
 *
 * SMMU safety invariant: hakios_gpu_unmap() and hakios_gpu_address_free() MUST complete under
 * gGPULock before pushing objects into `garbage`. On failed unmap, retain inline as before and
 * NEVER push failed-unmap buffers into `garbage`.
 */
void
HakiosGPUUserClient::freeBuffer(struct gpu_buffer * slot, struct gpu_garbage * garbage)
{
	/*
	 * gpuWait() below lets go of the lock: take the buffer out of its handle first and work on a copy, so that
	 * a second close of the same handle (or the client's closing) cannot free the same memory and address twice.
	 */
	struct gpu_buffer saved = *slot;
	struct gpu_buffer * b = &saved;

	slot->memory = NULL;
	slot->surface = NULL;
	slot->map = NULL;
	slot->client = false;
	fBufferCount--;
	fBufferBytes -= b->size;

	bool busy = hakios_gpu_ready() && b->fence != 0 && !hakios_gpu_done(b->fence);

	if (busy && fLeftCount == fLeftRoom) {
		(void)reap(garbage, GPU_REAP_CLOSE_BUDGET); /* (those the GPU is done with by now make room first) */
	}
	if (busy && fLeftCount == fLeftRoom && fLeftRoom < GPU_LEFT_MOST) {
		/* (more room, not a wait: GPU_LEFT_MOST. IONew with gGPULock held: a mutex, which may sleep) */
		const uint32_t room = MIN(fLeftRoom != 0 ? 2 * fLeftRoom : (uint32_t) GPU_LEFT, (uint32_t) GPU_LEFT_MOST);
		struct gpu_left * more = IONewZero(struct gpu_left, room);

		if (more != NULL) {
			if (fLeft != NULL) {
				memcpy(more, fLeft, sizeof(*fLeft) * fLeftCount);
				IODelete(fLeft, struct gpu_left, fLeftRoom);
			}
			fLeft = more;
			fLeftRoom = room;
		}
	}
	if (busy && fLeftCount == fLeftRoom) {
		busy = !gpuWait(b->fence, 1000);        /* (nowhere to keep it: this one is waited for) */
	}
	if (busy && fLeftCount < fLeftRoom) {
		struct gpu_left * left = &fLeft[fLeftCount++];

		left->memory = b->memory;
		left->map = b->map;
		left->surface = b->surface;
		left->client = b->client;
		left->address = b->address;
		left->size = b->size;
		left->fence = b->fence;
		left->flags = b->flags;
	} else {
		if (busy) {
			static uint32_t said;

			/*
			 * The GPU may still write it, its SMMU mapping is left: the pages under it are kept for good -- the buffer's own
			 * memory (for a surface made around its maker's memory that is the snapshot or the maker's pages, not the
			 * surface's state page), and the surface itself, whose going would free the snapshot and let the maker's
			 * pages go. Never push into garbage.
			 */
			if (said++ < 8) {
				IOLog("HakiosGPU: the GPU is not done with what it was given: a buffer of %llu bytes stays its own\n", b->size);
			}
			return;
		}
		if (b->surface == NULL && !b->client && hakios_gpu_ready() &&
		    keep(b->memory, b->kernel, b->address, b->size, b->flags, garbage)) {
			b->memory = NULL;               /* (now the kept one's) */
		} else if (hakios_gpu_ready()) {
			if (hakios_gpu_unmap(b->address, b->size)) {
				hakios_gpu_address_free(b->address, b->size);
			} else {
				/* (the 3D core may still reach them: keep refs alive and never push into garbage) */
				return;
			}
		}
		gpuGarbageReleaseMap(garbage, b->map);
		gpuGarbageReleaseMemory(garbage, b->memory);
		gpuGarbageDropSurface(garbage, b->surface);
	}
}

/*
 * The buffers that were given back early and that the GPU is done with now: unmapped under
 * gGPULock and pushed into `garbage` for teardown outside the lock.
 * When `budget > 0`, stop once `reaped >= budget` or any garbage array reaches GPU_GARBAGE_CAP - 1.
 * Returns true if stopped early due to budget or garbage capacity.
 */
bool
HakiosGPUUserClient::reap(struct gpu_garbage * garbage, uint32_t budget)
{
	uint32_t reaped = 0;
	bool capped = false;

	for (uint32_t i = 0; i < fLeftCount;) {
		if (budget != 0 && (reaped >= budget || gpuGarbageNearFull(garbage))) {
			__atomic_fetch_add(&gGPUDeferred.reapCaps, 1, __ATOMIC_RELAXED);
			capped = true;
			break;
		}
		if (budget == 0 && gpuGarbageFull(garbage)) {
			__atomic_fetch_add(&gGPUDeferred.reapCaps, 1, __ATOMIC_RELAXED);
			capped = true;
			break;
		}
		struct gpu_left * left = &fLeft[i];

		if (hakios_gpu_ready() && !hakios_gpu_done(left->fence)) {
			i++;
			continue;
		}
		if (left->surface == NULL && !left->client && hakios_gpu_ready() &&
		    keep(left->memory, NULL, left->address, left->size, left->flags, garbage)) {
			left->memory = NULL;
		} else if (hakios_gpu_ready()) {
			if (hakios_gpu_unmap(left->address, left->size)) {
				hakios_gpu_address_free(left->address, left->size);
			} else {
				/* (failed unmap: retain inline and never push into garbage) */
				*left = fLeft[--fLeftCount];
				continue;
			}
		}
		gpuGarbageReleaseMap(garbage, left->map);
		gpuGarbageReleaseMemory(garbage, left->memory);
		gpuGarbageDropSurface(garbage, left->surface);
		*left = fLeft[--fLeftCount];
		reaped++;
	}
	return capped;
}

/*
 * Everything of the client's given back in safe batches under gGPULock, flushing deferred
 * IOKit releases strictly outside gGPULock between batches.
 */
void
HakiosGPUUserClient::giveBack(void)
{
	bool more = true;

	while (more) {
		struct gpu_garbage garbage = {};

		more = false;
		for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
			if (fBuffers[i].memory != NULL) {
				freeBuffer(&fBuffers[i], &garbage);
				if (gpuGarbageNearFull(&garbage)) {
					more = true;
					break;
				}
			}
		}
		if (!more) {
			if (reap(&garbage, 0)) {
				more = true;
			}
		}
		if (!more) {
			for (uint32_t i = 0; i < GPU_KEPT; i++) {
				if (fKept[i].memory != NULL) {
					dropKept(&fKept[i], &garbage);
					if (gpuGarbageNearFull(&garbage)) {
						more = true;
						break;
					}
				}
			}
		}
		if (gpuGarbageAny(&garbage)) {
			IOLockUnlock(gGPULock);
			gpuGarbageFlush(&garbage);
			IOLockLock(gGPULock);
		}
	}
}

IOReturn
HakiosGPUUserClient::clientClose(void)
{
	if (fBuffers != NULL) {
		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] == this) {
				gGPUClients[i] = NULL;
			}
		}
		/*
		 * Closed before anything is given back, not after: the waits here and in freeBuffer() let go of the lock, and a call
		 * on its way that took it then put its buffer into a place already passed, which nobody gave back -- wired pages,
		 * GPU addresses and a surface held for good. Now nothing is put into the table once this is set (newBuffer,
		 * gemNew) and nothing more is kept (keep).
		 */
		fClosed = true;
		/*
		 * what the client had the GPU do last may still be going on, in these buffers (its own last submission: every fence
		 * of its buffers is one of its own. Not all the GPU had been given -- another program's second of work queued behind
		 * it was waited for here, and then said to be a GPU that had stopped answering, reset or given up for the run)
		 */
		if (hakios_gpu_ready() && fLastFence != 0) {
			gpuWait(fLastFence, 1000);
		}
		giveBack();
		if (fLeftCount != 0) {
			IOLog("HakiosGPU: the GPU is not done with %u buffers of a program that is gone: they stay its own\n", fLeftCount);
		}
		IOLockUnlock(gGPULock);
	}
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

struct gpu_buffer *
HakiosGPUUserClient::buffer(uint32_t handle)
{
	if (handle == 0 || handle > GPU_BUFFERS || fBuffers[handle - 1].memory == NULL) {
		/* (a program that names a buffer it has given back draws into somebody else's next: worth knowing) */
		if (handle != 0 && fStrangers++ < 16) {
			IOLog("HakiosGPU: buffer %u is asked for and is not there\n", handle);
		}
		return NULL;
	}
	return &fBuffers[handle - 1];
}

/*
 * A handle and addresses of the GPU's for `size` bytes of a memory descriptor, from byte `from`
 * of it on (wired memory; both in whole pages). With the lock held; NULL: there is no room.
 */
struct gpu_buffer *
HakiosGPUUserClient::newBuffer(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
    uint64_t shift, uint64_t length)
{
	struct gpu_buffer * b = NULL;
	bool mapped = true;

	/*
	 * (the client has closed: clientClose() is giving its buffers back, or has, and one put in now -- the memory of a call
	 * that was on its way, prepared before the lock was taken -- would be nobody's to give back: wired pages, GPU addresses
	 * and a surface held for good. The caller undoes what it made, as for no room.)
	 */
	if (fClosed) {
		return NULL;
	}
	for (uint32_t n = 0; n < GPU_BUFFERS; n++) {
		uint32_t i = (fNextBuffer + n) % GPU_BUFFERS;

		if (fBuffers[i].memory == NULL) {
			b = &fBuffers[i];
			*handle = i + 1;
			fNextBuffer = i + 1;
			break;
		}
	}
	if (b == NULL || (b->address = hakios_gpu_address(size)) == 0) {
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: no %s left for a buffer of %llu bytes\n", b ? "addresses" : "handles", size);
		}
		return NULL;
	}
	for (uint64_t offset = 0; offset < size && mapped; offset += 4096) {
		IOByteCount got = 0;
		addr64_t phys;

		/*
		 * `shift`: memory that does not start on a page of the GPU's (a program's own, which a
		 * surface was made around): GPU page n holds the physical page that byte n * 4096 - shift
		 * of the memory is in, so the memory's first byte is at the buffer's `shift`. No byte past
		 * `length` is asked for: the last page is the one the last byte is in.
		 */
		if (shift != 0 || length != 0) {
			uint64_t at = offset > shift ? offset - shift : 0;

			if (length != 0 && at >= length) {
				at = length - 1;
			}
			phys = memory->getPhysicalSegment(from + at, &got, kIOMemoryMapperNone) & ~(addr64_t) 4095;
		} else {
			phys = memory->getPhysicalSegment(from + offset, &got, kIOMemoryMapperNone);
		}

		mapped = phys != 0 && hakios_gpu_map(b->address + offset, phys, flags & MSM_BO_GPU_READONLY);
	}
	if (mapped) {
		mapped = hakios_gpu_mapped();
	}
	if (!mapped) {
		(void)hakios_gpu_unmap(b->address, size);
		hakios_gpu_address_free(b->address, size);
		IOLog("HakiosGPU: a buffer of %llu bytes cannot be entered into the GPU's address space\n", size);
		return NULL;
	}
	b->size = size;
	b->flags = flags;
	b->seed = 0;
	b->pushed = 0;
	b->seen = false;
	b->fence = 0;
	b->flushSize = 0;
	b->flushed = 0;
	b->surface = NULL;
	b->map = NULL;
	b->client = false;
	fBufferCount++;
	fBufferBytes += size;
	return b;
}

/* With the lock held. */
void
HakiosGPUUserClient::dropKept(struct gpu_kept * k, struct gpu_garbage * garbage)
{
	if (k->memory == NULL) {
		return;
	}
	bool unmapped = true;

	if (hakios_gpu_ready()) {
		if (hakios_gpu_unmap(k->address, k->size)) {
			hakios_gpu_address_free(k->address, k->size);
		} else {
			/* (the 3D core may still reach them: keep ref alive and never push into garbage) */
			unmapped = false;
		}
	}
	if (unmapped) {
		gpuGarbageReleaseMemory(garbage, k->memory);
	}
	k->memory = NULL;
	fKeptBytes -= k->size;
}

/* With the lock held, the GPU done with the buffer: kept if it is worth it (those kept longest make way). */
bool
HakiosGPUUserClient::keep(IOMemoryDescriptor * memory, uint8_t * kernel, uint64_t address, uint64_t size, uint32_t flags,
    struct gpu_garbage * garbage)
{
	if (flags & GPU_BUFFER_HOST) {
		return false;                   /* the program's own pages: never another's */
	}
	if (fClosed) {
		return false;                   /* (the kept ones were given back as the client closed: none is kept after) */
	}
	struct gpu_kept * place = NULL;

	if (gGPUKeep == 0 || size < GPU_KEEP_FROM || size > GPU_KEPT_BYTES / 4 || memory == NULL ||
	    (kernel == NULL && OSDynamicCast(IOBufferMemoryDescriptor, memory) == NULL)) {
		return false;
	}
	for (uint32_t evicted = 0;; evicted++) {
		struct gpu_kept * oldest = NULL;

		place = NULL;
		for (uint32_t i = 0; i < GPU_KEPT; i++) {
			if (fKept[i].memory == NULL) {
				place = place != NULL ? place : &fKept[i];
			} else if (oldest == NULL || fKept[i].since < oldest->since) {
				oldest = &fKept[i];
			}
		}
		if (place != NULL && fKeptBytes + size <= GPU_KEPT_BYTES) {
			break;
		}
		if (oldest == NULL || evicted >= GPU_KEEP_EVICT_MAX || gpuGarbageFull(garbage)) {
			return false;
		}
		dropKept(oldest, garbage);
	}
	place->memory = memory;
	place->kernel = kernel != NULL ? kernel : (uint8_t *) OSDynamicCast(IOBufferMemoryDescriptor, memory)->getBytesNoCopy();
	place->address = address;
	place->size = size;
	place->flags = flags;
	place->since = mach_absolute_time();
	fKeptBytes += size;
	return true;
}

IOReturn
HakiosGPUUserClient::gemNew(struct msm_gem_new * request)
{
	uint64_t size = round_page_64(request->size), began = mach_absolute_time();
	struct gpu_buffer * b;
	IOBufferMemoryDescriptor * memory;
	struct gpu_garbage garbage = {};

	if (size == 0 || size > GPU_BUFFER_MAX) {
		return kIOReturnBadArgument;
	}
	/* one kept of this size and kind, if there is one (the one kept last: likeliest still in the caches' way) */
	IOLockLock(gGPULock);
	if (fClosed) {
		IOLockUnlock(gGPULock);
		return kIOReturnNotOpen;                /* (nothing is put in the table once the client has closed: newBuffer) */
	}
	struct gpu_kept * found = NULL;
	uint64_t old;
	uint32_t expired = 0;

	nanoseconds_to_absolutetime(GPU_KEPT_SECONDS * NSEC_PER_SEC, &old);
	for (uint32_t i = 0; i < GPU_KEPT; i++) {
		struct gpu_kept * k = &fKept[i];

		if (k->memory != NULL && began - k->since > old &&
		    expired < GPU_EXPIRE_BUDGET && !gpuGarbageNearFull(&garbage)) {
			dropKept(k, &garbage);
			expired++;
		}

		if (k->memory != NULL && k->size == size && k->flags == request->flags && (found == NULL || k->since > found->since)) {
			found = k;
		}
	}
	for (uint32_t n = 0; found != NULL && n < GPU_BUFFERS; n++) {
		uint32_t h = (fNextBuffer + n) % GPU_BUFFERS;

		if (fBuffers[h].memory == NULL) {
			b = &fBuffers[h];
			bzero(b, sizeof(*b));
			b->memory = found->memory;
			b->kernel = found->kernel;
			b->address = found->address;
			b->size = found->size;
			b->flags = found->flags;
			fNextBuffer = h + 1;
			fBufferCount++;
			fBufferBytes += size;
			request->handle = h + 1;
			found->memory = NULL;
			fKeptBytes -= size;
			gGPUStat.given_again++;
			IOLockUnlock(gGPULock);
			gpuGarbageFlush(&garbage);
			if (gGPUKeep == 2 && b->kernel != NULL) {
				bzero(b->kernel, (size_t) b->size);
			}
			return kIOReturnSuccess;
		}
	}
	IOLockUnlock(gGPULock);
	gpuGarbageFlush(&garbage);
	/*
	 * The memory is no task's (pageable, wired here by prepare(), mapped only into the client that asks for it), not
	 * the kernel's: kernel buffers come from the kernel's shared data range, which the Metal clients' buffers filled until
	 * every allocation of the system's, IOSurfaces' too, failed with KERN_NO_SPACE. The zeroes are pushed out of the cache
	 * through a passing kernel mapping.
	 */
	for (int attempt = 0; attempt < 2; attempt++) {
		memory = IOBufferMemoryDescriptor::inTaskWithOptions(NULL, kIODirectionInOut | kIOMemoryPageable |
		    ((gGPUCached || gGPUCoherent) ? 0 : kIOMapWriteCombineCache), (vm_size_t) size, PAGE_SIZE);
		if (memory != NULL && memory->prepare() != kIOReturnSuccess) {
			memory->release();
			memory = NULL;
		}
		/* (none: every program's kept buffers let go, and once more) */
		if (memory != NULL || attempt != 0 || hakios_gpu_trim_all() == 0) {
			break;
		}
	}
	if (memory != NULL) {
		IOMemoryMap * passing = memory->map(kIOMapAnywhere | kIOMapDefaultCache);
		if (passing != NULL) {
			bzero((void *) passing->getVirtualAddress(), (size_t) size);
			hakios_gpu_to_memory((void *) passing->getVirtualAddress(), size);
			passing->release();
		}
	}
	if (memory == NULL) {
		/* Why: the same size from the kernel's shared data range directly, for its error */
		static uint32_t asked;
		if (asked++ < 6) {
			vm_offset_t probe = 0;
			kern_return_t kr = kmem_alloc(kernel_map, &probe, (vm_size_t) size, (kma_flags_t)(KMA_DATA_SHARED | KMA_ZERO), VM_KERN_MEMORY_IOKIT);
			IOLog("HakiosGPU: kmem_alloc of the same %llu bytes: %d; free pages %u, wired %u\n", size, kr, vm_page_free_count,
			    vm_page_wire_count);
			if (kr == KERN_SUCCESS) {
				kmem_free(kernel_map, probe, (vm_size_t) size);
			}
		}
		IOLog("HakiosGPU: no memory for a buffer of %llu bytes (%u buffers, %llu MB with this client)\n", size, fBufferCount,
		    fBufferBytes >> 20);
		return kIOReturnNoMemory;
	}
	IOLockLock(gGPULock);
	b = newBuffer(memory, 0, size, request->flags, &request->handle);
	if (b != NULL) {
		b->memory = memory;
		b->kernel = NULL;               /* (no kernel mapping is kept: gpu_cached=1 and gpu_keep=2 have nothing to clear) */
		gGPUStat.made++;
		gGPUStat.making += mach_absolute_time() - began;
	}
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::hostBuffer(struct hakios_host * request)
{
	const uint64_t start = trunc_page_64(request->address), end = round_page_64(request->address + request->bytes);
	const uint64_t from = request->address - start, size = (request->bytes + 4095) & ~4095ull;
	struct gpu_buffer * b;
	IOMemoryDescriptor * memory;
	IOReturn ret;

	/*
	 * (the size before it is rounded: bytes within 4095 of 2^64 round to a size of 0, which passed, and the GPU address
	 * given for it was given again to the next buffer)
	 */
	if (request->bytes == 0 || request->bytes > GPU_BUFFER_MAX || (request->address & 4095) != 0 || size == 0 ||
	    size > GPU_BUFFER_MAX || end <= start) {
		return kIOReturnBadArgument;
	}
	memory = IOMemoryDescriptor::withAddressRange(start, end - start, kIODirectionInOut, fTask);
	if (memory == NULL) {
		return kIOReturnNoMemory;
	}
	if ((ret = memory->prepare()) != kIOReturnSuccess) {
		memory->release();
		return ret;
	}
	IOMemoryMap * map = memory->map(kIOMapAnywhere);       /* the kernel's view, to push the program's writes out of the cache */
	if (map == NULL) {
		memory->complete();
		memory->release();
		return kIOReturnVMError;
	}
	IOLockLock(gGPULock);
	b = newBuffer(memory, from, size, GPU_BUFFER_HOST | (request->flags & MSM_BO_GPU_READONLY), &request->handle);
	if (b != NULL) {
		b->memory = memory;
		b->map = map;
		b->kernel = (uint8_t *) map->getVirtualAddress() + from;
		b->flushSize = request->bytes;
		b->seen = true;                 /* the program writes it whenever it likes: pushed out for every submission */
	}
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		map->release();
		memory->complete();
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * The memory of an IOSurface as a buffer: its pixels, from the page after the surface's shared
 * state on (MiniIOSurface.h). The surface is held for as long as the buffer is there. A surface
 * that is a buffer of this client's already is that buffer again, as with Linux's handles: so
 * the client must not be giving that buffer back at the same moment (freedreno asks under the
 * lock it gives buffers back under). Asked only to describe (kHakiosDescribe), no buffer is made.
 */
IOReturn
HakiosGPUUserClient::surfaceBuffer(struct hakios_surface * request)
{
	MiniIOSurface * s = MiniIOSurfaceCopy(request->surface);
	struct gpu_buffer * b = NULL;
	IOMemoryDescriptor * memory;
	uint64_t size, began = mach_absolute_time();

	if (s == NULL) {
		return kIOReturnNotFound;
	}
	if (s->client != NULL) {
		return clientSurfaceBuffer(s, request, began);
	}
	size = round_page_64(s->info.allocSize);
	memory = IOSubMemoryDescriptor::withSubRange(s->memory, PAGE_SIZE, size, kIODirectionInOut);
	if (memory == NULL || size == 0 || size > GPU_BUFFER_MAX) {
		OSSafeReleaseNULL(memory);
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	/*
	 * (the GPU's buffer runs past the surface: freedreno lays an image out with its height aligned to four
	 * rows, and SpringBoard's 2622x1206 surfaces -- 1208 rows of 10496 bytes -- were refused for wanting
	 * 14 KB more than they have; the pages past the end repeat the last one, as for a program's memory)
	 */
	uint64_t mapped = round_page_64(size + 4 * (uint64_t)s->info.bytesPerRow) + PAGE_SIZE;

	request->size = mapped;
	request->offset = s->info.offset;
	request->rowBytes = s->info.bytesPerRow;
	request->width = s->info.width;
	request->height = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes = s->info.planeCount;
	if (request->handle == kHakiosDescribe) {
		request->handle = 0;
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
			b = &fBuffers[i];
			request->handle = i + 1;
			break;
		}
	}
	if (b != NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
	} else if ((b = newBuffer(s->memory, PAGE_SIZE, mapped, 0, &request->handle, 0, size)) != NULL) {
		b->memory = memory;
		b->kernel = s->kbase + PAGE_SIZE;
		b->flushSize = size;
		b->surface = s;
		gGPUStat.surfaces++;
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * A surface made around memory of a program's own (IOSurfaceAddress): its pages are held in place
 * already (MiniIOSurface's prepare()), so they are entered into the GPU's address space as they
 * are. The memory need not start on a page of the GPU's: the buffer starts on the page its first
 * byte is in, and the pixels at that byte's place in it, which goes back to the program as more of
 * the offset. The rows are the program's and the GPU may not take them; that is for the program's
 * side to see in the description (rowBytes). iconservicesagent and SpringBoard hand the window
 * server every icon this way; refused, the home screen's draws had no textures and it stayed black.
 */
IOReturn
HakiosGPUUserClient::clientSurfaceBuffer(MiniIOSurface * s, struct hakios_surface * request, uint64_t began)
{
	struct gpu_buffer * b = NULL;
	uint64_t length = s->info.allocSize, shift = s->clientAddress & 4095, size;

	/* (a page more than the memory: freedreno lays an image out with its height aligned to four
	 * rows, and a 41-row icon was refused for wanting 44; the page past the end repeats the last
	 * one of the memory, so whatever reads there reads the program's own bytes) */
	size = round_page_64(shift + length) + PAGE_SIZE;
	if (length == 0 || size > GPU_BUFFER_MAX) {
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	request->size = size;
	request->offset = (uint32_t) (s->info.offset + shift);
	if (gGPUClientSnapshot && s->kpixels != NULL) {          /* (as the copy below will be) */
		request->size = round_page_64(length + 4 * (uint64_t) s->info.bytesPerRow) + PAGE_SIZE;
		request->offset = (uint32_t) s->info.offset;
	}
	request->rowBytes = s->info.bytesPerRow;
	request->width = s->info.width;
	request->height = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes = s->info.planeCount;
	if (request->handle == kHakiosDescribe) {
		request->handle = 0;
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
			b = &fBuffers[i];
			request->handle = i + 1;
			break;
		}
	}
	if (b != NULL) {
		MiniIOSurfaceDrop(s);
	} else if (gGPUClientSnapshot && s->snapshot != NULL) {
		/* the copy made with the surface (MiniIOSurface.h `snapshot`), again if its maker has written it since */
		IOBufferMemoryDescriptor * copy = s->snapshot;

		s->refreshSnapshot();
		uint64_t mapped = copy->getLength();

		request->size = mapped;
		request->offset = (uint32_t) s->info.offset;
		if ((b = newBuffer(copy, 0, mapped, 0, &request->handle)) != NULL) {
			copy->retain();
			b->memory = copy;
			b->kernel = (uint8_t *) copy->getBytesNoCopy();
			b->surface = s;
			b->seed = s->snapshotSeed;
			gGPUStat.surfaces++;
		}
	} else if (gGPUClientSnapshot && s->kpixels != NULL) {
		/*
		 * (boot-arg gpu_client_snapshot, default 1) The pixels as they are now, copied into memory of the GPU's
		 * own, rather than the program's pages themselves: iconservicesagent hands the window server an icon
		 * made around its own memory and then draws the next picture -- a label -- into that same memory, and the
		 * icons on the home screen had the labels of other icons in their lower part. The
		 * window server takes such a surface when it has been drawn; what it is to show is what was there then.
		 */
		IOBufferMemoryDescriptor * copy = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut | kIOMemoryKernelUserShared | ((gGPUCached || gGPUCoherent) ? 0 : kIOMapWriteCombineCache),
		    (vm_size_t) round_page_64(length + 4 * (uint64_t) s->info.bytesPerRow) + PAGE_SIZE, PAGE_SIZE);

		if (copy != NULL) {
			uint64_t mapped = copy->getLength();

			memcpy(copy->getBytesNoCopy(), s->kpixels, (size_t) length);
			request->size = mapped;
			request->offset = (uint32_t) s->info.offset;
			if ((b = newBuffer(copy, 0, mapped, 0, &request->handle)) != NULL) {
				b->memory = copy;
				b->kernel = (uint8_t *) copy->getBytesNoCopy();
				b->surface = s;
				gGPUStat.surfaces++;
			} else {
				copy->release();
			}
		}
	} else if ((b = newBuffer(s->client, 0, size, s->clientReadOnly ? MSM_BO_GPU_READONLY : 0, &request->handle, shift,
	    length)) != NULL) {
		/* (pages its maker may only read are the GPU's to read only: it reaches them past the maker's mapping, and they
		 * may be a file's, shared with every other program that maps it) */
		s->client->retain();
		b->memory = s->client;
		b->kernel = s->kpixels;
		b->flushSize = length;
		b->surface = s;
		gGPUStat.surfaces++;
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * Pages of the client's own as a buffer, as Linux's userptr: wired for as long as the buffer is there,
 * entered into the GPU's address space, and seen by the kernel through a mapping of its own (for the
 * cache: they are ordinary memory, pushed out of this processor's cache at every submission that
 * names them). Vulkan's VK_EXT_external_memory_host over it (Turnip, components/metal/tools/mesa/darwin-drm): Metal's
 * no-copy buffers, CoreAnimation's backing stores.
 */
IOReturn
HakiosGPUUserClient::userBuffer(struct hakios_user_memory * request)
{
	IOMemoryDescriptor * memory = NULL;
	struct gpu_buffer * b;
	uint64_t began = mach_absolute_time();

	if ((request->address & PAGE_MASK) || (request->size & PAGE_MASK) || request->size == 0 ||
	    request->size > GPU_BUFFER_MAX) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: not whole pages of %u bytes\n",
			    request->address, request->size, (unsigned) PAGE_SIZE);
		}
		return kIOReturnBadArgument;
	}
	/* pages the client may only read (a window server's view of another program's backing store): the GPU reads them only */
	IOReturn prepared = kIOReturnNoMemory;
	for (int pass = 0; pass < 2 && prepared != kIOReturnSuccess; pass++) {
		memory = IOMemoryDescriptor::withAddressRange(request->address, request->size,
		    pass == 0 ? kIODirectionInOut : kIODirectionOut, fTask);
		if (memory == NULL) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: no descriptor\n", request->address, request->size);
			return kIOReturnNoMemory;
		}
		prepared = memory->prepare();
		if (prepared != kIOReturnSuccess) {
			memory->release();
			memory = NULL;
		} else if (pass == 1) {
			request->flags |= MSM_BO_GPU_READONLY;
		}
	}
	if (memory == NULL) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's cannot be wired: %#x\n",
			    request->address, request->size, prepared);
		}
		return kIOReturnVMError;
	}
	IOLockLock(gGPULock);
	b = newBuffer(memory, 0, request->size, request->flags, &request->handle);
	if (b != NULL) {
		b->memory = memory;             /* (its pages unwired as it goes: IOGeneralMemoryDescriptor::free) */
		b->kernel = NULL;
		b->client = true;
		b->seen = true;
		gGPUStat.surfaces++;
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: no room for them in the GPU\n",
			    request->address, request->size);
		}
		memory->complete();
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::gemInfo(struct msm_gem_info * request)
{
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnSuccess;

	IOLockLock(gGPULock);
	b = buffer(request->handle);
	if (b == NULL) {
		ret = kIOReturnBadArgument;
	} else if (request->info == MSM_INFO_GET_OFFSET) {
		request->value = (uint64_t) request->handle << 32;      /* nobody maps by it here */
	} else if (request->info == MSM_INFO_GET_IOVA) {
		/*
		 * The address the buffer was given when it was made, and the buffer's until it is
		 * given back. Nothing here ever moves a live buffer, so a caller may ask once and
		 * keep the answer -- which is what freedreno does (fd_bo_init_common).
		 */
		request->value = b->address;
	} else if (request->info == MSM_INFO_SET_IOVA) {
		/*
		 * Where a buffer goes is not the program's to choose here: every client is in the
		 * one SMMU context 0, so an address one program picked would be a place in every
		 * other program's space as well. Linux draws the line in the same place for the
		 * two parameters that describe a space -- VA_START and VA_SIZE are refused unless
		 * the client has page tables of its own (adreno_gpu.c, adreno_get_param) -- and
		 * placing a buffer is the stronger request of the two. Said once, by name, rather
		 * than returned as a bare code nobody can look up.
		 */
		if (!gGPUSaidSetIova) {
			gGPUSaidSetIova = true;
			IOLog("HakiosGPU: a program asked to place buffer %u at %#llx itself: refused. There is one "
			    "page table here for every client, so addresses are the kernel's to give and "
			    "MSM_INFO_GET_IOVA is how to learn them\n", request->handle, request->value);
		}
		ret = kIOReturnUnsupported;
	} else if (request->info == MSM_INFO_GET_FLAGS) {
		request->value = b->flags;
	} else if (request->info != MSM_INFO_SET_NAME) {            /* a name for somebody's debugger: not kept */
		ret = kIOReturnUnsupported;
	}
	IOLockUnlock(gGPULock);
	return ret;
}
