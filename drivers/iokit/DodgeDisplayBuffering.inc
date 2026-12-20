/*
 * OnePlus 13 (dodge / SM8750), DPU 12.0 dual-pipe (vig0/vig1) display handoff
 * verifier for active zero-copy scanout (dodge_direct=2).
 *
 * Included by MiniIOMobileFramebuffer.cpp before DodgeRefreshMin.inc.
 * Keeps inherited timing, format, scaling, mixers and DSI commands untouched.
 */
extern "C" boolean_t pmap_valid_address(uint64_t addr);
extern "C" uint64_t kvtophys(vm_offset_t va);
extern "C" void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);

enum {
	DD_MDSS_PHYS            = 0x0ae00000u,
	DD_MDSS_SIZE            = 0x00094000u,
	DD_MDP_OFF              = 0x00001000u,
	DD_CTL_BASE             = 0x00015000u,
	DD_INTF_BASE            = 0x00034000u,
	DD_SPLASH_PHYS          = 0xfc800000u,
	DD_SPLASH_SIZE          = 43u << 20,

	DD_CTL_FLUSH            = 0x018u,
	DD_CTL_START            = 0x01cu,
	DD_CTL_INTF_ACTIVE      = 0x0f4u,
	DD_CTL_FETCH_ACTIVE     = 0x0fcu,
	DD_CTL_PIPE_ACTIVE      = 0x12cu,
	DD_CTL_FLUSH_CTL        = 1u << 17,

	DD_INTF_MDP_FRAMES      = 0x0a4u,
	DD_INTF_FRAME_COUNT     = 0x0acu,
	DD_INTF_TEAR_ENABLE     = 0x284u,
	DD_INTF_TEAR_COUNT      = 0x298u,
	DD_INTF_TEAR_LINE_COUNT = 0x2b0u,
	DD_INTF_AUTOREFRESH     = 0x2b4u,
	DD_INTF_AUTO_STATUS     = 0x2c0u,
	DD_INTF_TEAR_VSYNC      = 0x288u,

	DD_EXTERNAL_TE          = 1u << 20,
	DD_AUTOREFRESH_ENABLE   = 1u << 31,

	DD_SSPP_SRC_SIZE        = 0x000u,
	DD_SSPP_SRC_XY          = 0x008u,
	DD_SSPP_OUT_SIZE        = 0x00cu,
	DD_SSPP_OUT_XY          = 0x010u,
	DD_SSPP_SRC0_ADDR       = 0x014u,
	DD_SSPP_YSTRIDE0        = 0x024u,
	DD_SSPP_SRC_FORMAT      = 0x030u,

	DD_PIPES                = 10,
	DD_PANEL_W              = 1440u,
	DD_PANEL_H              = 3168u,
	DD_PANEL_STRIDE         = 5760u,
};

static inline uint32_t dd_ctl_off(unsigned c) { return DD_MDP_OFF + DD_CTL_BASE + 0x1000u * c; }
static inline uint32_t dd_intf_off(unsigned n) { return DD_MDP_OFF + DD_INTF_BASE + 0x1000u * n; }

static const struct {
	uint32_t base;
	uint32_t flush;
} dd_pipe_tbl[DD_PIPES] = {
	{ 0x04000u, 1u << 0 },  { 0x06000u, 1u << 1 },  { 0x08000u, 1u << 2 },  { 0x0a000u, 1u << 18 },
	{ 0x24000u, 1u << 6 },  { 0x26000u, 1u << 7 },  { 0x28000u, 1u << 13 },
	{ 0x2a000u, 1u << 14 }, { 0x2c000u, 1u << 15 }, { 0x2e000u, 1u << 16 },
};

static struct {
	vm_offset_t     mdss;
	uint32_t        ctl;
	uint32_t        intf;
	uint32_t        intfs;
	uint32_t        pipes;
	uint32_t        flush;
	uint32_t        offset[DD_PIPES];
	uint32_t        use_tear;
	uint32_t        before[3];
	uint64_t        pa[2];
	uint8_t *       va[2];
	uint32_t        bytes;
	uint32_t        rows;
	unsigned        shown;
	unsigned        target;
	bool            use_mdp;
	bool            pending;
	bool            need_start;
	bool            verified;
	uint64_t        flips;
	uint64_t        taken;
} dd_flip;

static inline uint32_t
dd_mdss_rd(uint32_t off)
{
	const uint32_t v = *(volatile uint32_t *)(dd_flip.mdss + off);

	__builtin_arm_dsb(0xf);
	return v;
}

static inline void
dd_mdss_wr(uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(dd_flip.mdss + off) = val;
	__builtin_arm_dsb(0xf);
}

static uint32_t
dodge_counter(unsigned n)
{
	if (n == 1 && dd_flip.use_mdp) {
		return dd_mdss_rd(dd_intf_off(1) + DD_INTF_MDP_FRAMES);
	}
	return (dd_flip.use_tear & (1u << n)) ?
	    (dd_mdss_rd(dd_intf_off(n) + DD_INTF_TEAR_COUNT) >> 16) :
	    dd_mdss_rd(dd_intf_off(n) + DD_INTF_FRAME_COUNT);
}

static bool
dodge_sources_match(uint64_t pa)
{
	for (unsigned p = 0; p < DD_PIPES; p++) {
		if ((dd_flip.pipes & (1u << p)) &&
		    dd_mdss_rd(DD_MDP_OFF + dd_pipe_tbl[p].base + DD_SSPP_SRC0_ADDR) != (uint32_t)(pa + dd_flip.offset[p])) {
			return false;
		}
	}
	return true;
}

static bool
dodge_sources(uint32_t active, uint64_t fb, uint32_t bytes)
{
	if (!active || (active & ~0x000f003fu)) {
		return false;
	}
	uint32_t covered = 0, format = 0, pipes = 0, flush = DD_CTL_FLUSH_CTL;

	for (unsigned p = 0; p < DD_PIPES; p++) {
		uint32_t bit = 1u << (p < 4 ? p + 16 : p - 4);
		if (!(active & bit)) {
			continue;
		}
		uint32_t base = DD_MDP_OFF + dd_pipe_tbl[p].base;
		uint32_t addr = dd_mdss_rd(base + DD_SSPP_SRC0_ADDR);
		uint32_t size = dd_mdss_rd(base + DD_SSPP_SRC_SIZE);
		uint32_t src = dd_mdss_rd(base + DD_SSPP_SRC_XY);
		uint32_t dst = dd_mdss_rd(base + DD_SSPP_OUT_XY);
		uint32_t fmt = dd_mdss_rd(base + DD_SSPP_SRC_FORMAT);
		uint32_t width = size & 0xffffu;

		if (addr < fb || addr >= fb + bytes || (addr & 3u) || (size >> 16) != DD_PANEL_H ||
		    size != dd_mdss_rd(base + DD_SSPP_OUT_SIZE) || src >= DD_PANEL_W || dst >= DD_PANEL_W ||
		    (addr - fb) + 4u * src != 4u * dst ||
		    (dd_mdss_rd(base + DD_SSPP_YSTRIDE0) & 0xffffu) != DD_PANEL_STRIDE ||
		    (fmt >> 30) != 0 || ((fmt >> 9) & 3u) != 3u ||
		    (fmt & ((1u << 22) | (3u << 19) | (1u << 11))) || (pipes && fmt != format)) {
			return false;
		}
		uint32_t half = (width == DD_PANEL_W && dst == 0) ? 3u :
		    (width == 720 && dst == 0) ? 1u : (width == 720 && dst == 720) ? 2u : 0u;
		if (!half || (covered & half)) {
			return false;
		}
		covered |= half;
		format = fmt;
		pipes |= 1u << p;
		flush |= dd_pipe_tbl[p].flush;
		dd_flip.offset[p] = (uint32_t)(addr - fb);
	}
	if (covered != 3u) {
		return false;
	}
	dd_flip.pipes = pipes;
	dd_flip.flush = flush;
	return true;
}

static bool
dodge_display_verify(uint64_t fb, uint8_t * base, uint32_t bytes, uint32_t rows)
{
	if (!base || fb != DD_SPLASH_PHYS || rows != DD_PANEL_H || bytes != DD_PANEL_STRIDE * DD_PANEL_H) {
		IOLog("dodge: verify rejected fb=%#llx base=%p rows=%u bytes=%u\n",
		    (unsigned long long)fb, base, rows, bytes);
		return false;
	}
	dd_flip = {};
	dd_flip.mdss = (vm_offset_t)mapPhysical(DD_MDSS_PHYS, DD_MDSS_SIZE, kIOMapInhibitCache);
	if (!dd_flip.mdss) {
		IOLog("dodge: MDSS map failed\n");
		return false;
	}
	if (dd_mdss_rd(DD_MDP_OFF) != 0xc0000000u) {
		IOLog("dodge: unexpected DPU rev %#x\n", dd_mdss_rd(DD_MDP_OFF));
		return false;
	}
	uint32_t intfs = 0, ctl = 0;

	for (unsigned c = 0; c < 6; c++) {
		uint32_t mask = dd_mdss_rd(dd_ctl_off(c) + DD_CTL_INTF_ACTIVE);
		if (!mask) {
			continue;
		}
		if (intfs || (mask & ~6u)) {
			IOLog("dodge: ambiguous display route ctl%u intf %#x\n", c, mask);
			return false;
		}
		intfs = mask;
		ctl = c;
	}
	if (!intfs || !(intfs & 2u)) {
		IOLog("dodge: INTF1 not active (intfs=%#x)\n", intfs);
		return false;
	}
	uint32_t control = dd_ctl_off(ctl);
	uint32_t fetch = dd_mdss_rd(control + DD_CTL_FETCH_ACTIVE);
	uint32_t active = dd_mdss_rd(control + DD_CTL_PIPE_ACTIVE);
	uint32_t f0 = dd_mdss_rd(dd_intf_off(1) + DD_INTF_FRAME_COUNT);
	uint32_t t0 = dd_mdss_rd(dd_intf_off(1) + DD_INTF_TEAR_COUNT) >> 16;

	IOLog("dodge: scanout ctl%u intf %#x fetch %#x active %#x\n", ctl, intfs, fetch, active);
	IOSleep(200);
	uint32_t df = dd_mdss_rd(dd_intf_off(1) + DD_INTF_FRAME_COUNT) - f0;
	uint32_t dt = ((dd_mdss_rd(dd_intf_off(1) + DD_INTF_TEAR_COUNT) >> 16) - t0) & 0xffffu;
	uint32_t use_tear = 0;
	uint32_t count = df;

	if (!count) {
		count = dt;
		use_tear = 2u;
	}
	if (!count || count > 120) {
		IOLog("dodge: counter check failed (df=%u dt=%u)\n", df, dt);
		return false;
	}
	if ((active && fetch && active != fetch) ||
	    dd_mdss_rd(control + DD_CTL_INTF_ACTIVE) != intfs ||
	    dd_mdss_rd(control + DD_CTL_FETCH_ACTIVE) != fetch ||
	    dd_mdss_rd(control + DD_CTL_PIPE_ACTIVE) != active ||
	    dd_mdss_rd(control + DD_CTL_FLUSH) != 0 ||
	    !dodge_sources(fetch ? fetch : active, fb, bytes)) {
		IOLog("dodge: inherited scanout does not match native frame\n");
		return false;
	}
	dd_flip.ctl = ctl;
	dd_flip.intf = 1;
	dd_flip.intfs = intfs;
	dd_flip.use_tear = use_tear;
	dd_flip.pa[0] = fb;
	dd_flip.va[0] = base;
	dd_flip.bytes = bytes;
	dd_flip.rows = rows;
	dd_flip.shown = 0;
	dd_flip.verified = true;
	IOLog("dodge: scanout verified ctl%u intf1 pipes %#x flush %#x TE %#x (df=%u dt=%u)\n",
	    ctl, dd_flip.pipes, dd_flip.flush, use_tear, df, dt);
	return true;
}
