extern "C" {
extern lck_mtx_t hakios_smmu_lock;
}

static inline uint32_t
ddp_read(volatile const uint32_t * base, uint32_t off)
{
	const uint32_t v = base[off / 4];

	__builtin_arm_dsb(0xf);
	return v;
}

static inline uint64_t
ddp_read64(volatile const uint32_t * base, uint32_t off)
{
	const uint64_t lo = ddp_read(base, off);
	const uint64_t hi = ddp_read(base, off + 4);

	return lo | (hi << 32);
}

/* Strictly read-only DPU 12.0 + Apps SMMU handoff probe (dodge_direct=1). */
void
IOMobileFramebuffer::dodgeScanoutProbe(void)
{
	const struct hakios_board * board = hakios_board();

	if (board == NULL || board->name == NULL || strcmp(board->name, "dodge") != 0) {
		return;
	}
	IOLog("dodge-probe: start (fb %#llx, %ux%u, stride %u)\n",
	    (unsigned long long) vinfo.v_physaddr, fPanelWidth, fPanelHeight, fRowBytes);

	/* Verify display clocks and GDSCR before touching DPU 0x0ae01000 (SM8750 offsets from dispcc-sm8750 / gcc-sm8750). */
	volatile const uint32_t * gcc = (volatile const uint32_t *) mapPhysical(0x00127000UL, 0x1000, kIOMapInhibitCache);
	volatile const uint32_t * dispcc = (volatile const uint32_t *) mapPhysical(0x0af00000UL, 0x10000, kIOMapInhibitCache);
	if (gcc == NULL || dispcc == NULL) {
		IOLog("dodge-probe: abort: clock map failed (gcc %p dispcc %p)\n", gcc, dispcc);
		return;
	}
	const uint32_t gcc_ahb = ddp_read(gcc, 0x004);
	const uint32_t disp_ahb = ddp_read(dispcc, 0x80b0);
	const uint32_t disp_mdp = ddp_read(dispcc, 0x8010);
	const uint32_t disp_gdsc = ddp_read(dispcc, 0x9000);
	const uint32_t dt_gdsc = board->clocks.dispcc_mdss_gdscr ? ddp_read(dispcc, board->clocks.dispcc_mdss_gdscr) : 0;
	const uint32_t dt_ahb = board->clocks.dispcc_mdss_ahb_cbcr ? ddp_read(dispcc, board->clocks.dispcc_mdss_ahb_cbcr) : 0;
	const bool gcc_ok = !(gcc_ahb >> 31) || (gcc_ahb & 2u);
	const bool ahb_ok = !(disp_ahb >> 31) || (disp_ahb & 2u);
	const bool mdp_ok = !(disp_mdp >> 31) || (disp_mdp & 2u);
	const bool gdsc_ok = (disp_gdsc >> 31) != 0;

	IOLog("dodge-probe: clk gcc_ahb=%#x disp_ahb=%#x disp_mdp=%#x disp_gdsc=%#x (dt gdsc@%#x=%#x ahb@%#x=%#x)\n",
	    gcc_ahb, disp_ahb, disp_mdp, disp_gdsc,
	    board->clocks.dispcc_mdss_gdscr, dt_gdsc, board->clocks.dispcc_mdss_ahb_cbcr, dt_ahb);
	if (!gcc_ok || !ahb_ok || !mdp_ok || !gdsc_ok) {
		IOLog("dodge-probe: abort: display clocks/GDSCR not active (gcc=%u ahb=%u mdp=%u gdsc=%u)\n",
		    (unsigned) gcc_ok, (unsigned) ahb_ok, (unsigned) mdp_ok, (unsigned) gdsc_ok);
		return;
	}

	/* Read-only DPU 12.0 dump (0x0ae00000, size 0x94000). */
	volatile const uint32_t * mdss = (volatile const uint32_t *) mapPhysical(0x0ae00000UL, 0x94000, kIOMapInhibitCache);
	if (mdss == NULL) {
		IOLog("dodge-probe: abort: MDSS map failed\n");
		return;
	}
	static const uint32_t mdp_off = 0x1000u;
	static const struct {
		const char * name;
		uint32_t base;
	} pipes[10] = {
		{ "vig0", 0x4000 }, { "vig1", 0x6000 }, { "vig2", 0x8000 }, { "vig3", 0xa000 },
		{ "dma0", 0x24000 }, { "dma1", 0x26000 }, { "dma2", 0x28000 },
		{ "dma3", 0x2a000 }, { "dma4", 0x2c000 }, { "dma5", 0x2e000 },
	};
	const uint32_t rev = ddp_read(mdss, mdp_off);
	IOLog("dodge-probe: dpu rev=%#x (expect 0xc0000000)\n", rev);

	uint32_t active_pipes = 0;
	for (unsigned c = 0; c < 6; c++) {
		const uint32_t ctl = mdp_off + 0x15000u + 0x1000u * c;
		const uint32_t intf_act = ddp_read(mdss, ctl + 0x0f4);
		const uint32_t fetch_act = ddp_read(mdss, ctl + 0x0fc);
		const uint32_t pipe_act = ddp_read(mdss, ctl + 0x12c);
		const uint32_t flush = ddp_read(mdss, ctl + 0x018);

		if (intf_act || fetch_act || pipe_act || flush) {
			IOLog("dodge-probe: ctl%u intf=%#x fetch=%#x pipe_act=%#x flush=%#x\n",
			    c, intf_act, fetch_act, pipe_act, flush);
			active_pipes |= fetch_act ? fetch_act : pipe_act;
		}
	}
	for (unsigned p = 0; p < 10; p++) {
		const uint32_t bit = 1u << (p < 4 ? p + 16 : p - 4);
		if (!(active_pipes & bit)) {
			continue;
		}
		const uint32_t b = mdp_off + pipes[p].base;
		IOLog("dodge-probe: pipe %s src_size=%#x src_xy=%#x out_size=%#x out_xy=%#x addr=%#x stride=%u fmt=%#x op=%#x\n",
		    pipes[p].name, ddp_read(mdss, b + 0x00), ddp_read(mdss, b + 0x08),
		    ddp_read(mdss, b + 0x0c), ddp_read(mdss, b + 0x10),
		    ddp_read(mdss, b + 0x14), ddp_read(mdss, b + 0x24),
		    ddp_read(mdss, b + 0x30), ddp_read(mdss, b + 0x38));
	}
	for (unsigned n = 1; n <= 2; n++) {
		const uint32_t intf = mdp_off + 0x34000u + 0x1000u * n;
		IOLog("dodge-probe: intf%u mdp_frames=%u frame_count=%u tear_count=%#x autorefresh=%#x\n",
		    n, ddp_read(mdss, intf + 0xa4), ddp_read(mdss, intf + 0xac),
		    ddp_read(mdss, intf + 0x298), ddp_read(mdss, intf + 0x2b4));
	}

	/* Read-only Apps SMMU dump (0x15000000, size 0x100000) under hakios_smmu_lock. */
	lck_mtx_lock(&hakios_smmu_lock);
	volatile const uint32_t * smmu = (volatile const uint32_t *) mapPhysical(0x15000000UL, 0x100000, kIOMapInhibitCache);
	if (smmu == NULL) {
		lck_mtx_unlock(&hakios_smmu_lock);
		IOLog("dodge-probe: abort: Apps SMMU map failed\n");
		return;
	}
	const uint32_t scr0 = ddp_read(smmu, 0x000);
	const uint32_t idr0 = ddp_read(smmu, 0x020);
	const uint32_t idr1 = ddp_read(smmu, 0x024);
	const uint32_t idr2 = ddp_read(smmu, 0x028);
	const uint32_t sgfsr = ddp_read(smmu, 0x048);
	const uint32_t nr = idr0 & 0xffu;
	const uint32_t banks = idr1 & 0xffu;
	const uint32_t pages = 2u << ((idr1 >> 28) & 7u);

	IOLog("dodge-probe: smmu scr0=%#x idr0=%#x idr1=%#x idr2=%#x sgfsr=%#x streams=%u banks=%u pages=%u\n",
	    scr0, idr0, idr1, idr2, sgfsr, nr, banks, pages);

	uint32_t matched_bank = banks;
	unsigned matched_slot = nr;
	for (unsigned i = 0; i < nr && i < 256; i++) {
		const uint32_t smr = ddp_read(smmu, 0x800 + 4 * i);
		const uint32_t s2cr = ddp_read(smmu, 0xc00 + 4 * i);
		if (smr == UINT32_MAX || s2cr == UINT32_MAX || !(smr >> 31)) {
			continue;
		}
		if (((smr ^ 0x800u) & 0x7fffu & ~((smr >> 16) | 2u)) != 0) {
			continue;
		}
		IOLog("dodge-probe: smr[%u]=%#x s2cr[%u]=%#x\n", i, smr, i, s2cr);
		if (matched_bank == banks && (s2cr & 0x30000u) == 0 && (s2cr & 0xffu) < banks) {
			matched_bank = s2cr & 0xffu;
			matched_slot = i;
		}
	}
	if (matched_bank < banks && pages + matched_bank <= 256) {
		bool shared = false;
		for (unsigned i = 0; i < nr && i < 256; i++) {
			if (i == matched_slot) {
				continue;
			}
			const uint32_t smr = ddp_read(smmu, 0x800 + 4 * i);
			const uint32_t s2cr = ddp_read(smmu, 0xc00 + 4 * i);
			if (smr != UINT32_MAX && (smr >> 31) && (s2cr & 0x300ffu) == matched_bank) {
				IOLog("dodge-probe: cb%u shared with slot %u smr=%#x s2cr=%#x\n",
				    matched_bank, i, smr, s2cr);
				shared = true;
			}
		}
		const uint32_t cb = (pages + matched_bank) * 0x1000u;
		IOLog("dodge-probe: cb%u shared=%u cbar=%#x cba2r=%#x sctlr=%#x tcr2=%#x ttbr0=%#llx ttbr1=%#llx tcr=%#x mair0=%#x mair1=%#x fsr=%#x\n",
		    matched_bank, (unsigned) shared,
		    ddp_read(smmu, 0x1000 + 4 * matched_bank),
		    ddp_read(smmu, 0x1800 + 4 * matched_bank),
		    ddp_read(smmu, cb + 0x00), ddp_read(smmu, cb + 0x10),
		    (unsigned long long) ddp_read64(smmu, cb + 0x20),
		    (unsigned long long) ddp_read64(smmu, cb + 0x28),
		    ddp_read(smmu, cb + 0x30), ddp_read(smmu, cb + 0x38),
		    ddp_read(smmu, cb + 0x3c), ddp_read(smmu, cb + 0x58));
	} else {
		IOLog("dodge-probe: no dedicated display bank found (matched_bank=%u banks=%u)\n",
		    matched_bank, banks);
	}
	lck_mtx_unlock(&hakios_smmu_lock);
	IOLog("dodge-probe: done\n");
}

void
IOMobileFramebuffer::flipStart(void)
{
	const struct hakios_board * board = hakios_board();
	size_t frame;
	unsigned count;

	fFront = 0;
	fPending = FLIP_NONE;
	if (gDodgeDirect == 1) {
		dodgeScanoutProbe();
		return;
	}
	if (gDodgeDirect == 2 && board != NULL && board->name != NULL && strcmp(board->name, "dodge") == 0) {
		const uint32_t bytes = fPanelHeight * fRowBytes;

		if (dodge_display_verify(vinfo.v_physaddr, fBase, bytes, fPanelHeight)) {
			IOLog("dodge: scanout verified; deferring demand-mode init to first present\n");
		} else {
			IOLog("dodge: direct scanout verify failed; falling back to software copy\n");
		}
		return;
	}
	if (!gFlip || board == NULL || board->display.scanout_pipe == 0 || board->display.ctl0 == 0 || board->display.flip_region == 0 ||
	    vinfo.v_physaddr == 0) {
		return;
	}
	/* the display block's registers have a clock only once it is turned on (the firmware takes it away: a read of the
	 * pipe without it was an SError, 205615-run.log): the panel scan's own start turns it on, as display_probe does */
	if (!hakios_display_scan_start()) {
		IOLog("MiniIOMobileFramebuffer: flipping: the display block's registers have no clock: off\n");
		return;
	}
	frame = ((size_t) fPanelHeight * fRowBytes + 0xfffff) & ~(size_t) 0xfffff;
	count = (unsigned) (board->display.flip_region / frame);
	count = count > FLIP_BUFFERS ? FLIP_BUFFERS : count;
	if (count < 2) {
		IOLog("MiniIOMobileFramebuffer: flipping: the reservation of %#x bytes holds %u frames of %zu: off\n", board->display.flip_region,
		    count, frame);
		return;
	}
	fPipeRegs = (volatile uint32_t *) mapPhysical(board->display.scanout_pipe, 0x1000, kIOMapInhibitCache);
	fCtlRegs = (volatile uint32_t *) mapPhysical(board->display.ctl0, 0x1000, kIOMapInhibitCache);
	fPipePhys = board->display.scanout_pipe;
	fCtlPhys = board->display.ctl0;
	fIntfPhys = board->display.intf;
	/* (the interface's number in CTL_INTF_FLUSH: DPU 7's interfaces 0x1000 apart from 0x34000 in the display block) */
	fIntfIndex = (board->display.intf & 0xfffff) >= 0x34000 ? ((board->display.intf & 0xfffff) - 0x34000) >> 12 : 1;
	if (fPipeRegs == NULL || fCtlRegs == NULL) {
		IOLog("MiniIOMobileFramebuffer: flipping: the pipe's or the control path's registers not mapped: off\n");
		return;
	}
	{
		hakios_mmio_watch("the scanout pipe's SRC0_ADDR", fPipePhys + SSPP_SRC0_ADDR);
		const uint32_t fetched = fPipeRegs[SSPP_SRC0_ADDR / 4];
		hakios_mmio_watch(NULL, 0);

		if (fetched != (uint32_t) vinfo.v_physaddr) {
			IOLog("MiniIOMobileFramebuffer: flipping: the pipe at %#x fetches %#x, not the framebuffer at %#llx: off\n",
			    board->display.scanout_pipe, fetched, (unsigned long long) vinfo.v_physaddr);
			return;
		}
	}
	fIntfRegs = board->display.intf != 0 ? (volatile uint32_t *) mapPhysical(board->display.intf, 0x1000, kIOMapInhibitCache) : NULL;
	fFlipPhys[0] = vinfo.v_physaddr;
	fFlipVirt[0] = fBase;
	/*
	 * The window server's frames first (scanout): the kernel's memory below 4 GB in one piece is some 25 MB by now, at the top
	 * of it -- the two buffers below took 21 MB of it, and then no piece of 5.8 MB was left for a frame of the window server's
	 * (scan3's run). Those frames are shown as they are; the buffers are for the frames drawn here, and with none of them a
	 * frame drawn here goes into the firmware's buffer: while one of the window server's is on the panel, at once, or else
	 * behind the panel's readout, as before flipping.
	 */
	unsigned scanSlots = gScanout ? MiniIOSurfaceSetScanout(fWidth, fHeight) : 0;
	/*
	 * (The rest of the firmware's reservation is not this kernel's: the first write into its second frame was an SError,
	 * 205354-run.log -- the hypervisor maps the framebuffer alone. The other buffers are this kernel's memory, in one piece
	 * each and below 4 GB, for the pipe's 32-bit address; whether the display controller may fetch from it is seen at the
	 * first flips: an underrun at the interface, and flipping is undone, the firmware's buffer shown again.)
	 */
	for (unsigned i = 1; i < count; i++) {
		fFlipMemory[i] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, frame, 0x00000000fffff000ULL);
		fFlipPhys[i] = fFlipMemory[i] != NULL ? fFlipMemory[i]->getPhysicalSegment(0, NULL, kIOMemoryMapperNone) : 0;
		fFlipVirt[i] = fFlipMemory[i] != NULL ? (uint8_t *) fFlipMemory[i]->getBytesNoCopy() : NULL;
		if (fFlipVirt[i] == NULL || fFlipPhys[i] == 0 || fFlipPhys[i] + frame > 0x100000000ULL) {
			IOLog("MiniIOMobileFramebuffer: flipping: no %zu KB in one piece below 4 GB for buffer %u (%#llx)%s\n", frame >> 10, i,
			    (unsigned long long) fFlipPhys[i], scanSlots != 0 ? ": the window server's frames shown as they are, and the firmware's "
			    "buffer" : ": off");
			OSSafeReleaseNULL(fFlipMemory[i]);
			fFlipVirt[i] = NULL;
			fFlipPhys[i] = 0;
			if (scanSlots == 0) {
				return;
			}
			count = i;
			break;
		}
		/* (what the panel shows now, in every buffer: what a frame does not cover stays the same whichever is shown;
		 * aligned 8-byte loads and stores alone, as the panel's memory under the hypervisor wants them) */
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			const volatile uint64_t * from = (const volatile uint64_t *) (fBase + (size_t) y * fRowBytes);
			volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[i] + (size_t) y * fRowBytes);

			for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
				to[x] = from[x];
			}
		}
	}
	fFlipBytes = frame;
	fFlipBit = board->display.scanout_flush_bit;
	fFlipCount = count;
	fFront = 0;
	fPending = FLIP_NONE;
	/* the pipe's registers scanout changes, as the firmware left them (the pipe's own, which answer while it fetches; of
	 * its scaler only the switch, the one register of it that answers while it is off) */
	{
		static const uint32_t at[13] = { SSPP_SRC_SIZE, SSPP_SRC_XY, SSPP_SRC_YSTRIDE0, 0x100, 0x104, 0x108, 0x110, 0x114, 0x118,
						 0x120, 0x124, 0x128, QSEED_OP_MODE };

		for (unsigned i = 0; i < 13; i++) {
			hakios_mmio_watch("the scanout pipe (saved)", fPipePhys + at[i]);
			fPipeSaved[i] = fPipeRegs[at[i] / 4];
			hakios_mmio_watch(NULL, 0);
		}
		IOLog("MiniIOMobileFramebuffer: flipping: the pipe as the firmware left it: size %#x xy %#x stride %u, pixel extension %#x %#x "
		    "%#x, scaler %#x\n", fPipeSaved[0], fPipeSaved[1], fPipeSaved[2], fPipeSaved[3], fPipeSaved[4], fPipeSaved[5], fPipeSaved[12]);
	}
	fScanoutOK = scanSlots != 0;
	IOLog("MiniIOMobileFramebuffer: flipping: %u frames of %zu KB at %#llx %#llx %#llx, shown through the pipe at %#x (its flush bit "
	    "%u in the control path at %#x)\n", count, frame >> 10, (unsigned long long) fFlipPhys[0], (unsigned long long) fFlipPhys[1],
	    (unsigned long long) (count > 2 ? fFlipPhys[2] : 0), board->display.scanout_pipe, fFlipBit, board->display.ctl0);
	if (fIntfRegs != NULL) {
		IOLog("MiniIOMobileFramebuffer: flipping: the interface's interrupt status %#x before the first flip\n", fIntfRegs[INTF_INTR_STATUS / 4]);
		fIntfRegs[INTF_INTR_CLEAR / 4] = 1;
	}
}

/* a register of the scanout pipe written, watched for a bus that does not answer (board/adreno.c) */
void
IOMobileFramebuffer::pipeWrite(uint32_t offset, uint32_t value, const char * name)
{
	hakios_mmio_watch(name, fPipePhys + offset);
	fPipeRegs[offset / 4] = value;
	hakios_mmio_watch(NULL, 0);
}

/*
 * The pipe set to fetch S, the window server's surface (its own size and stride), and to stretch it to the panel with its
 * scaler: what Linux's dpu_plane writes for an RGB plane scaled up (_dpu_plane_setup_scaler3, dpu_hw_setup_scaler3) --
 * bilinear, the phase steps the source's size over the panel's in 21 fractional bits, the default preload, the pixel
 * extension asking for the whole source -- the scaler's switch last, as there. The registers are double-buffered: they
 * take with the address at the flush's refresh.
 */
void
IOMobileFramebuffer::pipeScaled(MiniIOSurface * s)
{
	const uint32_t w = s->info.width, h = s->info.height, stride = s->info.bytesPerRow;
	const uint32_t stepX = (uint32_t) (((uint64_t) 1 << 21) * w / fPanelWidth), stepY = (uint32_t) (((uint64_t) 1 << 21) * h / fPanelHeight);
	/* enable, Y/RGB filter bilinear (3 << 16), blend (bit 31), not a DX format (bit 14), alpha on (bit 10) filtered bilinear (1 << 29) */
	const uint32_t op = 1u | 3u << 16 | 1u << 31 | 1u << 14 | 1u << 10 | 1u << 29;

	if (fPipeScaled && w == fScaledW && h == fScaledH && stride == fScaledStride) {
		return;
	}
	for (uint32_t i = 0; i < 4; i++) {
		pipeWrite(QSEED_PHASE_INIT_Y_H + 4 * i, 0, "qseed phase init");
	}
	pipeWrite(QSEED_PHASE_STEP_Y_H, stepX, "qseed phase step y h");
	pipeWrite(QSEED_PHASE_STEP_Y_V, stepY, "qseed phase step y v");
	pipeWrite(QSEED_PHASE_STEP_UV_H, stepX, "qseed phase step uv h");
	pipeWrite(QSEED_PHASE_STEP_UV_V, stepY, "qseed phase step uv v");
	pipeWrite(QSEED_PRELOAD, 4u | 3u << 8 | 4u << 16 | 3u << 24, "qseed preload");
	pipeWrite(QSEED_SRC_SIZE_Y_RGB_A, w | h << 16, "qseed source size");
	pipeWrite(QSEED_SRC_SIZE_UV, w | h << 16, "qseed source size uv");
	pipeWrite(QSEED_DST_SIZE, fPanelWidth | fPanelHeight << 16, "qseed destination size");
	for (uint32_t c = 0; c < 3; c++) {
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c, 0, "pixel extension lr");
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c + 4, 0, "pixel extension tb");
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c + 8, h << 16 | w, "pixel extension request");
	}
	pipeWrite(SSPP_SRC_SIZE, h << 16 | w, "source size");
	pipeWrite(SSPP_SRC_XY, 0, "source xy");
	pipeWrite(SSPP_SRC_YSTRIDE0, stride, "source stride");
	pipeWrite(QSEED_OP_MODE, op, "qseed op mode");
	fPipeScaled = true;
	fScaledW = w;
	fScaledH = h;
	fScaledStride = stride;
	if (fStatScanned == 0) {
		IOLog("MiniIOMobileFramebuffer: scanout: the window server's %ux%u surfaces (stride %u) stretched to the panel by the pipe's "
		    "scaler, phase steps %#x %#x\n", w, h, stride, stepX, stepY);
	}
}

/* ...and back as the firmware left it, for a frame of this driver's own buffers: the panel's size, unscaled */
void
IOMobileFramebuffer::pipeUnscaled(void)
{
	if (!fPipeScaled) {
		return;
	}
	pipeWrite(SSPP_SRC_SIZE, fPipeSaved[0], "source size");
	pipeWrite(SSPP_SRC_XY, fPipeSaved[1], "source xy");
	pipeWrite(SSPP_SRC_YSTRIDE0, fPipeSaved[2], "source stride");
	for (uint32_t i = 0; i < 9; i++) {
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * (i / 3) + 4 * (i % 3), fPipeSaved[3 + i], "pixel extension");
	}
	pipeWrite(QSEED_OP_MODE, fPipeSaved[12], "qseed op mode");
	fPipeScaled = false;
}

/*
 * The frame flushed last taken by the panel: waited for until the flush's bit clears (the hardware clears it as the new
 * address takes, at a refresh), then what was on the panel before it leaves it -- a surface of the window server's let
 * go (its shownReading down: the GPU may draw into it again). One flip is outstanding at most, so the next frame can go
 * into any buffer but the one on the panel. With the lock held.
 */
void
IOMobileFramebuffer::flipSettle(void)
{
	if (fPending != FLIP_NONE || fPendingSurface != NULL) {
		bool taken = false;

		for (uint32_t waited = 0; waited < 250 && !taken; waited++) {          /* (25 ms: three refreshes) */
			hakios_mmio_watch("ctl0 CTL_FLUSH (flipSettle)", fCtlPhys + CTL_FLUSH);
			taken = (fCtlRegs[CTL_FLUSH / 4] & (1u << fFlipBit)) == 0;
			hakios_mmio_watch(NULL, 0);
			if (!taken) {
				delay_for_interval(100, NSEC_PER_USEC);
			}
		}
		fStatFlushLate += !taken;
		if (fFrontSurface != NULL) {
			OSDecrementAtomic((volatile SInt32 *) &fFrontSurface->shownReading);
			MiniIOSurfaceDrop(fFrontSurface);
		}
		fFront = fPending;
		fFrontSurface = fPendingSurface;
		fPending = FLIP_NONE;
		fPendingSurface = NULL;
	}
	/* the interface starved since the last look (its underrun): counted, and in the first frames after the first flips the
	 * sign that the controller cannot fetch this kernel's memory -- flipping undone */
	hakios_mmio_watch("intf INTR_STATUS (flipSettle)", fIntfPhys + INTF_INTR_STATUS);
	const uint32_t intr = fIntfRegs != NULL ? fIntfRegs[INTF_INTR_STATUS / 4] : 0;
	hakios_mmio_watch(NULL, 0);
	if (fIntfRegs != NULL && (intr & 1) != 0) {
		fIntfRegs[INTF_INTR_CLEAR / 4] = 1;
		fStatUnderruns++;
		if (fFlipChecks < 30) {
			IOLog("MiniIOMobileFramebuffer: flipping: AN UNDERRUN after %u flips (%s on the panel): undone, the firmware's buffer shown "
			    "again\n", fFlipChecks, fFrontSurface != NULL ? "the window server's surface" : "a buffer of this driver's");
			pipeUnscaled();
			fPipeRegs[SSPP_SRC0_ADDR / 4] = (uint32_t) fFlipPhys[0];
			fCtlRegs[CTL_INTF_FLUSH / 4] = 1u << fIntfIndex;
			fCtlRegs[CTL_FLUSH / 4] = (1u << fFlipBit) | CTL_FLUSH_INTF;
			fBase = fFlipVirt[0];
			fFlipCount = 0;
			loader_screen_shown(0);
			return;
		}
	}
	fFlipChecks++;
}

/* The buffer the next frame is drawn into: not the one on the panel (flipSettle first). With the lock held. */
unsigned
IOMobileFramebuffer::flipBack(void)
{
	for (unsigned i = 1; i <= fFlipCount; i++) {
		const unsigned b = (fFront == FLIP_NONE ? 0 : fFront + i) % fFlipCount;

		if (b != fFront) {
			return b;
		}
	}
	return 0;
}

/* the new address into the pipe and its flush: the pipe's bit and the interface's (a video interface takes the flush at
 * its frame start: dpu_encoder_phys_vid flushes its interface with every frame, CTL_INTF_FLUSH first, then CTL_FLUSH) */
static inline void
flushAddress(volatile uint32_t * pipe, volatile uint32_t * ctl, uint32_t pipePhys, uint32_t ctlPhys, uint64_t address, uint32_t bit,
    uint32_t intf)
{
	__builtin_arm_dsb(0xf); /* (the frame in memory before the pipe is told to fetch it) */
	hakios_mmio_watch("the scanout pipe's SRC0_ADDR", pipePhys + SSPP_SRC0_ADDR);
	pipe[SSPP_SRC0_ADDR / 4] = (uint32_t) address;
	hakios_mmio_watch("ctl0 CTL_INTF_FLUSH", ctlPhys + CTL_INTF_FLUSH);
	ctl[CTL_INTF_FLUSH / 4] = 1u << intf;
	hakios_mmio_watch("ctl0 CTL_FLUSH", ctlPhys + CTL_FLUSH);
	ctl[CTL_FLUSH / 4] = (1u << bit) | CTL_FLUSH_INTF;
	__builtin_arm_dsb(0xf);
	hakios_mmio_watch(NULL, 0);
}

/* BUFFER, drawn, to the panel at the next refresh */
void
IOMobileFramebuffer::flipShow(unsigned buffer)
{
	pipeUnscaled();
	flushAddress(fPipeRegs, fCtlRegs, fPipePhys, fCtlPhys, fFlipPhys[buffer], fFlipBit, fIntfIndex);
	fPending = buffer;
	fPendingSurface = NULL;
	fStatFlips++;
	loader_screen_shown(fFlipPhys[buffer]);
}

/* the window server's surface S itself (at ADDRESS) to the panel at the next refresh, stretched by the pipe: held, and its
 * shownReading up, until another frame has taken its place on the panel (flipSettle) */
void
IOMobileFramebuffer::flipShowSurface(MiniIOSurface * s, uint64_t address)
{
	MiniIOSurface * held = MiniIOSurfaceCopy(s->sid);

	if (held == NULL) {
		return;
	}
	OSIncrementAtomic((volatile SInt32 *) &held->shownReading);
	pipeScaled(held);
	flushAddress(fPipeRegs, fCtlRegs, fPipePhys, fCtlPhys, address, fFlipBit, fIntfIndex);
	fPending = FLIP_NONE;
	fPendingSurface = held;
	fStatFlips++;
	fStatScanned++;
	/* (the loader's screenshot is of this surface then, at its own size: "oem screenshot") */
	loader_screen_shown_frame(address, s->info.width, s->info.height, s->info.bytesPerRow);
}

/*
 * Whether this swap's frame can be shown as it is: the one layer, at the bottom, a surface of the window server's made in
 * one piece for the controller (BGRA, its whole picture over the whole display), and nothing that reads the frame as
 * drawn here (a recording, fb_diff; a video's layer of two planes is one more layer). Its address, or NULL.
 */
MiniIOSurface *
IOMobileFramebuffer::scanoutOf(const uint8_t * swap, MiniIOSurface ** surfaces, uint64_t * address)
{
	MiniIOSurface * s = surfaces[0];
	int32_t src[4], dst[4];

	if (!fScanoutOK || fRecBase != NULL || fDiff || s == NULL || swapWord(swap, SWAP_SURFACE(0)) == 0) {
		return NULL;
	}
	for (unsigned layer = 1; layer < SWAP_LAYERS; layer++) {
		if (swapWord(swap, SWAP_SURFACE(layer)) != 0) {
			return NULL;
		}
	}
	if (s->info.bytesPerElement != 4 || s->info.planeCount != 0) {
		return NULL;
	}
	memcpy(src, swap + SWAP_SOURCE(0), sizeof(src));
	memcpy(dst, swap + SWAP_DEST(0), sizeof(dst));
	if (!((src[2] <= 0 || src[3] <= 0) || (src[0] == 0 && src[1] == 0 && src[2] == (int32_t) s->info.width && src[3] == (int32_t) s->info.height)) ||
	    !((dst[2] <= 0 || dst[3] <= 0) || (dst[0] == 0 && dst[1] == 0 && dst[2] == (int32_t) fWidth && dst[3] == (int32_t) fHeight))) {
		return NULL;
	}
	*address = MiniIOSurfaceScanoutAddress(s);
	return *address != 0 && (*address & 63) == 0 ? s : NULL;
}

/* Before the kernel gives the phone back to the loader: the frame on the panel put into the firmware's buffer, which is
 * shown again -- the loader and the UEFI draw into that one (loader_return.c) */
void
IOMobileFramebuffer::flipQuiesce(void)
{
	MiniIOSurface * surface;
	unsigned shown;

	if (dodge_scan.switched || dd_refresh.triggered) {
		const bool smmu_ok = dd_restore();
		const bool ref_ok = dodge_refresh_restore();

		IOLog("dodge: quiesce smmu_restore=%u refresh_restore=%u\n", (unsigned)smmu_ok, (unsigned)ref_ok);
	}
	if (fFlipCount == 0) {
		return;
	}
	surface = fPendingSurface != NULL ? fPendingSurface : fPending == FLIP_NONE ? fFrontSurface : NULL;
	shown = fPending != FLIP_NONE ? fPending : fFront;
	if (surface != NULL) {
		/* (the window server's surface on the panel: drawn into the firmware's buffer, scaled, as a frame was before) */
		int32_t whole[4] = { 0, 0, 0, 0 };

		fBase = fFlipVirt[0];
		/*
		 * by this thread alone: the other processors are stopped by now and nothing may wait here (preemption is off) --
		 * handed out to the helpers, the rows waited on a lock, and the end of every run that the clock ended
		 * (loader_return_after, two hours) was a panic, "Attempt to take mutex with preemption disabled", and a hung phone
		 */
		fThreads = 1;
		drawLayer(surface, whole, whole);
	} else if (shown != 0 && shown != FLIP_NONE) {
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			const volatile uint64_t * from = (const volatile uint64_t *) (fFlipVirt[shown] + (size_t) y * fRowBytes);
			volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[0] + (size_t) y * fRowBytes);

			for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
				to[x] = from[x];
			}
		}
	}
	flipShow(0);
	fBase = fFlipVirt[0];
	fFlipCount = 0;
	loader_screen_shown(0);
}

extern "C" void
hakios_display_quiesce(void)
{
	if (gFlipping != NULL) {
		gFlipping->flipQuiesce();
	}
}

