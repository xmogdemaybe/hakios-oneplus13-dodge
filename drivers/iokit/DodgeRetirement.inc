/*
 * Retirement reaper thread and direct scanout present path for dodge_direct=2.
 * Included by MiniIOMobileFramebuffer.cpp after DodgeScanout.inc.
 *
 * Lock order: fLock -> gGPULock (never acquires fSwapLock under fLock).
 */
static bool
dd_eligible(const uint8_t * swap, MiniIOSurface * s, const DodgeFrameStamp &stamp)
{
	if (!s || !stamp.fence || !s->memory || s->client || s->clientReadOnly || s->snapshot ||
	    s->info.parentID || s->info.offset || s->info.prohibitUseCount || s->info.protectionOptions ||
	    s->info.sliceCount > 1 || s->info.elementWidth != 1 || s->info.elementHeight != 1 ||
	    s->info.bytesPerElement != 4 || s->info.planeCount ||
	    s->info.width != DD_PANEL_W || s->info.height != DD_PANEL_H ||
	    s->info.pixelFormat != FOURCC('B', 'G', 'R', 'A') ||
	    (s->info.bytesPerRow != 5760 && s->info.bytesPerRow != 5888) ||
	    s->info.allocSize < s->info.bytesPerRow * DD_PANEL_H ||
	    s->memory->getCapacity() < PAGE_SIZE + s->info.bytesPerRow * DD_PANEL_H ||
	    s->kpixels != (uint8_t *)s->memory->getBytesNoCopy() + PAGE_SIZE ||
	    !swapWord(swap, SWAP_ID) || swapWord(swap, SWAP_SURFACE(0)) != s->sid ||
	    !(swapWord(swap, SWAP_LAYERS_SET) & 1u) || (swapWord(swap, SWAP_LAYERS_CLEARED) & 1u)) {
		return false;
	}
	for (unsigned i = 1; i < SWAP_LAYERS; i++) {
		if (swapWord(swap, SWAP_SURFACE(i))) {
			return false;
		}
	}
	const uint32_t bounds[4] = { 0, 0, DD_PANEL_W, DD_PANEL_H };

	return !memcmp(swap + SWAP_SOURCE(0), bounds, sizeof(bounds)) &&
	    !memcmp(swap + SWAP_DEST(0), bounds, sizeof(bounds));
}

void
IOMobileFramebuffer::dodgeReaper(void * arg, wait_result_t result __unused)
{
	IOMobileFramebuffer * fb = (IOMobileFramebuffer *)arg;

	IOLockLock(fb->fLock);
	for (;;) {
		while (!dodge_scan.pending) {
			IOLockSleep(fb->fLock, &dodge_scan.pending, THREAD_UNINT);
		}
		MiniIOSurface * s = dodge_scan.source;
		uint32_t addr = DD_BASE + DD_SLOT * dodge_scan.slot;
		bool taken = dd_complete(addr, dodge_scan.stride, true);
		bool stable = __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) == dodge_scan.stamp.fence &&
		    __atomic_load_n(&s->shared()->seed, __ATOMIC_ACQUIRE) == dodge_scan.stamp.seed;

		if (taken && stable) {
			dd_flip.taken = mach_absolute_time();
			dd_flip.flips++;
			dodge_scan.confirmed++;
			dodge_scan.cost += dd_flip.taken - dodge_scan.began;
			dodge_scan.last_sid = s->sid;
			dodge_scan.last_fence = dodge_scan.stamp.fence;
			dodge_scan.last_seed = dodge_scan.stamp.seed;
		} else {
			dodge_scan.failed_tx++;
			dodge_scan.failed = true;
			IOLog("dodge: direct stopped swap %u taken %u stable %u delta %u idle %u fsr %#x\n",
			    dodge_scan.swap, (unsigned)taken, (unsigned)stable,
			    dodge_counter(1) - dodge_scan.before, (unsigned)dd_quiet(),
			    dd_read(dodge_scan.cb + 0x58));
			while (!taken && (!dd_quiet() || dodge_counter(1) == dodge_scan.before)) {
				IOLockUnlock(fb->fLock);
				IOSleep(25);
				IOLockLock(fb->fLock);
			}
		}
		MiniIOSurfaceEndScan(s);
		dodge_scan.source = NULL;
		dodge_scan.pending = false;
		IOLockWakeup(fb->fLock, &dodge_scan.pending, false);
		IOLockUnlock(fb->fLock);
		MiniIOSurfaceDrop(s);
		IOLockLock(fb->fLock);
		if (!dodge_scan.pending && dodge_scan.onscreen && !dodge_scan.failed) {
			AbsoluteTime when;

			clock_interval_to_deadline(65, kMillisecondScale, &when);
			if (IOLockSleepDeadline(fb->fLock, &dodge_scan.pending, when, THREAD_UNINT) == THREAD_TIMED_OUT &&
			    !dodge_scan.pending && dodge_scan.onscreen && dd_quiet()) {
				dd_mirror();
			}
		}
	}
}

bool
IOMobileFramebuffer::dodgePresent(const uint8_t * swap, MiniIOSurface ** sources, const DodgeFrameStamp &stamp)
{
	MiniIOSurface * s = sources[0];

	if (!dodge_scan.armed || dodge_scan.failed || fWidth != DD_PANEL_W || fHeight != DD_PANEL_H ||
	    !dd_refresh.triggered || !dd_eligible(swap, s, stamp)) {
		dodge_scan.misses++;
		static unsigned rejectLogged;
		if (rejectLogged < 5) {
			int32_t src[4] = { 0, 0, 0, 0 }, dst[4] = { 0, 0, 0, 0 };
			memcpy(src, swap + SWAP_SOURCE(0), sizeof(src));
			memcpy(dst, swap + SWAP_DEST(0), sizeof(dst));
			rejectLogged++;
			IOLog("dodge: reject#%u armed=%u failed=%u trig=%u fb=%ux%u surf=%ux%u stride=%u fmt=%#x planes=%u off=%u fence=%u src=%d,%d,%d,%d dst=%d,%d,%d,%d\n",
			    rejectLogged, (unsigned)dodge_scan.armed, (unsigned)dodge_scan.failed, (unsigned)dd_refresh.triggered,
			    fWidth, fHeight, s ? s->info.width : 0, s ? s->info.height : 0,
			    s ? s->info.bytesPerRow : 0, s ? s->info.pixelFormat : 0,
			    s ? s->info.planeCount : 0, s ? s->info.offset : 0, stamp.fence,
			    src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3]);
		}
		return false;
	}
	while (dodge_scan.pending) {
		IOLockSleep(fLock, &dodge_scan.pending, THREAD_UNINT);
	}
	if (!dodge_dsi_idle(9000) || !dd_quiet()) {
		dodge_scan.misses++;
		return false;
	}
	if (dodge_scan.onscreen && dodge_scan.last_sid == s->sid &&
	    dodge_scan.last_fence == stamp.fence && dodge_scan.last_seed == stamp.seed &&
	    dodge_scan.memory[dodge_scan.slot] == s->memory) {
		dodge_scan.repeats++;
		return true;
	}
	if (!dodge_scan.switched) {
		lck_mtx_lock(&hakios_smmu_lock);
		bool ok = dd_switch(true);
		lck_mtx_unlock(&hakios_smmu_lock);
		if (!ok) {
			dodge_scan.failed = true;
			return false;
		}
	}
	if (!dd_route() || dd_ttbr() != dodge_scan.root || dd_fault()) {
		dodge_scan.failed = true;
		return false;
	}
	int slot = dd_bind(s, s->info.bytesPerRow * DD_PANEL_H);
	if (slot < 0 || !dd_quiet() || !MiniIOSurfaceBeginScan(s, stamp)) {
		dodge_scan.failed |= slot < 0;
		dodge_scan.misses++;
		return false;
	}
	dodge_scan.slot = (unsigned)slot;
	dodge_scan.stride = s->info.bytesPerRow;
	dodge_scan.swap = swapWord(swap, SWAP_ID);
	dodge_scan.stamp = stamp;
	dodge_scan.source = s;
	dodge_scan.began = mach_absolute_time();
	dodge_scan.onscreen = dodge_scan.pending = true;
	sources[0] = NULL;
	dd_point(DD_BASE + DD_SLOT * dodge_scan.slot, dodge_scan.stride);
	IOLockWakeup(fLock, &dodge_scan.pending, false);
	return true;
}

static void
dd_report(void)
{
	if (!dodge_scan.armed) {
		return;
	}
	uint32_t count = dodge_scan.confirmed;

	IOLog("dodge: direct %u confirmed %u reused %u mapped %u repeats %u copy %u failed, avg TX %llu us\n",
	    count, dodge_scan.cached, dodge_scan.bound, dodge_scan.repeats, dodge_scan.misses,
	    dodge_scan.failed_tx, (unsigned long long)(count ? micros(dodge_scan.cost) / count : 0));
	dodge_scan.confirmed = dodge_scan.cached = dodge_scan.bound = dodge_scan.repeats = 0;
	dodge_scan.misses = dodge_scan.failed_tx = 0;
	dodge_scan.cost = 0;
}
