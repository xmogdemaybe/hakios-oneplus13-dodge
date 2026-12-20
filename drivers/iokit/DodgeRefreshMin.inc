/*
 * Minimal INTF1 AUTOREFRESH (0x2b4) stop/drain/warmup/restore for dodge_direct=2.
 * Does NOT require 120 Hz DCS switching: works with whatever sync register
 * (0x180064 or 0x180032, or other handed-off value) the bootloader configured.
 *
 * Included by MiniIOMobileFramebuffer.cpp after DodgeDisplayBuffering.inc.
 */
enum {
	DD_DSI0_PHYS_DEFAULT    = 0x0ae94000u,
	DD_DSI_SIZE             = 0x00001000u,
	DD_DSI_HW_VERSION       = 0x000u,
	DD_DSI_CTRL             = 0x004u,
	DD_DSI_STATUS           = 0x008u,
	DD_DSI_TRIG_CTRL        = 0x084u,
	DD_DSI_TPG_CTRL         = 0x100u,
	DD_DSI_CTRL_ON          = 0x005u,
	DD_DSI_STATUS_DMA_BUSY  = 0x002u,
	DD_DSI_STATUS_MDP_BUSY  = 0x004u,
	DD_DSI_TRIG_DMA_SW      = 0x004u,
};

static struct {
	vm_offset_t     dsi;
	uint32_t        boot_vsync;
	uint32_t        boot_auto;
	bool            triggered;
	bool            restored;
} dd_refresh;

static inline uint32_t dd_vsync_reg(void) { return dd_intf_off(1) + DD_INTF_TEAR_VSYNC; }
static inline uint32_t dd_auto_reg(void) { return dd_intf_off(1) + DD_INTF_AUTOREFRESH; }
static inline uint32_t dd_auto_status_reg(void) { return dd_intf_off(1) + DD_INTF_AUTO_STATUS; }
static inline uint32_t dd_write_line_reg(void) { return dd_intf_off(1) + DD_INTF_TEAR_LINE_COUNT; }
static inline uint32_t dd_mdp_frames_reg(void) { return dd_intf_off(1) + DD_INTF_MDP_FRAMES; }
static inline uint32_t dd_intf_frames(void) { return dd_mdss_rd(dd_intf_off(1) + DD_INTF_FRAME_COUNT); }

static inline uint32_t
dd_dsi_rd(uint32_t off)
{
	const uint32_t v = *(volatile uint32_t *)(dd_refresh.dsi + off);

	__builtin_arm_dsb(0xf);
	return v;
}

static bool
dodge_dsi_idle(uint32_t limit_us)
{
	if (!dd_refresh.dsi) {
		return false;
	}
	for (uint32_t i = 0; i < limit_us; i += 25) {
		if (!(dd_dsi_rd(DD_DSI_STATUS) & (DD_DSI_STATUS_DMA_BUSY | DD_DSI_STATUS_MDP_BUSY))) {
			return true;
		}
		IODelay(25);
	}
	return false;
}

static bool
dodge_tx_idle(void)
{
	if (!dd_refresh.dsi) {
		return false;
	}
	uint32_t line = dd_mdss_rd(dd_write_line_reg());

	return (line == 0 || line == dd_flip.rows) &&
	    !(dd_dsi_rd(DD_DSI_STATUS) & (DD_DSI_STATUS_DMA_BUSY | DD_DSI_STATUS_MDP_BUSY));
}

static bool
dodge_demand_failure(const char * stage, unsigned index)
{
	uint32_t ctl = dd_ctl_off(dd_flip.ctl);

	IOLog("dodge: refresh stopped at %s[%u]: auto %#x status %#x line %u DSI %#x "
	    "flush %#x start %#x INTF %u MDP %u\n", stage, index,
	    dd_mdss_rd(dd_auto_reg()), dd_mdss_rd(dd_auto_status_reg()),
	    dd_mdss_rd(dd_write_line_reg()), dd_dsi_rd(DD_DSI_STATUS),
	    dd_mdss_rd(ctl + DD_CTL_FLUSH), dd_mdss_rd(ctl + DD_CTL_START),
	    dd_intf_frames(), dd_mdss_rd(dd_mdp_frames_reg()));
	return false;
}

static unsigned
dodge_quiet_counters(void)
{
	uint32_t initial = dd_intf_frames(), busy = dd_mdss_rd(dd_auto_status_reg());
	uint32_t line = dd_mdss_rd(dd_intf_off(1) + DD_INTF_TEAR_COUNT) & 0xffffu;
	unsigned edges = 0;

	for (unsigned i = 0; i < 40; i++) {
		IOSleep(1);
		uint32_t next = dd_mdss_rd(dd_intf_off(1) + DD_INTF_TEAR_COUNT) & 0xffffu;
		edges += next < line;
		line = next;
		if (edges >= 2 && dodge_tx_idle()) {
			break;
		}
	}
	if (edges < 2 || !dodge_tx_idle()) {
		return 0;
	}
	uint32_t panel = dd_intf_frames(), mdp = dd_mdss_rd(dd_mdp_frames_reg());

	for (unsigned i = 0; i < 35; i++) {
		IOSleep(1);
		if (!dodge_tx_idle() || (dd_mdss_rd(dd_auto_reg()) & DD_AUTOREFRESH_ENABLE)) {
			return 0;
		}
	}
	uint32_t a = dd_intf_frames() - panel, b = dd_mdss_rd(dd_mdp_frames_reg()) - mdp;

	IOLog("dodge: handoff drained %u, busy %#x -> %#x, quiet INTF %u MDP %u\n",
	    panel - initial, busy, dd_mdss_rd(dd_auto_status_reg()), a, b);
	return (a == 0 ? 1u : 0u) | (b == 0 ? 2u : 0u);
}

static void
dodge_boot_point(void)
{
	__builtin_arm_dsb(0xf);
	for (unsigned p = 0; p < DD_PIPES; p++) {
		if (!(dd_flip.pipes & (1u << p))) {
			continue;
		}
		uint32_t base = DD_MDP_OFF + dd_pipe_tbl[p].base;
		dd_mdss_wr(base + DD_SSPP_YSTRIDE0, DD_PANEL_STRIDE);
		dd_mdss_wr(base + DD_SSPP_SRC0_ADDR, (uint32_t)(dd_flip.pa[0] + dd_flip.offset[p]));
	}
	dd_mdss_wr(dd_ctl_off(dd_flip.ctl) + DD_CTL_FLUSH, dd_flip.flush);
	dd_flip.before[1] = dodge_counter(1);
	dd_mdss_wr(dd_ctl_off(dd_flip.ctl) + DD_CTL_START, 1);
}

static bool
dodge_boot_transfer(const char * stage, unsigned index, unsigned candidates)
{
	if (!dodge_tx_idle()) {
		return dodge_demand_failure(stage, index);
	}
	uint32_t panel = dd_intf_frames(), mdp = dd_mdss_rd(dd_mdp_frames_reg());

	dodge_boot_point();
	for (unsigned i = 0; i < 20 && !(dd_dsi_rd(DD_DSI_STATUS) & DD_DSI_STATUS_MDP_BUSY); i++) {
		IOSleep(1);
	}
	if (!(dd_dsi_rd(DD_DSI_STATUS) & DD_DSI_STATUS_MDP_BUSY)) {
		return dodge_demand_failure("no DSI start", index);
	}
	IOSleep(3);
	if (!dodge_dsi_idle(10000)) {
		return dodge_demand_failure("DSI busy", index);
	}
	for (unsigned i = 0; i < 40; i++) {
		uint32_t a = dd_intf_frames() - panel, b = dd_mdss_rd(dd_mdp_frames_reg()) - mdp;
		if (candidates && (!(candidates & 1u) || a != 1) && (candidates & 2u) && b == 1) {
			dd_flip.use_mdp = true;
			dd_flip.before[1] = mdp;
		}
		bool valid = dd_flip.use_mdp ? (b == 1) : (a == 1 && (!candidates || (candidates & 1u)));
		if (valid && dodge_tx_idle() &&
		    !(dd_mdss_rd(dd_ctl_off(dd_flip.ctl) + DD_CTL_FLUSH) & dd_flip.flush) &&
		    dodge_sources_match(dd_flip.pa[0])) {
			if (candidates) {
				IOLog("dodge: demand counter %s\n", dd_flip.use_mdp ? "MDP" : "INTF");
			}
			return true;
		}
		IODelay(25);
	}
	IOLog("dodge: demand deltas INTF %u MDP %u\n", dd_intf_frames() - panel, dd_mdss_rd(dd_mdp_frames_reg()) - mdp);
	return dodge_demand_failure(stage, index);
}

static bool
dodge_refresh_restore(void)
{
	if (!dd_refresh.triggered || dd_refresh.restored) {
		return true;
	}
	const uint32_t target = dd_refresh.boot_auto ? dd_refresh.boot_auto : 0x80000001u;

	dd_mdss_wr(dd_auto_reg(), target);
	if (dd_mdss_rd(dd_auto_reg()) != target) {
		return false;
	}
	dd_flip.need_start = false;
	dd_flip.use_mdp = false;
	dd_refresh.triggered = false;
	dd_refresh.restored = true;
	return true;
}

static bool
dodge_refresh_min_start(void)
{
	if (!dd_flip.verified || dd_flip.ctl != 0 || dd_flip.intf != 1 || dd_flip.intfs != 2 || dd_flip.use_tear) {
		IOLog("dodge: refresh skipped, unexpected route (ctl=%u intf=%u intfs=%#x tear=%#x)\n",
		    dd_flip.ctl, dd_flip.intf, dd_flip.intfs, dd_flip.use_tear);
		return false;
	}
	const uint32_t sync = dd_mdss_rd(dd_vsync_reg());
	const uint32_t repeat = dd_mdss_rd(dd_auto_reg());

	IOLog("dodge: refresh handoff sync %#x auto %#x intf1_cfg %#x te_en %#x\n",
	    sync, repeat, dd_mdss_rd(dd_intf_off(1)), dd_mdss_rd(dd_intf_off(1) + DD_INTF_TEAR_ENABLE));
	if (repeat != 0x80000001u || dd_mdss_rd(dd_intf_off(1)) != 0 ||
	    !(dd_mdss_rd(dd_intf_off(1) + DD_INTF_TEAR_ENABLE) & 1u)) {
		IOLog("dodge: refresh skipped, unexpected TE/auto config\n");
		return false;
	}
	const struct hakios_board * board = hakios_board();
	const uint32_t dsi_phys = (board && board->backlight.dsi) ? board->backlight.dsi : DD_DSI0_PHYS_DEFAULT;

	dd_refresh.dsi = (vm_offset_t)mapPhysical(dsi_phys, DD_DSI_SIZE, kIOMapInhibitCache);
	if (!dd_refresh.dsi || dd_dsi_rd(DD_DSI_HW_VERSION) != 0x20090000u ||
	    (dd_dsi_rd(DD_DSI_CTRL) & 7u) != DD_DSI_CTRL_ON ||
	    (dd_dsi_rd(DD_DSI_TRIG_CTRL) & 15u) != DD_DSI_TRIG_DMA_SW ||
	    dd_dsi_rd(DD_DSI_TPG_CTRL)) {
		IOLog("dodge: refresh skipped, incompatible DSI0 @%#x\n", dsi_phys);
		return false;
	}
	dd_refresh.boot_vsync = sync;
	dd_refresh.boot_auto = repeat;
	dd_refresh.restored = false;
	if (!dodge_dsi_idle(10000) || (dd_mdss_rd(dd_ctl_off(dd_flip.ctl) + DD_CTL_FLUSH) & dd_flip.flush)) {
		return dodge_demand_failure("entry", 0);
	}
	dd_refresh.triggered = true;
	dd_mdss_wr(dd_vsync_reg(), sync & ~DD_EXTERNAL_TE);
	dd_mdss_wr(dd_auto_reg(), repeat & ~DD_AUTOREFRESH_ENABLE);
	dd_mdss_wr(dd_vsync_reg(), sync);
	if (dd_mdss_rd(dd_vsync_reg()) != sync || (dd_mdss_rd(dd_auto_reg()) & DD_AUTOREFRESH_ENABLE)) {
		dodge_refresh_restore();
		return dodge_demand_failure("disable", 0);
	}
	unsigned candidates = dodge_quiet_counters();
	if (!candidates) {
		dodge_refresh_restore();
		return dodge_demand_failure("drain", 0);
	}
	dd_flip.need_start = true;
	for (unsigned i = 0; i < 3; i++) {
		if (!dodge_boot_transfer("warmup", i, i == 0 ? candidates : 0)) {
			dodge_refresh_restore();
			return false;
		}
	}
	IOLog("dodge: minimal demand mode active (sync %#x, counter %s)\n",
	    sync, dd_flip.use_mdp ? "MDP" : "INTF");
	return true;
}
