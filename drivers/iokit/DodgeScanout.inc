/*
 * OnePlus 13 (dodge / SM8750), cold-CB3 private SMMU page tables for active
 * zero-copy scanout (dodge_direct=2).
 *
 * Included by MiniIOMobileFramebuffer.cpp after DodgeRefreshMin.inc.
 * Uses hakios_smmu_lock (lck_mtx_lock/unlock). Never edits EFI tables.
 */
enum {
	DD_PAGE         = 4096,
	DD_SPAN         = 2 << 20,
	DD_SLOT         = 9 * DD_SPAN,          /* 18 MiB per IOSurface slot */
	DD_SLOTS        = 3,
	DD_BASE         = 0x40000000u,
	DD_SPLASH       = 22,
	DD_TABLES       = 3 + DD_SPLASH + DD_SLOTS * 9,
};
static_assert(DD_SLOT >= 5888 * 3168 + DD_PAGE, "one guard page per slot");
static_assert(DD_SPLASH_SIZE == 43ul << 20, "AA569 splash");

static struct {
	vm_offset_t                     regs;
	uint32_t                        cb, route, smr, s2cr, attr, nc, next;
	uint64_t                        boot, root;
	IOBufferMemoryDescriptor *      tables;
	IOBufferMemoryDescriptor *      memory[DD_SLOTS];
	uint64_t *                      page[DD_TABLES];
	uint32_t                        size[DD_SLOTS];
	bool                            armed, switched, failed, onscreen, pending, stalled, cold;
	unsigned                        slot;
	uint32_t                        stride, before, swap;
	MiniIOSurface *                 source;
	DodgeFrameStamp                 stamp;
	uint64_t                        began, cost;
	uint32_t                        confirmed, misses, cached, bound, repeats, failed_tx;
	uint32_t                        last_sid, last_seed, last_fence;
} dodge_scan;

static inline uint32_t
dd_read(uint32_t off)
{
	const uint32_t v = *(volatile uint32_t *)(dodge_scan.regs + off);

	__builtin_arm_dsb(0xf);
	return v;
}

static inline uint64_t
dd_ttbr(void)
{
	return *(volatile uint64_t *)(dodge_scan.regs + dodge_scan.cb + 0x20);
}

static bool
dd_invalidate(void)
{
	vm_offset_t b = dodge_scan.regs + dodge_scan.cb;

	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(b + 0x610) = (uint32_t)(dodge_scan.root >> 48);
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(b + 0x7f0) = 0;
	__builtin_arm_dsb(0xf);
	for (unsigned i = 0; i < 500; i++) {
		if (!(dd_read(dodge_scan.cb + 0x7f4) & 1u)) {
			return true;
		}
		IODelay(2);
	}
	dodge_scan.stalled = true;
	return false;
}

static inline bool
dd_fault(void)
{
	return (dd_read(dodge_scan.cb + 0x58) & 0xc00001feu) != 0;
}

static inline bool
dd_route(void)
{
	return dd_read(0x800 + dodge_scan.route) == dodge_scan.smr &&
	    dd_read(0xc00 + dodge_scan.route) == dodge_scan.s2cr;
}

static bool
dd_identify(void)
{
	uint32_t id0 = dd_read(0x20), id1 = dd_read(0x24), id2 = dd_read(0x28);
	uint32_t nr = id0 & 255, banks = id1 & 255, pages = 2u << ((id1 >> 28) & 7);

	IOLog("dodge: display SMMU id %#x/%#x/%#x control %#x streams %u banks %u pages %u\n",
	    id0, id1, id2, dd_read(0), nr, banks, pages);
	if (!nr || nr > 0x400u / sizeof(uint32_t) || !banks || banks > 128 || (id1 >> 31) ||
	    pages + banks > 256 || (id0 & 0x48000000u) != 0x48000000u ||
	    !(id2 & 0x1000) || (dd_read(0) & 9)) {
		return false;
	}
	uint32_t bank = banks;

	for (unsigned i = 0; i < nr; i++) {
		uint32_t smr = dd_read(0x800 + 4 * i), route = dd_read(0xc00 + 4 * i);
		if (smr == UINT32_MAX || route == UINT32_MAX) {
			return false;
		}
		if (!(smr >> 31) || ((smr ^ 0x800u) & 0x7fffu & ~((smr >> 16) | 2u))) {
			continue;
		}
		IOLog("dodge: display stream %u match %#x route %#x\n", i, smr, route);
		if ((smr != 0x80020800u && smr != 0x80000800u) || bank != banks ||
		    (route & 0x30000u) || (route & 255) >= banks) {
			return false;
		}
		bank = route & 255;
		dodge_scan.route = 4 * i;
		dodge_scan.smr = smr;
		dodge_scan.s2cr = route;
	}
	if (bank >= banks || bank < ((id1 >> 16) & 255)) {
		IOLog("dodge: no dedicated SDE context in handoff\n");
		return false;
	}
	for (unsigned i = 0; i < nr; i++) {
		if (4 * i != dodge_scan.route && (dd_read(0x800 + 4 * i) >> 31) &&
		    (dd_read(0xc00 + 4 * i) & 0x300ffu) == bank) {
			IOLog("dodge: display shared CB%u slot %u match %#x\n", bank, i, dd_read(0x800 + 4 * i));
			return false;
		}
	}
	if ((dd_read(0x1000 + bank * 4) & 0x30000) != 0x10000 ||
	    (dd_read(0x1800 + bank * 4) & 0xffff) != 1) {
		return false;
	}
	uint32_t cb = dodge_scan.cb = (pages + bank) * DD_PAGE;
	uint32_t ctl = dd_read(cb), tcr = dd_read(cb + 0x30), tcr2 = dd_read(cb + 0x10), mair = dd_read(cb + 0x38);

	IOLog("dodge: display domain CB%u ctl %#x tcr %#x/%#x mair %#x\n", bank, ctl, tcr, tcr2, mair);
	dodge_scan.boot = dd_ttbr();
	if (!(ctl & 1)) {
		if (id0 != 0x4c017e84 || id1 != 0x60000053 || id2 != 0x5111 || bank != 3 ||
		    dodge_scan.smr != 0x80020800 || dodge_scan.s2cr != 3 ||
		    dd_read(0x1000 + bank * 4) != 0x1f000 || ctl != 0xe0 || tcr || tcr2 != 0x60 || mair ||
		    dodge_scan.boot || dd_read(cb + 0x28) || dd_read(cb + 0x2c) || dd_read(cb + 0x3c) ||
		    dd_fault() || !dd_route()) {
			return false;
		}
		dodge_scan.cold = true;
		dodge_scan.attr = 4;
		dodge_scan.nc = 0;
		return true;
	}
	if ((tcr & 0x40c080) || (tcr & 63) < 25 || (tcr & 63) > 32 ||
	    !(tcr2 & 7) || (tcr2 & 7) > 5 || dd_fault() || !dd_route()) {
		return false;
	}
	unsigned cached = 8, normal = 8;

	for (unsigned i = 0; i < 8; i++) {
		uint32_t attr = (dd_read(cb + 0x38 + 4 * (i / 4)) >> (8 * (i % 4))) & 255;
		if (attr == 255) {
			cached = i;
		}
		if (attr == 68) {
			normal = i;
		}
	}
	if (cached == 8 || normal == 8) {
		return false;
	}
	dodge_scan.attr = cached << 2;
	dodge_scan.nc = normal << 2;
	return (dodge_scan.boot & 0x0000fffffffff000ull) && !(dodge_scan.boot & 1);
}

static inline uint64_t
dd_leaf(uint64_t pa, uint32_t attr)
{
	return pa | (3ull << 53) | 0xfc3ull | attr;
}

static bool
dd_build(void)
{
	size_t bytes = DD_TABLES * DD_PAGE;
	IOBufferMemoryDescriptor * mem = IOBufferMemoryDescriptor::inTaskWithOptions(
		kernel_task, kIODirectionInOut, bytes, PAGE_SIZE);

	if (!mem) {
		return false;
	}
	dodge_scan.tables = mem;
	uint64_t * base = (uint64_t *)mem->getBytesNoCopy();
	if (!base) {
		return false;
	}
	bzero(base, bytes);
	uint64_t ** table = dodge_scan.page;

	for (unsigned n = 0; n < DD_TABLES; n++) {
		table[n] = base + n * (DD_PAGE / sizeof(*base));
		uint64_t pa = kvtophys((vm_offset_t)table[n]);
		if (!pa || pa >= (1ull << 36) || (pa & 4095) || !pmap_valid_address(pa)) {
			return false;
		}
		if (!n) {
			dodge_scan.root = pa | (dodge_scan.cold ? (3ull << 48) : (dodge_scan.boot & 0xffff000000000000ull));
		} else if (n <= 2) {
			table[0][n == 1 ? 3 : 1] = pa | 3;
		} else if (n < 3 + DD_SPLASH) {
			table[1][((DD_SPLASH_PHYS >> 21) & 511) + n - 3] = pa | 3;
		} else {
			table[2][n - 3 - DD_SPLASH] = pa | 3;
		}
	}
	for (unsigned n = 0; n < DD_SPLASH_SIZE / DD_PAGE; n++) {
		table[3 + n / 512][n % 512] = dd_leaf(DD_SPLASH_PHYS + (uint64_t)n * DD_PAGE, dodge_scan.nc);
	}
	FlushPoC_DcacheRegion((vm_offset_t)base, bytes);
	return true;
}

static inline bool
dd_quiet(void)
{
	return dd_refresh.triggered && dd_flip.need_start && dodge_tx_idle() &&
	    !(dd_mdss_rd(dd_auto_reg()) & DD_AUTOREFRESH_ENABLE) &&
	    !dd_mdss_rd(dd_ctl_off(dd_flip.ctl) + DD_CTL_FLUSH);
}

static bool
dd_cold_switch(bool enable)
{
	const uint32_t cb = dodge_scan.cb;
	const vm_offset_t b = dodge_scan.regs + cb;
	auto write = [b](uint32_t off, uint32_t value) {
		*(volatile uint32_t *)(b + off) = value;
		__builtin_arm_dsb(0xf);
	};

	if (enable) {
		if (dd_read(cb) != 0xe0 || dd_read(cb + 0x10) != 0x60 || dd_read(cb + 0x30) ||
		    dd_read(cb + 0x38) || dd_fault() || dd_read(cb + 0x28) ||
		    dd_read(cb + 0x2c) || dd_read(cb + 0x3c)) {
			return false;
		}
		write(0x10, 0x38071);
		write(0x30, 0x80351c);
		write(0x38, 0xf404ff44);
		*(volatile uint64_t *)(b + 0x20) = dodge_scan.root;
		__builtin_arm_dsb(0xf);
		if (dd_ttbr() == dodge_scan.root && (dd_read(cb + 0x10) & 0x17) == 0x11 &&
		    dd_read(cb + 0x30) == 0x80351c && dd_read(cb + 0x38) == 0xf404ff44 &&
		    dd_invalidate() && dd_route() && dd_quiet()) {
			write(0, 0x1127);
			dodge_scan.switched = (dd_read(cb) & 1) != 0;
			if (dodge_scan.switched) {
				return !dd_fault();
			}
		}
		IOLog("dodge: display cold setup rejected ctl %#x tcr %#x/%#x mair %#x root %u\n",
		    dd_read(cb), dd_read(cb + 0x30), dd_read(cb + 0x10), dd_read(cb + 0x38),
		    (unsigned)(dd_ttbr() == dodge_scan.root));
	} else {
		write(0, 0xe0);
		if (dd_read(cb) & 1) {
			return false;
		}
		dodge_scan.switched = false;
		if (!dd_invalidate()) {
			return false;
		}
	}
	*(volatile uint64_t *)(b + 0x20) = 0;
	write(0x38, 0);
	write(0x30, 0);
	write(0x10, 0x60);
	if (dd_ttbr() || dd_read(cb) != 0xe0 || dd_read(cb + 0x30) || dd_read(cb + 0x38) ||
	    dd_read(cb + 0x10) != 0x60) {
		dodge_scan.stalled = true;
	}
	return !enable && !dodge_scan.stalled;
}

static bool
dd_switch(bool enable)
{
	if (dodge_scan.switched == enable) {
		return !dodge_scan.stalled;
	}
	if (dodge_scan.stalled || !dd_quiet() || !dd_route() ||
	    dd_ttbr() != (enable ? dodge_scan.boot : dodge_scan.root)) {
		return false;
	}
	if (dodge_scan.cold) {
		return dd_cold_switch(enable);
	}
	uint64_t desired = enable ? dodge_scan.root : dodge_scan.boot;

	__builtin_arm_dsb(0xf);
	*(volatile uint64_t *)(dodge_scan.regs + dodge_scan.cb + 0x20) = desired;
	__builtin_arm_dsb(0xf);
	uint64_t now = dd_ttbr();

	dodge_scan.switched = now != dodge_scan.boot;
	if (now != desired) {
		return false;
	}
	return dd_invalidate();
}

static bool
dodge_scan_start(void)
{
	if (!dd_refresh.triggered || !dd_quiet() || dd_flip.pipes != 3 ||
	    dd_flip.offset[0] || dd_flip.offset[1]) {
		IOLog("dodge: scan_start skipped (trig=%u quiet=%u pipes=%#x off=%u/%u)\n",
		    (unsigned)dd_refresh.triggered, (unsigned)dd_quiet(),
		    dd_flip.pipes, dd_flip.offset[0], dd_flip.offset[1]);
		return false;
	}
	for (unsigned p = 0; p < 2; p++) {
		uint32_t b = DD_MDP_OFF + dd_pipe_tbl[p].base;
		if (dd_mdss_rd(b + DD_SSPP_SRC_FORMAT) != 0x237ffu ||
		    dd_mdss_rd(b + DD_SSPP_YSTRIDE0) != DD_PANEL_STRIDE ||
		    dd_mdss_rd(b + DD_SSPP_SRC_XY) != p * 720u ||
		    dd_mdss_rd(b + DD_SSPP_SRC_SIZE) != 0x0c6002d0u) {
			IOLog("dodge: scan_start pipe%u mismatch\n", p);
			return false;
		}
	}
	dodge_scan.regs = (vm_offset_t)mapPhysical(0x15000000UL, 0x100000UL, kIOMapInhibitCache);
	if (!dodge_scan.regs) {
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	bool matched = dd_identify();
	lck_mtx_unlock(&hakios_smmu_lock);
	if (!matched || !dd_build()) {
		OSSafeReleaseNULL(dodge_scan.tables);
		IOLog("dodge: display domain incompatible, keeping software copy\n");
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	bool ok = dd_switch(true) && dodge_boot_transfer("direct splash", 0, 0) && !dd_fault();
	bool restored = dd_switch(false);
	lck_mtx_unlock(&hakios_smmu_lock);
	dodge_scan.armed = ok && restored;
	if (!dodge_scan.switched && !dodge_scan.armed && !dodge_scan.stalled) {
		OSSafeReleaseNULL(dodge_scan.tables);
	}
	IOLog("dodge: direct splash check %u restore %u, armed %u\n",
	    (unsigned)ok, (unsigned)restored, (unsigned)dodge_scan.armed);
	return dodge_scan.armed;
}

static int
dd_bind(MiniIOSurface * s, uint32_t bytes)
{
	IOBufferMemoryDescriptor * mem = s->memory;

	for (unsigned i = 0; i < DD_SLOTS; i++) {
		if (dodge_scan.memory[i] == mem && dodge_scan.size[i] == bytes) {
			dodge_scan.cached++;
			return (int)i;
		}
	}
	unsigned index = dodge_scan.next++ % DD_SLOTS;
	if (dodge_scan.onscreen && index == dodge_scan.slot) {
		index = dodge_scan.next++ % DD_SLOTS;
	}
	uint64_t * entries = dodge_scan.page[3 + DD_SPLASH + 9 * index];
	const size_t length = 9 * DD_PAGE;

	bzero(entries, length);
	if (dodge_scan.memory[index]) {
		FlushPoC_DcacheRegion((vm_offset_t)entries, length);
		if (!dd_invalidate()) {
			return -1;
		}
		OSSafeReleaseNULL(dodge_scan.memory[index]);
	}
	for (unsigned off = 0; off < bytes; off += DD_PAGE) {
		uint64_t pa = kvtophys((vm_offset_t)(s->kpixels + off));
		if (!pa || (pa & 4095) || pa >= (1ull << 36) || !pmap_valid_address(pa)) {
			bzero(entries, length);
			FlushPoC_DcacheRegion((vm_offset_t)entries, length);
			return -1;
		}
		entries[off / DD_PAGE] = dd_leaf(pa, dodge_scan.attr);
	}
	mem->retain();
	dodge_scan.memory[index] = mem;
	dodge_scan.size[index] = bytes;
	FlushPoC_DcacheRegion((vm_offset_t)entries, length);
	dodge_scan.bound++;
	return (int)index;
}

static void
dd_point(uint32_t addr, uint32_t stride)
{
	__builtin_arm_dsb(0xf);
	for (unsigned p = 0; p < 2; p++) {
		uint32_t base = DD_MDP_OFF + dd_pipe_tbl[p].base;
		dd_mdss_wr(base + DD_SSPP_YSTRIDE0, stride);
		dd_mdss_wr(base + DD_SSPP_SRC0_ADDR, addr);
	}
	dd_mdss_wr(dd_ctl_off(dd_flip.ctl) + DD_CTL_FLUSH, dd_flip.flush);
	dodge_scan.before = dodge_counter(1);
	dd_mdss_wr(dd_ctl_off(dd_flip.ctl) + DD_CTL_START, 1);
}

static bool
dd_complete(uint32_t addr, uint32_t stride, bool sleep)
{
	for (unsigned i = 0, slept = 0; i < 1200; i++) {
		uint32_t delta = dodge_counter(1) - dodge_scan.before;
		if (delta > 1 || (addr < DD_SPLASH_PHYS && dd_fault())) {
			return false;
		}
		if (delta == 1 && dd_quiet()) {
			IODelay(25);
			if (!dd_quiet() || dodge_counter(1) - dodge_scan.before != 1) {
				continue;
			}
			for (unsigned p = 0; p < 2; p++) {
				uint32_t b = DD_MDP_OFF + dd_pipe_tbl[p].base;
				if (dd_mdss_rd(b + DD_SSPP_SRC0_ADDR) != addr ||
				    dd_mdss_rd(b + DD_SSPP_YSTRIDE0) != stride) {
					return false;
				}
			}
			return dd_route() && dd_ttbr() == dodge_scan.root;
		}
		uint32_t line = dd_mdss_rd(dd_write_line_reg());
		uint64_t elapsed = sleep ? micros(mach_absolute_time() - dodge_scan.began) : 0;

		if (sleep && slept < 18 && (elapsed < 6200 || elapsed > 9600) &&
		    (!line || line < 2350 || line == dd_flip.rows)) {
			unsigned ms = (elapsed < 1000 && !slept) ? 4u : 1u;
			IOSleep(ms);
			slept += ms;
		} else {
			IODelay(25);
		}
	}
	return false;
}

static void
dd_mirror(void)
{
	if (!dd_flip.va[0] || !dodge_scan.memory[dodge_scan.slot]) {
		return;
	}
	uint8_t * dst = dd_flip.va[0];
	const uint8_t * src = (const uint8_t *)dodge_scan.memory[dodge_scan.slot]->getBytesNoCopy() + PAGE_SIZE;

	for (unsigned y = 0; y < DD_PANEL_H; y++) {
		memcpy(dst + (size_t)y * DD_PANEL_STRIDE, src + (size_t)y * dodge_scan.stride, DD_PANEL_STRIDE);
	}
	__builtin_arm_dsb(0xf);
	loader_screen_shown(dd_flip.pa[0]);
}

static bool
dd_restore(void)
{
	if (!dodge_scan.switched) {
		return !dodge_scan.stalled;
	}
	if (dodge_scan.pending && !dd_complete(DD_BASE + DD_SLOT * dodge_scan.slot, dodge_scan.stride, false)) {
		return false;
	}
	if (!dd_quiet() || !dd_route() || dd_ttbr() != dodge_scan.root) {
		return false;
	}
	if (dodge_scan.onscreen) {
		dd_mirror();
		dd_point((uint32_t)dd_flip.pa[0], DD_PANEL_STRIDE);
		if (!dd_complete((uint32_t)dd_flip.pa[0], DD_PANEL_STRIDE, false)) {
			return false;
		}
		dodge_scan.onscreen = false;
	}
	return dd_switch(false);
}
