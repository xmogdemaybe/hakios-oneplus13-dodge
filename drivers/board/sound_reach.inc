/*
 * AudioReach playback path for SM8750 (included by drivers/board/sound.c).
 *
 * Uses in-band GPR over battery_adsp.c's adsp_apps GLINK channel (batt_dsp_gpr_send_wait),
 * two AudioReach subgraphs (speaker I2S sink 0x4005 and 6-module playback chain 0x4001),
 * PRM clock/core votes on secondary MI2S (3.072 MHz), and DSP VOL module 0x6004 for
 * hardware-safe attenuation while AW88230 stays at Android's playing register state.
 */

#define REACH_SRC_PORT                  0x2001u
#define REACH_APM_PORT                  1u
#define REACH_PRM_PORT                  2u

#define REACH_SG_SPEAKER                0x4005u
#define REACH_SG_PLAY                   0x4001u

#define REACH_IID_SPK_I2S               0x6051u
#define REACH_IID_PLAY_SHMEM            0x6001u
#define REACH_IID_PLAY_DEC              0x6002u
#define REACH_IID_PLAY_CNV              0x6003u
#define REACH_IID_PLAY_VOL              0x6004u
#define REACH_IID_PLAY_MFC              0x6005u
#define REACH_IID_PLAY_LOG              0x6006u

#define REACH_OP_GRAPH_OPEN             0x01001000u
#define REACH_OP_GRAPH_PREPARE          0x01001001u
#define REACH_OP_GRAPH_START            0x01001002u
#define REACH_OP_GRAPH_STOP             0x01001003u
#define REACH_OP_GRAPH_CLOSE            0x01001004u
#define REACH_OP_SET_CFG                0x01001006u
#define REACH_OP_MEM_MAP                0x0100100cu
#define REACH_OP_MEM_UNMAP              0x0100100du
#define REACH_OP_PRM_REQ                0x0100100fu

#define REACH_RSP_MEM_MAP               0x02001001u
#define REACH_RSP_PRM_REQ               0x02001002u
#define REACH_RSP_BASIC                 0x02001005u

#define REACH_DATA_WRITE_V2             0x0400100au
#define REACH_DATA_WRITE_DONE_V2        0x05001004u

#define REACH_WAIT_MS                   8000u
#define REACH_PRM_WAIT_MS               1500u

static uint32_t reach_map_handle;
static bool reach_spk_open, reach_play_open;
static bool reach_spk_started, reach_play_started;
static uint8_t reach_buf[1024];
static uint32_t reach_at;

struct reach_mod {
	uint32_t module, iid, inputs, outputs;
};

struct reach_link {
	uint32_t from, to;
};

static bool
is_reach_board(void)
{
	return hakios_board_has(HAKIOS_HAS_SPEAKER_AW88230) && hakios_board_has(HAKIOS_HAS_BATTERY_ADSP);
}

static void
rb_reset(void)
{
	reach_at = 16;          /* 16-byte in-band apm_cmd_header (mem_map_handle = 0) */
	bzero(reach_buf, 16);
}

static void
rb_put32(uint32_t v)
{
	if (reach_at + 4 <= sizeof(reach_buf)) {
		memcpy(reach_buf + reach_at, &v, 4);
		reach_at += 4;
	}
}

static void
rb_put16(uint16_t v)
{
	if (reach_at + 2 <= sizeof(reach_buf)) {
		memcpy(reach_buf + reach_at, &v, 2);
		reach_at += 2;
	}
}

static void
rb_put8(uint8_t v)
{
	if (reach_at < sizeof(reach_buf)) {
		reach_buf[reach_at++] = v;
	}
}

static uint32_t
rb_param_begin(uint32_t iid, uint32_t param_id)
{
	uint32_t at = reach_at;

	rb_put32(iid);
	rb_put32(param_id);
	rb_put32(0);
	rb_put32(0);
	return at;
}

static void
rb_param_end(uint32_t at)
{
	uint32_t pad = (reach_at + 7u) & ~7u;

	while (reach_at < pad && reach_at < sizeof(reach_buf)) {
		reach_buf[reach_at++] = 0;
	}
	uint32_t size = reach_at - at - 16u;
	memcpy(reach_buf + at + 8, &size, 4);
}

static void
rb_cmd_end(void)
{
	uint32_t size = reach_at - 16u;
	memcpy(reach_buf + 12, &size, 4);
}

static bool
reach_send_raw(const char *what, uint32_t dst_port, uint32_t opcode, const void *payload, uint32_t length,
    uint32_t wait_ms, uint32_t wanted_rsp, struct hakios_apr_answer *out)
{
	struct hakios_apr_answer local;
	struct hakios_apr_answer *ans = out != NULL ? out : &local;

	snprintf(last_write, sizeof(last_write), "reach %s (opcode %#x port %#x)", what, opcode, dst_port);
	if (!batt_dsp_gpr_send_wait(REACH_SRC_PORT, dst_port, 0, opcode, payload, length, wait_ms, ans)) {
		say("sound: reach: %s (opcode %#x port %#x): NO ANSWER\n", what, opcode, dst_port);
		return false;
	}
	if (ans->opcode == REACH_RSP_BASIC && ans->words[0] == opcode) {
		say("sound: reach: %s: %s%s\n", what, ans->words[1] == 0 ? "done" : "REFUSED: ",
		    ans->words[1] == 0 ? "" : hakios_apr_status_name(ans->words[1]));
		return ans->words[1] == 0 && wanted_rsp == 0;
	}
	if (wanted_rsp != 0 && ans->opcode == wanted_rsp) {
		return true;
	}
	say("sound: reach: %s: unexpected reply opcode %#x (%u bytes, words %#x %#x)\n",
	    what, ans->opcode, ans->length, ans->words[0], ans->words[1]);
	return false;
}

static bool
reach_send_cmd(const char *what, uint32_t dst_port, uint32_t opcode, uint32_t wait_ms, uint32_t wanted_rsp)
{
	rb_cmd_end();
	return reach_send_raw(what, dst_port, opcode, reach_buf, reach_at, wait_ms, wanted_rsp, NULL);
}

static bool
reach_graph_open(const char *what, uint32_t sg, uint32_t dir, const struct reach_mod *mods, unsigned n_mods,
    const struct reach_link *links, unsigned n_links, uint32_t dst_link_port)
{
	uint32_t at;

	rb_reset();
	at = rb_param_begin(1, 0x08001001u);    /* APM_PARAM_ID_SUB_GRAPH_CONFIG */
	rb_put32(1); rb_put32(sg);
	rb_put32(3);
	rb_put32(0x0800100eu); rb_put32(4); rb_put32(2);
	rb_put32(0x0800100fu); rb_put32(4); rb_put32(dir);
	rb_put32(0x08001010u); rb_put32(4); rb_put32(1);
	rb_param_end(at);

	at = rb_param_begin(1, 0x08001000u);    /* APM_PARAM_ID_CONTAINER_CONFIG */
	rb_put32(1); rb_put32(sg);
	rb_put32(4);
	rb_put32(0x08001011u); rb_put32(8); rb_put32(1); rb_put32(0x0b001001u);
	rb_put32(0x08001012u); rb_put32(4); rb_put32(1);
	rb_put32(0x08001013u); rb_put32(4); rb_put32(8192);
	rb_put32(0x08001014u); rb_put32(4); rb_put32(2);
	rb_param_end(at);

	at = rb_param_begin(1, 0x08001002u);    /* APM_PARAM_ID_MODULES_LIST */
	rb_put32(1); rb_put32(sg); rb_put32(sg); rb_put32(n_mods);
	for (unsigned i = 0; i < n_mods; i++) {
		rb_put32(mods[i].module);
		rb_put32(mods[i].iid);
	}
	rb_param_end(at);

	at = rb_param_begin(1, 0x08001003u);    /* APM_PARAM_ID_MODULE_PROP */
	rb_put32(n_mods);
	for (unsigned i = 0; i < n_mods; i++) {
		rb_put32(mods[i].iid);
		rb_put32(1);
		rb_put32(0x08001015u);
		rb_put32(8);
		rb_put32(mods[i].inputs);
		rb_put32(mods[i].outputs);
	}
	rb_param_end(at);

	at = rb_param_begin(1, 0x08001004u);    /* APM_PARAM_ID_MODULE_CONN */
	rb_put32(n_links);
	for (unsigned i = 0; i < n_links; i++) {
		rb_put32(links[i].from);
		rb_put32(1);
		rb_put32(links[i].to);
		rb_put32(dst_link_port);
	}
	rb_param_end(at);

	return reach_send_cmd(what, REACH_APM_PORT, REACH_OP_GRAPH_OPEN, REACH_WAIT_MS, 0);
}

static bool
reach_graph_cmd(const char *what, uint32_t opcode, uint32_t sg)
{
	uint32_t at;

	rb_reset();
	at = rb_param_begin(1, 0x08001005u);    /* APM_PARAM_ID_SUB_GRAPH_LIST */
	rb_put32(1);
	rb_put32(sg);
	rb_param_end(at);
	return reach_send_cmd(what, REACH_APM_PORT, opcode, REACH_WAIT_MS, 0);
}

/* MODULE_ID_GAIN (0x07001002): PARAM_ID_GAIN (0x08001006), Q13 linear gain (8192 = 0 dB, 0 = mute). */
static bool
reach_set_volume(uint32_t level_below, bool muted)
{
	uint32_t vol_gain = muted ? 0u : 8192u;
	uint32_t at;

	if (!muted) {
		if (level_below > HAKIOS_AUDIO_BELOW_MOST) {
			level_below = HAKIOS_AUDIO_BELOW_MOST;
		}
		/* 10^(-1/160) in Q16 (64586/65536): one eighth of a dB per step. */
		for (uint32_t i = 0; i < level_below; i++) {
			vol_gain = (uint32_t)(((uint64_t)vol_gain * 64586ULL) >> 16);
		}
	}
	rb_reset();
	at = rb_param_begin(REACH_IID_PLAY_VOL, 0x08001006u);   /* PARAM_ID_GAIN */
	rb_put16((uint16_t)vol_gain);
	rb_put16(0);
	rb_param_end(at);
	return reach_send_cmd(muted ? "DSP GAIN muted" : "DSP GAIN set", REACH_APM_PORT, REACH_OP_SET_CFG, REACH_PRM_WAIT_MS, 0);
}

static bool
reach_period_write(unsigned period)
{
	uint32_t w[11] = { 0 };
	uint64_t addr = buffer_address + 4096ull * period;

	w[0] = (uint32_t)addr;
	w[1] = (uint32_t)(addr >> 32);
	w[2] = reach_map_handle;
	w[3] = PERIOD_BYTES;
	return batt_dsp_gpr_send_wait(REACH_SRC_PORT, REACH_IID_PLAY_SHMEM, WRITE_TOKEN | period,
	    REACH_DATA_WRITE_V2, w, sizeof(w), 0, NULL);
}

static bool
reach_on(void)
{
	static const struct reach_mod speaker_mods[] = {
		{ 0x0700100au, REACH_IID_SPK_I2S, 1, 0 },       /* MODULE_ID_I2S_SINK (MI2S-LPAIF-RX-SECONDARY) */
	};
	static const struct reach_mod play_mods[] = {
		{ 0x07001000u, REACH_IID_PLAY_SHMEM, 1, 1 },    /* MODULE_ID_WR_SHARED_MEM_EP */
		{ 0x07001005u, REACH_IID_PLAY_DEC, 1, 1 },      /* MODULE_ID_PCM_DECODER */
		{ 0x07001003u, REACH_IID_PLAY_CNV, 1, 1 },      /* MODULE_ID_PCM_CONVERTER */
		{ 0x07001002u, REACH_IID_PLAY_VOL, 1, 1 },      /* MODULE_ID_VOL_CTRL */
		{ 0x07001015u, REACH_IID_PLAY_MFC, 1, 1 },      /* MODULE_ID_MFC */
		{ 0x0700101au, REACH_IID_PLAY_LOG, 1, 1 },      /* MODULE_ID_DATA_LOGGING */
	};
	static const struct reach_link play_links[] = {
		{ REACH_IID_PLAY_SHMEM, REACH_IID_PLAY_DEC },
		{ REACH_IID_PLAY_DEC, REACH_IID_PLAY_CNV },
		{ REACH_IID_PLAY_CNV, REACH_IID_PLAY_VOL },
		{ REACH_IID_PLAY_VOL, REACH_IID_PLAY_MFC },
		{ REACH_IID_PLAY_MFC, REACH_IID_PLAY_LOG },
		{ REACH_IID_PLAY_LOG, REACH_IID_SPK_I2S },
	};
	struct hakios_apr_answer answer;
	uint32_t at;

	/* 1. Map periods buffer in APM shared memory (bare payload, no apm_cmd_header). */
	reach_at = 0;
	bzero(reach_buf, 20);
	rb_put16(3); rb_put16(1); rb_put32(0);
	rb_put32((uint32_t)buffer_address);
	rb_put32((uint32_t)(buffer_address >> 32));
	rb_put32(BUFFER_BYTES);
	if (!reach_send_raw("periods mapped (APM)", REACH_APM_PORT, REACH_OP_MEM_MAP, reach_buf, reach_at,
	    REACH_WAIT_MS, REACH_RSP_MEM_MAP, &answer)) {
		return false;
	}
	reach_map_handle = answer.words[0];
	say("sound: reach: periods mapped as handle %#x (dsp_addr=%#llx, %u KB)\n",
	    reach_map_handle, buffer_address, BUFFER_BYTES / 1024);

	/* 2. Open speaker sink subgraph and configure secondary MI2S (48 kHz, 32-bit, stereo). */
	if (!reach_graph_open("speaker subgraph open", REACH_SG_SPEAKER, 1, speaker_mods, 1, NULL, 0, 1)) {
		return false;
	}
	reach_spk_open = true;

	rb_reset();
	at = rb_param_begin(REACH_IID_SPK_I2S, 0x08001019u);    /* PARAM_ID_I2S_INTF_CFG */
	rb_put32(0); rb_put32(1); rb_put16(2); rb_put16(1);
	rb_param_end(at);
	at = rb_param_begin(REACH_IID_SPK_I2S, 0x08001018u);    /* PARAM_ID_HW_EP_DMA_DATA_ALIGN */
	rb_put32(1);
	rb_param_end(at);
	at = rb_param_begin(REACH_IID_SPK_I2S, 0x08001017u);    /* PARAM_ID_HW_EP_MF_CFG */
	rb_put32(RATE); rb_put16(32); rb_put16(2); rb_put32(1);
	rb_param_end(at);
	if (!reach_send_cmd("speaker I2S sink config", REACH_APM_PORT, REACH_OP_SET_CFG, REACH_WAIT_MS, 0)) {
		return false;
	}

	/* 3. Open playback subgraph (cross-subgraph link terminates at port 2). */
	if (!reach_graph_open("play subgraph open", REACH_SG_PLAY, 2, play_mods, 6, play_links, 6, 2)) {
		return false;
	}
	reach_play_open = true;

	/* 4. Configure WR_SHARED_MEM_EP input format directly on its module port. */
	rb_reset();
	at = rb_param_begin(REACH_IID_PLAY_SHMEM, 0x0800100cu); /* PARAM_ID_MEDIA_FORMAT */
	rb_put32(1); rb_put32(0x09001000u); rb_put32(18);
	rb_put32(RATE);
	rb_put16(16); rb_put16(1); rb_put16(16); rb_put16(15);
	rb_put16(1); rb_put16(2);
	rb_put8(1); rb_put8(2);
	rb_param_end(at);
	if (!reach_send_cmd("WRSH PCM input format", REACH_IID_PLAY_SHMEM, REACH_OP_SET_CFG, REACH_WAIT_MS, 0)) {
		return false;
	}

	/* 5. Configure PCM decoder (16-bit) and converter (32-bit deinterleaved) formats. */
	rb_reset();
	{
		static const uint32_t iids[2] = { REACH_IID_PLAY_DEC, REACH_IID_PLAY_CNV };

		for (unsigned i = 0; i < 2; i++) {
			uint16_t width = iids[i] == REACH_IID_PLAY_CNV ? 32u : 16u;
			uint16_t interleaved = iids[i] == REACH_IID_PLAY_CNV ? 3u : 1u;

			at = rb_param_begin(iids[i], 0x08001008u);      /* PARAM_ID_PCM_OUTPUT_FORMAT_CFG */
			rb_put32(1); rb_put32(0x09001000u); rb_put32(18);
			rb_put16(width); rb_put16(1); rb_put16(width); rb_put16(width - 1u);
			rb_put16(1); rb_put16(interleaved); rb_put16(0); rb_put16(2);
			rb_put8(1); rb_put8(2);
			rb_param_end(at);
		}
	}
	if (!reach_send_cmd("DEC/CNV PCM output formats", REACH_APM_PORT, REACH_OP_SET_CFG, REACH_WAIT_MS, 0)) {
		return false;
	}

	/* 6. Apply safe initial DSP GAIN before START (level=4 starts muted until userland confirms 0%). */
	if (!reach_set_volume(below, level == 4)) {
		return false;
	}

	/* 7. Prepare both subgraphs (speaker first, then play). */
	if (!reach_graph_cmd("speaker subgraph prepare", REACH_OP_GRAPH_PREPARE, REACH_SG_SPEAKER) ||
	    !reach_graph_cmd("play subgraph prepare", REACH_OP_GRAPH_PREPARE, REACH_SG_PLAY)) {
		return false;
	}

	/* 8. Mux I2S1 + SD_n pins and vote PRM clocks (SEC_MI2S_IBIT 3.072 MHz + LPASS/DCODEC cores). */
	pins_on();

	rb_reset();
	at = rb_param_begin(REACH_PRM_PORT, 0x0800102cu);       /* PARAM_ID_RSC_AUDIO_HW_CLK */
	rb_put32(1);
	rb_put32(3);                                            /* LPASS_CLK_ID_SEC_MI2S_IBIT */
	rb_put32(RATE * 64);                                    /* 3.072 MHz */
	rb_put32(1);                                            /* COUPLE_NO */
	rb_put32(0);                                            /* default root */
	rb_param_end(at);
	(void)reach_send_cmd("PRM SEC_MI2S_IBIT vote", REACH_PRM_PORT, REACH_OP_PRM_REQ, REACH_PRM_WAIT_MS, REACH_RSP_PRM_REQ);

	{
		static const uint32_t cores[2] = { 1u, 2u };    /* HW_CORE_ID_LPASS, HW_CORE_ID_DCODEC */

		for (unsigned i = 0; i < 2; i++) {
			rb_reset();
			at = rb_param_begin(REACH_PRM_PORT, 0x08001032u);   /* PARAM_ID_RSC_HW_CORE */
			rb_put32(cores[i]);
			rb_param_end(at);
			(void)reach_send_cmd(i == 0 ? "PRM LPASS core vote" : "PRM DCODEC core vote",
			    REACH_PRM_PORT, REACH_OP_PRM_REQ, REACH_PRM_WAIT_MS, REACH_RSP_PRM_REQ);
		}
	}

	/* 9. Start both subgraphs (speaker first, then play). */
	if (!reach_graph_cmd("speaker subgraph start", REACH_OP_GRAPH_START, REACH_SG_SPEAKER)) {
		return false;
	}
	reach_spk_started = true;
	if (!reach_graph_cmd("play subgraph start", REACH_OP_GRAPH_START, REACH_SG_PLAY)) {
		return false;
	}
	reach_play_started = true;
	say("sound: reach: playback subgraphs started and ready\n");
	return true;
}

static void
reach_off(void)
{
	if (!batt_dsp_alive()) {
		reach_spk_started = reach_play_started = false;
		reach_spk_open = reach_play_open = false;
		reach_map_handle = 0;
		return;
	}
	if (reach_play_started) {
		(void)reach_graph_cmd("play subgraph stop", REACH_OP_GRAPH_STOP, REACH_SG_PLAY);
		reach_play_started = false;
	}
	if (reach_spk_started) {
		(void)reach_graph_cmd("speaker subgraph stop", REACH_OP_GRAPH_STOP, REACH_SG_SPEAKER);
		reach_spk_started = false;
	}
	if (reach_play_open) {
		(void)reach_graph_cmd("play subgraph close", REACH_OP_GRAPH_CLOSE, REACH_SG_PLAY);
		reach_play_open = false;
	}
	if (reach_spk_open) {
		(void)reach_graph_cmd("speaker subgraph close", REACH_OP_GRAPH_CLOSE, REACH_SG_SPEAKER);
		reach_spk_open = false;
	}
	if (reach_map_handle != 0) {
		uint32_t handle = reach_map_handle;

		(void)reach_send_raw("periods unmapped (APM)", REACH_APM_PORT, REACH_OP_MEM_UNMAP,
		    &handle, sizeof(handle), REACH_PRM_WAIT_MS, 0, NULL);
		reach_map_handle = 0;
	}
}
