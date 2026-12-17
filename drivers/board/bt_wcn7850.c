/*
 * WCN7850 Bluetooth on SM8750 QUPv3 wrapper 2 serial engine 6 (SE14, 0x898000, GPIO24-27)
 * for OnePlus 13 (dodge, board feature "bluetooth-wcn7850").
 *
 * Boot arguments:
 *   bt=-1              read-only check of GCC clocks, SE14 protocol/FIFO, GPIO24-27, SPMI 0x58a
 *   bt=1               drive BT_EN high, open SE14, read EDL_VERSION + EDL_BOARD_ID (bt_state=3)
 *   bt=2               download hmtbtfw<rom>.tlv + hmtnv<rom>.* from fw/, HCI_Reset, hand to bluetoothd (bt_state=2)
 *   bt_fw=0            with bt=2: skip firmware download, run ROM directly
 *   bt_nvm=0           with bt=2: skip NVM download
 *   bt_baud=3000000    switch UART to 3 Mbaud after EDL_VERSION (default 115200)
 *   bt_nvm_max=N       optional cap on NVM bytes sent (for bisecting)
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <machine/machine_routines.h>
#include <mach/thread_policy.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <sys/board/bt.h>
#include <sys/errno.h>

#include "kernel.h"
#include "board.h"
#include "bt_wcn7850_qca.h"
#include "log.h"
#include "mmio.h"
#include "spmi.h"

extern void hakios_spmi_lock(void);
extern void hakios_spmi_unlock(void);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern kern_return_t thread_terminate(thread_t thread);
extern kern_return_t thread_policy_set(thread_t thread, thread_policy_flavor_t flavor,
    thread_policy_t policy_info, mach_msg_type_number_t policy_count);
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge,
    void (*handler)(void *context, uint32_t intid), void *context);
extern void gic_v3_spi_detach(uint32_t intid);
extern void gic_v3_spi_mask(uint32_t intid);
extern void gic_v3_spi_unmask(uint32_t intid);

#define say(...) hakios_say(__VA_ARGS__)

/* ---- SM8750 SE14 hardware constants ------------------------------------------------------------------ */

#define GCC_PHYS                0x00100000UL
#define GCC_SIZE                0x53000UL
#define GCC_QUP_VOTE            0x52010u        /* wrapper 2: core 0, s_ahb 1, m_ahb 2, core_2x 3, s6 10 */
#define GCC_QUP_VOTE_BITS       ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 10))
#define GCC_QUP2_M_AHB_CBCR     0x23298u
#define GCC_QUP2_S_AHB_CBCR     0x2329cu
#define GCC_QUP2_CORE_CBCR      0x232a0u
#define GCC_QUP2_S6_CBCR        0x1e76cu
#define GCC_QUP2_S6_RCG         0x1e77cu
#define RCG_DFSR                0x14u
#define RCG_PERF_CFG(l)         (0x1cu + 4u * (l))
#define RCG_PERF_M(l)           (0x5cu + 4u * (l))
#define RCG_PERF_N(l)           (0x9cu + 4u * (l))
#define CBCR_OFF                (1u << 31)

#define TLMM_PHYS               0x0f100000UL
#define PIN_FIRST               24u
#define PIN_COUNT               4u
#define PIN_FUNC1               (1u << 2)
#define PIN_PULL_UP             3u
#define PIN_EGPIO               (1u << 11)
#define PIN_EGPIO_OURS          (1u << 12)

#define SE14_PHYS               0x00898000UL
#define SE14_SIZE               0x4000UL
#define SE14_GIC_INTID          (32u + 0x1cdu)

#define SE_GENI_FORCE_DEFAULT   0x020u
#define SE_GENI_OUTPUT_CTRL     0x024u
#define SE_GENI_CGC_CTRL        0x028u
#define SE_GENI_STATUS          0x040u
#define SE_GENI_M_CLK_CFG       0x048u
#define SE_GENI_S_CLK_CFG       0x04cu
#define SE_GENI_IF_DISABLE_RO   0x064u
#define SE_GENI_FW_REVISION_RO  0x068u
#define SE_GENI_CLK_SEL         0x07cu
#define SE_UART_LOOPBACK        0x22cu
#define SE_GENI_BYTE_GRAN       0x254u
#define SE_GENI_DMA_MODE        0x258u
#define SE_UART_TX_TRANS_CFG    0x25cu
#define SE_GENI_TX_PACK0        0x260u
#define SE_GENI_TX_PACK1        0x264u
#define SE_UART_TX_WORD_LEN     0x268u
#define SE_UART_TX_STOP_BITS    0x26cu
#define SE_UART_TX_TRANS_LEN    0x270u
#define SE_UART_RX_TRANS_CFG    0x280u
#define SE_GENI_RX_PACK0        0x284u
#define SE_GENI_RX_PACK1        0x288u
#define SE_UART_RX_WORD_LEN     0x28cu
#define SE_UART_RX_STALE        0x294u
#define SE_UART_TX_PARITY       0x2a4u
#define SE_UART_RX_PARITY       0x2a8u
#define SE_UART_MANUAL_RFR      0x2acu
#define SE_GENI_M_CMD0          0x600u
#define SE_GENI_M_CMD_CTRL      0x604u
#define SE_GENI_M_IRQ_STATUS    0x610u
#define SE_GENI_M_IRQ_EN        0x614u
#define SE_GENI_M_IRQ_CLEAR     0x618u
#define SE_GENI_S_CMD0          0x630u
#define SE_GENI_S_CMD_CTRL      0x634u
#define SE_GENI_S_IRQ_STATUS    0x640u
#define SE_GENI_S_IRQ_EN        0x644u
#define SE_GENI_S_IRQ_CLEAR     0x648u
#define SE_GENI_TX_FIFO         0x700u
#define SE_GENI_RX_FIFO         0x780u
#define SE_GENI_TX_FIFO_STATUS  0x800u
#define SE_GENI_RX_FIFO_STATUS  0x804u
#define SE_GENI_RX_WATERMARK    0x810u
#define SE_GENI_RX_RFR_WM       0x814u
#define SE_GSI_EVENT_EN         0xe18u
#define SE_IRQ_EN               0xe1cu
#define SE_HW_PARAM_0           0xe24u
#define SE_HW_PARAM_1           0xe28u
#define SE_DMA_GENERAL_CFG      0xe30u

#define GENI_M_ACTIVE           (1u << 0)
#define GENI_S_ACTIVE           (1u << 12)
#define CMD_CANCEL              (1u << 2)
#define CMD_ABORT               (1u << 1)
#define CMD_DONE                (1u << 0)
#define OPCODE_SHIFT            27u
#define UART_START_TX           1u
#define UART_START_READ         1u
#define PROTOCOL_UART           2u

/* BT_EN: PM8550VE GPIO3 (SPMI slave 5, PPID 0x58a) */
#define BT_EN_PPID              0x58au

static const uint32_t s6_parent_hz[8] = { 19200000, 600000000, 0, 0, 0, 0, 300000000, 0 };

/* ---- driver state ------------------------------------------------------------------------------------ */

static int32_t bt_level;
static vm_offset_t gcc, tlmm, se, bt_en_ch;
static uint32_t se_hz, se_clock_select, current_baud = 115200u;
static bool en_changed, uart_changed, irq_attached;
static volatile bool leaving;
static int kicked;
static int rx_event;

static uint8_t rx_buf[16392];
static uint32_t rx_len;
static bool discard_rx;
static uint8_t nvm_buf[16384];

static inline uint32_t
mmio_rd(vm_offset_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void
mmio_wr(vm_offset_t addr, uint32_t val)
{
	*(volatile uint32_t *)addr = val;
}

static uint64_t
now_us(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000u;
}

static void
sleep_us(uint32_t us)
{
	if (leaving) {
		for (volatile uint32_t k = 0; k < us * 40u; k++) {
			__builtin_arm_yield();
		}
		return;
	}
	delay_for_interval(us, NSEC_PER_USEC);
}

static void
sleep_ms(uint32_t ms)
{
	if (leaving) {
		return;
	}
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static void
bt_hex(const char *what, const uint8_t *data, uint32_t len)
{
	char line[3 * 32 + 1];
	uint32_t shown = len < 32u ? len : 32u;

	line[0] = 0;
	for (uint32_t i = 0; i < shown; i++) {
		snprintf(line + 3u * i, sizeof(line) - 3u * i, " %02x", data[i]);
	}
	say("bt: %s: %u bytes:%s%s\n", what, len, line, shown < len ? " ..." : "");
}

/* ---- SPMI BT_EN (via spmi.h) ------------------------------------------------------------------------- */

static bool
bt_en_find(bool probe_only)
{
	struct hakios_spmi arb;
	uint32_t ch, found = UINT32_MAX, found_owner = UINT32_MAX;

	if (bt_en_ch != 0) {
		return true;
	}
	if (!hakios_spmi_map(&arb)) {
		say("bt: bt_en: SPMI arbiter map failed\n");
		return false;
	}
	for (ch = 0; ch < arb.channels; ch++) {
		if (((hakios_spmi_channel_map(&arb, ch) >> 8) & 0xfffu) == BT_EN_PPID) {
			uint32_t owner = hakios_spmi_channel_owner(&arb, ch);

			if (found == UINT32_MAX || owner == arb.system) {
				found = ch;
				found_owner = owner;
				if (owner == arb.system) {
					break;
				}
			}
		}
	}
	if (found == UINT32_MAX) {
		say("bt: bt_en: no SPMI channel for ppid %#x (searched %u channels)\n", BT_EN_PPID, arb.channels);
		return false;
	}
	if (probe_only) {
		say("bt: bt_en: ppid %#x at SPMI channel %u (owner %u, apps=%u)\n", BT_EN_PPID, found, found_owner,
		    arb.system);
		return found_owner == arb.system;
	}
	if (found_owner != arb.system) {
		say("bt: bt_en: SPMI channel %u owned by EE %u, not APPS (%u)\n", found, found_owner, arb.system);
		return false;
	}
	bt_en_ch = hakios_spmi_map_write(&arb, found);
	if (bt_en_ch == 0) {
		say("bt: bt_en: failed to map SPMI write channel %u\n", found);
		return false;
	}
	say("bt: bt_en: mapped ppid %#x at SPMI channel %u\n", BT_EN_PPID, found);
	return true;
}

static bool
bt_en_set(bool high)
{
	static const uint8_t up[6][2] = {
		{ 0x41, 0x01 }, { 0x42, 0x05 }, { 0x45, 0x01 },
		{ 0x40, 0x01 }, { 0x44, 0x80 }, { 0x46, 0x80 },
	};
	static const uint8_t down[2][2] = {
		{ 0x44, 0x00 }, { 0x46, 0x00 },
	};
	const uint8_t (*seq)[2] = high ? up : down;
	unsigned count = high ? 6u : 2u;

	if (!bt_en_find(false)) {
		return false;
	}
	if (high) {
		en_changed = true;
	}
	for (unsigned i = 0; i < count; i++) {
		const char *err = NULL;

		for (unsigned tries = 0; tries < (high ? 1u : 3u); tries++) {
			if (!leaving) {
				hakios_spmi_lock();
			}
			err = hakios_spmi_write(bt_en_ch, seq[i][0], seq[i][1]);
			if (!leaving) {
				hakios_spmi_unlock();
			}
			if (err == NULL) {
				break;
			}
			sleep_us(50);
		}
		if (err != NULL) {
			say("bt: bt_en: reg %#x write failed (%s)\n", seq[i][0], err);
			return false;
		}
	}
	if (!high) {
		en_changed = false;
	}
	say("bt: bt_en: %s\n", high ? "high" : "low");
	return true;
}

/* ---- SE14 UART --------------------------------------------------------------------------------------- */

static uint32_t
rcg_hz(uint32_t cfg, uint32_t m, uint32_t not_n_minus_m)
{
	uint64_t hz = s6_parent_hz[(cfg >> 8) & 7u];
	uint32_t divider = cfg & 0x1fu, mode = (cfg >> 12) & 3u;

	if (divider != 0) {
		hz = hz * 2u / (divider + 1u);
	}
	if (mode != 0) {
		uint32_t n = (~not_n_minus_m & 0xffffu) + (m & 0xffffu);

		hz = n != 0 ? hz * (m & 0xffffu) / n : 0;
	}
	return (uint32_t)hz;
}

static bool
se14_set_clock(uint32_t baud)
{
	vm_offset_t r = gcc + GCC_QUP2_S6_RCG;

	if (mmio_rd(r + RCG_DFSR) & 1u) {
		se_hz = 0;
		for (uint32_t lvl = 0; lvl < 8u; lvl++) {
			uint32_t hz = rcg_hz(mmio_rd(r + RCG_PERF_CFG(lvl)),
			    mmio_rd(r + RCG_PERF_M(lvl)), mmio_rd(r + RCG_PERF_N(lvl)));

			if (hz != 0 && hz % (baud * 16u) == 0 && (se_hz == 0 || hz < se_hz)) {
				se_hz = hz;
				se_clock_select = lvl;
			}
		}
		if (se_hz == 0) {
			say("bt: clock: no DFS preset divides %u x 16\n", baud);
			return false;
		}
		say("bt: clock: s6 DFS preset %u (%u Hz for %u baud)\n", se_clock_select, se_hz, baud);
		return true;
	}
	{
		uint32_t m = baud == 3000000u ? 4u : 384u;
		uint32_t n = baud == 3000000u ? 25u : 15625u;
		uint32_t d = baud == 3000000u ? 2u * (n - m) : n;

		if (d < m) {
			d = m;
		} else if (d > 2u * (n - m)) {
			d = 2u * (n - m);
		}
		mmio_wr(r + 8u, m & 0xffffu);
		mmio_wr(r + 0xcu, ~(n - m) & 0xffffu);
		mmio_wr(r + 0x10u, ~d & 0xffffu);
		mmio_wr(r + 4u, (mmio_rd(r + 4u) & (1u << 20)) | 1u | (6u << 8) | (2u << 12));
		mmio_wr(r, mmio_rd(r) | 1u);
		for (int i = 0; i < 1000 && (mmio_rd(r) & 1u); i++) {
			sleep_us(1);
		}
	}
	se_hz = rcg_hz(mmio_rd(r + 4u), mmio_rd(r + 8u), mmio_rd(r + 0xcu));
	se_clock_select = 0;
	if ((mmio_rd(r) & 1u) || se_hz == 0 || se_hz % (baud * 16u) != 0) {
		say("bt: clock: s6 failed for %u baud (%u Hz)\n", baud, se_hz);
		return false;
	}
	say("bt: clock: s6 RCG %u Hz for %u baud\n", se_hz, baud);
	return true;
}

static void
se14_stop_cmd(uint32_t ctrl, uint32_t active)
{
	for (uint32_t how = CMD_CANCEL; how != 0 && (mmio_rd(se + SE_GENI_STATUS) & active);
	    how = how == CMD_CANCEL ? CMD_ABORT : 0) {
		mmio_wr(se + ctrl, how);
		for (int i = 0; i < 1000 && (mmio_rd(se + SE_GENI_STATUS) & active); i++) {
			sleep_us(1);
		}
	}
	mmio_wr(se + SE_GENI_M_IRQ_CLEAR, 0xffffffffu);
	mmio_wr(se + SE_GENI_S_IRQ_CLEAR, 0xffffffffu);
}

static void
se14_pins(bool probe_only)
{
	static const uint32_t cfg[PIN_COUNT] = {
		PIN_FUNC1, PIN_FUNC1, PIN_FUNC1 | PIN_PULL_UP, PIN_FUNC1 | PIN_PULL_UP,
	};
	uint32_t before[PIN_COUNT];

	for (unsigned i = 0; i < PIN_COUNT; i++) {
		vm_offset_t ctl = tlmm + 0x1000UL * i;

		before[i] = mmio_rd(ctl);
		if (!probe_only) {
			mmio_wr(ctl, cfg[i] | ((before[i] & PIN_EGPIO) ? PIN_EGPIO_OURS : 0));
		}
	}
	say("bt: pins: GPIO24-27 %#x %#x %#x %#x%s\n", before[0], before[1], before[2], before[3],
	    probe_only ? " (read-only)" : " -> func1");
}

static bool
se14_map(void)
{
	if (gcc == 0) {
		gcc = ml_io_map_unmappable(GCC_PHYS, GCC_SIZE, 0x0007);
	}
	if (tlmm == 0) {
		tlmm = ml_io_map_unmappable(TLMM_PHYS + 0x1000UL * PIN_FIRST, 0x1000UL * PIN_COUNT, 0x0007);
	}
	if (se == 0) {
		se = ml_io_map_unmappable(SE14_PHYS, SE14_SIZE, 0x0007);
	}
	if (gcc == 0 || tlmm == 0 || se == 0) {
		say("bt: failed to map GCC, TLMM or SE14\n");
		return false;
	}
	return true;
}

static void
se14_probe_only(void)
{
	if (!se14_map()) {
		return;
	}
	say("bt: probe: GCC vote %#x, core %#x, s_ahb %#x, m_ahb %#x, s6 %#x\n",
	    mmio_rd(gcc + GCC_QUP_VOTE), mmio_rd(gcc + GCC_QUP2_CORE_CBCR),
	    mmio_rd(gcc + GCC_QUP2_S_AHB_CBCR), mmio_rd(gcc + GCC_QUP2_M_AHB_CBCR),
	    mmio_rd(gcc + GCC_QUP2_S6_CBCR));
	if (((mmio_rd(gcc + GCC_QUP2_CORE_CBCR) | mmio_rd(gcc + GCC_QUP2_S_AHB_CBCR) |
	    mmio_rd(gcc + GCC_QUP2_M_AHB_CBCR)) & CBCR_OFF) == 0) {
		uint32_t fw = mmio_rd(se + SE_GENI_FW_REVISION_RO);

		say("bt: probe: SE14 protocol %u, fw %#x, FIFO %s, status %#x\n",
		    (fw >> 8) & 0xffu, fw, (mmio_rd(se + SE_GENI_IF_DISABLE_RO) & 1u) ? "DISABLED" : "on",
		    mmio_rd(se + SE_GENI_STATUS));
	} else {
		say("bt: probe: wrapper 2 bus clocks currently off (normal before bt=1)\n");
	}
	se14_pins(true);
	(void)bt_en_find(true);
}

static bool
se14_open(void)
{
	uint32_t fw;

	if (!se14_map()) {
		return false;
	}
	mmio_wr(gcc + GCC_QUP_VOTE, mmio_rd(gcc + GCC_QUP_VOTE) | GCC_QUP_VOTE_BITS);
	for (int i = 0; i < 1000 && ((mmio_rd(gcc + GCC_QUP2_CORE_CBCR) |
	    mmio_rd(gcc + GCC_QUP2_S_AHB_CBCR) | mmio_rd(gcc + GCC_QUP2_M_AHB_CBCR)) & CBCR_OFF); i++) {
		sleep_us(1);
	}
	if ((mmio_rd(gcc + GCC_QUP2_CORE_CBCR) | mmio_rd(gcc + GCC_QUP2_S_AHB_CBCR) |
	    mmio_rd(gcc + GCC_QUP2_M_AHB_CBCR)) & CBCR_OFF) {
		say("bt: wrapper 2 bus clocks stay off\n");
		return false;
	}
	fw = mmio_rd(se + SE_GENI_FW_REVISION_RO);
	say("bt: se14: protocol %u, fw %#x, FIFO %s, hw %#x/%#x\n",
	    (fw >> 8) & 0xffu, fw, (mmio_rd(se + SE_GENI_IF_DISABLE_RO) & 1u) ? "DISABLED" : "on",
	    mmio_rd(se + SE_HW_PARAM_0), mmio_rd(se + SE_HW_PARAM_1));
	if (((fw >> 8) & 0xffu) != PROTOCOL_UART || (mmio_rd(se + SE_GENI_IF_DISABLE_RO) & 1u)) {
		say("bt: se14 is not FIFO UART\n");
		return false;
	}
	if (!se14_set_clock(115200u)) {
		return false;
	}
	for (int i = 0; i < 1000 && (mmio_rd(gcc + GCC_QUP2_S6_CBCR) & CBCR_OFF); i++) {
		sleep_us(1);
	}
	if (mmio_rd(gcc + GCC_QUP2_S6_CBCR) & CBCR_OFF) {
		say("bt: clock s6 stays off (%#x)\n", mmio_rd(gcc + GCC_QUP2_S6_CBCR));
		return false;
	}
	se14_pins(false);
	return true;
}

static bool
se14_config(uint32_t baud, uint32_t oversampling)
{
	uint32_t divider, rx_depth, cfg[4];

	if (se_hz % (baud * oversampling) != 0) {
		return false;
	}
	divider = se_hz / (baud * oversampling);
	if (divider == 0 || divider > 0xfffu) {
		return false;
	}
	rx_depth = (mmio_rd(se + SE_HW_PARAM_1) >> 16) & 0x3fu;
	rx_depth = rx_depth != 0 ? rx_depth : 16u;

	se14_stop_cmd(SE_GENI_M_CMD_CTRL, GENI_M_ACTIVE);
	se14_stop_cmd(SE_GENI_S_CMD_CTRL, GENI_S_ACTIVE);
	/* Flush any stale hardware RX FIFO words left from previous baud/boot */
	for (uint32_t w = 0; w < 64u && (mmio_rd(se + SE_GENI_RX_FIFO_STATUS) & 0x1ffffffu) != 0; w++) {
		(void)mmio_rd(se + SE_GENI_RX_FIFO);
	}

	mmio_wr(se + SE_GSI_EVENT_EN, 0);
	mmio_wr(se + SE_GENI_CGC_CTRL, mmio_rd(se + SE_GENI_CGC_CTRL) | 0x7fu);
	mmio_wr(se + SE_DMA_GENERAL_CFG, mmio_rd(se + SE_DMA_GENERAL_CFG) | 0xfu);
	mmio_wr(se + SE_GENI_OUTPUT_CTRL, 0x7fu);
	mmio_wr(se + SE_GENI_FORCE_DEFAULT, 1u);
	mmio_wr(se + SE_IRQ_EN, mmio_rd(se + SE_IRQ_EN) | 0xfu);
	mmio_wr(se + SE_GENI_S_IRQ_EN, 0x7fc0007fu);
	mmio_wr(se + SE_GENI_M_IRQ_EN, 0);
	mmio_wr(se + SE_GENI_DMA_MODE, mmio_rd(se + SE_GENI_DMA_MODE) & ~1u);

	for (unsigned i = 0; i < 4u; i++) {
		cfg[i] = ((8u * i) << 5) | (7u << 1);
	}
	cfg[3] |= 1u;
	mmio_wr(se + SE_GENI_TX_PACK0, cfg[0] | (cfg[1] << 10));
	mmio_wr(se + SE_GENI_TX_PACK1, cfg[2] | (cfg[3] << 10));
	mmio_wr(se + SE_GENI_RX_PACK0, cfg[0] | (cfg[1] << 10));
	mmio_wr(se + SE_GENI_RX_PACK1, cfg[2] | (cfg[3] << 10));
	mmio_wr(se + SE_GENI_BYTE_GRAN, 0);

	mmio_wr(se + SE_GENI_RX_WATERMARK, 2u);
	mmio_wr(se + SE_GENI_RX_RFR_WM, rx_depth > 2u ? rx_depth - 2u : 1u);
	mmio_wr(se + SE_UART_LOOPBACK, 0);
	mmio_wr(se + SE_UART_TX_TRANS_CFG, 0);
	mmio_wr(se + SE_UART_TX_PARITY, 0);
	mmio_wr(se + SE_UART_RX_TRANS_CFG, 0);
	mmio_wr(se + SE_UART_RX_PARITY, 0);
	mmio_wr(se + SE_UART_TX_WORD_LEN, 8u);
	mmio_wr(se + SE_UART_RX_WORD_LEN, 8u);
	mmio_wr(se + SE_UART_TX_STOP_BITS, 0);
	mmio_wr(se + SE_UART_RX_STALE, 10u * 16u);
	mmio_wr(se + SE_UART_MANUAL_RFR, 0);
	mmio_wr(se + SE_GENI_CLK_SEL, se_clock_select);
	mmio_wr(se + SE_GENI_M_CLK_CFG, (divider << 4) | 1u);
	mmio_wr(se + SE_GENI_S_CLK_CFG, (divider << 4) | 1u);
	mmio_wr(se + SE_GENI_S_CMD0, UART_START_READ << OPCODE_SHIFT);
	rx_len = 0;
	current_baud = baud;
	uart_changed = true;
	say("bt: uart: %u 8N1 RTS/CTS, os=%u, div=%u of %u Hz\n", baud, oversampling, divider, se_hz);
	return true;
}

static uint32_t
se14_rx_poll(void)
{
	uint32_t s_irq = mmio_rd(se + SE_GENI_S_IRQ_STATUS);
	uint32_t status = mmio_rd(se + SE_GENI_RX_FIFO_STATUS);
	uint32_t words = status & 0x1ffffffu, got = 0;

	if (s_irq != 0) {
		mmio_wr(se + SE_GENI_S_IRQ_CLEAR, s_irq);
		if (s_irq & CMD_DONE) {
			mmio_wr(se + SE_GENI_S_CMD0, UART_START_READ << OPCODE_SHIFT);
		}
	}
	for (uint32_t i = 0; i < words && rx_len + 4u <= sizeof(rx_buf); i++) {
		uint32_t word = mmio_rd(se + SE_GENI_RX_FIFO), bytes = 4u;

		if (i + 1u == words && (status & (1u << 31))) {
			bytes = (status >> 28) & 7u;
			if (bytes == 0) {
				bytes = 4u;
			} else if (bytes > 4u) {
				continue;
			}
		}
		for (uint32_t k = 0; k < bytes; k++) {
			rx_buf[rx_len++] = (uint8_t)(word >> (8u * k));
		}
		got += bytes;
	}
	return got;
}

static uint32_t
se14_rx_drain(void)
{
	uint32_t before = rx_len, got = se14_rx_poll();

	rx_len = before;
	return got;
}

static void
se14_rx_take(uint32_t n)
{
	if (n >= rx_len) {
		rx_len = 0;
		return;
	}
	memmove(rx_buf, rx_buf + n, rx_len - n);
	rx_len -= n;
}

static bool
se14_write(const uint8_t *data, uint32_t length)
{
	uint32_t depth = (mmio_rd(se + SE_HW_PARAM_0) >> 16) & 0x3fu;

	if (leaving || length == 0) {
		return length == 0;
	}
	depth = depth != 0 ? depth : 16u;
	mmio_wr(se + SE_GENI_M_IRQ_CLEAR, 0xffffffffu);
	mmio_wr(se + SE_UART_TX_TRANS_LEN, length);
	mmio_wr(se + SE_GENI_M_CMD0, UART_START_TX << OPCODE_SHIFT);
	for (uint32_t i = 0; i < length; i += 4u) {
		uint32_t word = 0;

		for (int t = 0; (mmio_rd(se + SE_GENI_TX_FIFO_STATUS) & 0x0fffffffu) + 1u >= depth; t++) {
			if (leaving || t > 200000) {
				say("bt: uart: TX stalled at %u/%u bytes\n", i, length);
				se14_stop_cmd(SE_GENI_M_CMD_CTRL, GENI_M_ACTIVE);
				return false;
			}
			if (discard_rx) {
				(void)se14_rx_drain();
			} else {
				(void)se14_rx_poll();
			}
			sleep_us(50);
		}
		for (uint32_t k = 0; k < 4u && i + k < length; k++) {
			word |= (uint32_t)data[i + k] << (8u * k);
		}
		mmio_wr(se + SE_GENI_TX_FIFO, word);
	}
	for (int t = 0; t < 200000; t++) {
		if (mmio_rd(se + SE_GENI_M_IRQ_STATUS) & CMD_DONE) {
			mmio_wr(se + SE_GENI_M_IRQ_CLEAR, CMD_DONE);
			return true;
		}
		if ((mmio_rd(se + SE_GENI_STATUS) & GENI_M_ACTIVE) == 0 &&
		    (mmio_rd(se + SE_GENI_TX_FIFO_STATUS) & 0x0fffffffu) == 0) {
			mmio_wr(se + SE_GENI_M_IRQ_CLEAR, 0xffffffffu);
			return true;
		}
		if (leaving) {
			return false;
		}
		if (discard_rx) {
			(void)se14_rx_drain();
		} else {
			(void)se14_rx_poll();
		}
		sleep_us(50);
	}
	say("bt: uart: TX of %u bytes timed out\n", length);
	se14_stop_cmd(SE_GENI_M_CMD_CTRL, GENI_M_ACTIVE);
	return false;
}

/* ---- IRQ + board_bt_controller callbacks ------------------------------------------------------------- */

static void
se14_isr(__unused void *ctx, uint32_t intid)
{
	gic_v3_spi_mask(intid);
	thread_wakeup((event_t)&rx_event);
}

static void
wcn7850_kick(void)
{
	__atomic_store_n(&kicked, 1, __ATOMIC_RELEASE);
	thread_wakeup((event_t)&rx_event);
}

static int
wcn7850_send(const uint8_t *h4, unsigned length)
{
	return se14_write(h4, length) ? 0 : EIO;
}

static void
se14_rx_wait(uint64_t deadline)
{
	uint64_t now = now_us(), at;

	if (!irq_attached || leaving) {
		sleep_us(100);
		return;
	}
	if (now >= deadline) {
		return;
	}
	nanoseconds_to_absolutetime((deadline - now) * 1000u, &at);
	assert_wait_deadline((event_t)&rx_event, THREAD_UNINT, mach_absolute_time() + at);
	gic_v3_spi_unmask(SE14_GIC_INTID);
	if ((mmio_rd(se + SE_GENI_RX_FIFO_STATUS) & 0x1ffffffu) != 0 ||
	    __atomic_load_n(&kicked, __ATOMIC_ACQUIRE) != 0) {
		clear_wait(current_thread(), THREAD_AWAKENED);
		gic_v3_spi_mask(SE14_GIC_INTID);
		return;
	}
	thread_block(THREAD_CONTINUE_NULL);
	gic_v3_spi_mask(SE14_GIC_INTID);
}

static int
wcn7850_receive(uint8_t *h4, unsigned room, unsigned wait_ms)
{
	uint64_t deadline = now_us() + (uint64_t)wait_ms * 1000u;

	while (!leaving) {
		unsigned plen = 0;
		bool drop = false, wake_ack = false;
		int rc;

		(void)se14_rx_poll();
		while (rx_len > 0) {
			rc = bt_wcn7850_h4_classify(rx_buf, rx_len, sizeof(rx_buf), &plen, &drop, &wake_ack);
			if (rc == 0) {
				break;
			}
			if (wake_ack) {
				uint8_t ack = BT_WCN7850_IBS_WAKE_ACK;

				(void)se14_write(&ack, 1u);
			}
			if (drop) {
				se14_rx_take(plen);
				continue;
			}
			if (plen > room) {
				say("bt: packet of %u bytes exceeds room %u, dropped\n", plen, room);
				se14_rx_take(plen);
				return -1;
			}
			memcpy(h4, rx_buf, plen);
			se14_rx_take(plen);
			__atomic_store_n(&kicked, 0, __ATOMIC_RELEASE);
			return (int)plen;
		}
		if (__atomic_exchange_n(&kicked, 0, __ATOMIC_ACQ_REL) != 0 || now_us() >= deadline) {
			return 0;
		}
		se14_rx_wait(deadline);
	}
	return 0;
}

static const struct board_bt_controller wcn7850_ctrl = {
	.name = "WCN7850 Bluetooth (SE14)",
	.send = wcn7850_send,
	.receive = wcn7850_receive,
	.kick = wcn7850_kick,
};

/* ---- HCI / EDL bring-up helpers ---------------------------------------------------------------------- */

static bool
hci_send_cmd(uint16_t op, const uint8_t *param, uint32_t n)
{
	uint8_t pkt[4 + 255];

	if (n > 255u) {
		return false;
	}
	pkt[0] = BT_WCN7850_H4_CMD;
	pkt[1] = (uint8_t)op;
	pkt[2] = (uint8_t)(op >> 8);
	pkt[3] = (uint8_t)n;
	if (n > 0) {
		memcpy(pkt + 4, param, n);
	}
	return se14_write(pkt, 4u + n);
}

static uint32_t
hci_wait_event(uint8_t *ev, uint32_t max, uint32_t wait_ms)
{
	uint64_t deadline = now_us() + (uint64_t)wait_ms * 1000u;

	while (!leaving) {
		unsigned plen = 0;
		bool drop = false, wake_ack = false;

		(void)se14_rx_poll();
		while (rx_len > 0) {
			int rc = bt_wcn7850_h4_classify(rx_buf, rx_len, sizeof(rx_buf), &plen, &drop, &wake_ack);

			if (rc == 0) {
				break;
			}
			if (wake_ack) {
				uint8_t ack = BT_WCN7850_IBS_WAKE_ACK;

				(void)se14_write(&ack, 1u);
			}
			if (drop || rx_buf[0] != BT_WCN7850_H4_EVT) {
				se14_rx_take(plen);
				continue;
			}
			{
				uint32_t keep = plen < max ? plen : max;

				memcpy(ev, rx_buf, keep);
				se14_rx_take(plen);
				return keep;
			}
		}
		if (now_us() >= deadline) {
			return 0;
		}
		sleep_us(100);
	}
	return 0;
}

static uint32_t
hci_cmd(uint16_t op, const uint8_t *param, uint32_t n, uint8_t *ev, uint32_t max, uint32_t wait_ms)
{
	if (!hci_send_cmd(op, param, n)) {
		return 0;
	}
	for (int others = 0; others < 16; others++) {
		uint32_t got = hci_wait_event(ev, max, wait_ms);

		if (got == 0) {
			return 0;
		}
		if ((ev[1] == BT_WCN7850_EV_CC && got >= 6u && (ev[4] | (ev[5] << 8)) == op) ||
		    (ev[1] == BT_WCN7850_EV_CS && got >= 7u && (ev[5] | (ev[6] << 8)) == op)) {
			return got;
		}
	}
	return 0;
}

static bool
darwin_bt_mac(uint8_t mac[6])
{
	DTEntry chosen;
	const void *val;
	unsigned int size;

	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) != kSuccess ||
	    SecureDTGetProperty(chosen, "mac-address-bluetooth0", &val, &size) != kSuccess || size < 6u) {
		return false;
	}
	memcpy(mac, val, 6u);
	return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0;
}

static bool
switch_baud_3m(void)
{
	uint8_t code = BT_WCN7850_BAUD_3000000, req = BT_WCN7850_EDL_VERSION;
	uint8_t ev[64];
	struct bt_wcn7850_ver check;

	/* Hold RFR high (not ready) before 0xFC48 so WCN7850 buffers its reply until we switch to 3 Mbaud */
	mmio_wr(se + SE_UART_MANUAL_RFR, (1u << 31) | (1u << 1));
	if (!hci_send_cmd(BT_WCN7850_OP_BAUD, &code, 1u)) {
		mmio_wr(se + SE_UART_MANUAL_RFR, 0);
		return false;
	}
	sleep_ms(10);
	se14_stop_cmd(SE_GENI_M_CMD_CTRL, GENI_M_ACTIVE);
	se14_stop_cmd(SE_GENI_S_CMD_CTRL, GENI_S_ACTIVE);
	if (!se14_set_clock(3000000u) || !se14_config(3000000u, 16u)) {
		mmio_wr(se + SE_UART_MANUAL_RFR, 0);
		return false;
	}
	sleep_ms(10);
	{
		uint32_t n = hci_cmd(BT_WCN7850_OP_EDL, &req, 1u, ev, sizeof(ev), 1000u);

		if (!bt_wcn7850_parse_version(ev, n, &check)) {
			say("bt: WCN7850 did not answer EDL_VERSION at 3000000 baud\n");
			return false;
		}
	}
	return true;
}

static bool
download_file(const char *name, const uint8_t *data, uint32_t size, bool is_nvm)
{
	uint32_t mode = 0, sent = 0, pieces = 0;
	uint8_t cmd[2 + BT_WCN7850_EDL_SEG_MAX], ev[64];

	if (data == NULL || size < 16u || size > (1u << 20)) {
		say("bt: %s: missing or invalid size (%u)\n", name, size);
		return false;
	}
	if (!is_nvm) {
		if (data[0] != 1u) {
			say("bt: %s: TLV type %u, expected 1\n", name, data[0]);
			return false;
		}
		mode = data[14];
	} else {
		sleep_ms(10);
	}
	say("bt: %s: sending %u bytes (%s)\n", name, size, (is_nvm || mode == 0) ? "acked" : "unanswered");
	cmd[0] = BT_WCN7850_EDL_TLV;
	while (sent < size) {
		uint32_t piece = size - sent < BT_WCN7850_EDL_SEG_MAX ? size - sent : BT_WCN7850_EDL_SEG_MAX;
		bool need_ack = is_nvm || mode != 3u;
		bool is_last = (sent + piece >= size);

		cmd[1] = (uint8_t)piece;
		memcpy(cmd + 2, data + sent, piece);
		if (!need_ack) {
			discard_rx = !is_last;
			bool ok = hci_send_cmd(BT_WCN7850_OP_EDL, cmd, 2u + piece);
			discard_rx = false;

			if (!ok) {
				say("bt: %s: piece %u send failed\n", name, pieces);
				return false;
			}
			if (!is_last) {
				for (int w = 0; w < 60; w++) {
					if (se14_rx_drain() != 0) {
						break;
					}
					sleep_us(50);
				}
				(void)se14_rx_drain();
			}
		} else {
			uint32_t n = hci_cmd(BT_WCN7850_OP_EDL, cmd, 2u + piece, ev, sizeof(ev), 2000u);

			if (n < 8u || ev[1] != BT_WCN7850_EV_CC || ev[6] != 0 || ev[7] != BT_WCN7850_EDL_TLV) {
				say("bt: %s: piece %u failed (rx=%u)\n", name, pieces, n);
				if (n > 0) {
					bt_hex("nvm/patch reply", ev, n);
				}
				return false;
			}
			sleep_ms(5);
		}
		sent += piece;
		pieces++;
	}
	if (!is_nvm && mode != 0) {
		uint32_t got = hci_wait_event(ev, sizeof(ev), 1000u);

		if (got > 0) {
			bt_hex("patch final event", ev, got);
		}
	}
	say("bt: %s: taken (%u pieces)\n", name, pieces);
	return true;
}

static bool
download_firmware(const struct bt_wcn7850_ver *v)
{
	char patch_name[32], nvm_names[3][32];
	uint64_t size64 = 0;
	const uint8_t *data;
	uint32_t do_nvm = 1u, cap = 0;
	uint16_t board_id = 0;
	uint8_t mac[6], req = BT_WCN7850_EDL_BOARD_ID, ev[64];
	bool has_mac;

	snprintf(patch_name, sizeof(patch_name), "hmtbtfw%02x.tlv", v->rom_ver);
	data = hakios_image_file("fw", patch_name, &size64, NULL);
	if (data == NULL || size64 > (1u << 20) || !download_file(patch_name, data, (uint32_t)size64, false)) {
		say("bt: rampatch %s failed\n", patch_name);
		return false;
	}
	sleep_ms(10);
	{
		uint32_t n = hci_cmd(BT_WCN7850_OP_EDL, &req, 1u, ev, sizeof(ev), 500u);

		if (bt_wcn7850_parse_board_id(ev, n, &board_id)) {
			say("bt: WCN7850 board_id %#x\n", board_id);
		} else {
			say("bt: WCN7850 no board_id, using default NVM\n");
		}
	}
	(void)PE_parse_boot_argn("bt_nvm", &do_nvm, sizeof(do_nvm));
	if (do_nvm != 0) {
		unsigned count = bt_wcn7850_nvm_names(v->rom_ver, board_id, nvm_names);
		const char *picked = NULL;

		for (unsigned i = 0; i < count; i++) {
			data = hakios_image_file("fw", nvm_names[i], &size64, NULL);
			if (data != NULL && size64 <= sizeof(nvm_buf)) {
				picked = nvm_names[i];
				break;
			}
		}
		if (picked == NULL) {
			say("bt: no NVM file in fw/ for rom %02x board %#x\n", v->rom_ver, board_id);
			return false;
		}
		memcpy(nvm_buf, data, (size_t)size64);
		has_mac = darwin_bt_mac(mac);
		if (!bt_wcn7850_nvm_patch(nvm_buf, (uint32_t)size64, current_baud, mac, has_mac)) {
			say("bt: NVM %s patch failed (missing tag 17 or bad baud)\n", picked);
			return false;
		}
		if (PE_parse_boot_argn("bt_nvm_max", &cap, sizeof(cap)) && cap >= BT_WCN7850_EDL_SEG_MAX && cap < size64) {
			size64 = (cap / BT_WCN7850_EDL_SEG_MAX) * BT_WCN7850_EDL_SEG_MAX;
		} else if (v->rom_ver == 0x20u && size64 > 9477u && strcmp(picked, "hmtnv20.bin") == 0) {
			/* WCN7850 peach_v2 rejects piece 39 (tail after 39*243 = 9477 B) with status 0x06 */
			size64 = 9477u;
		}
		if (!download_file(picked, nvm_buf, (uint32_t)size64, true)) {
			return false;
		}
	}
	/* Disable SoC debug logging (0xfc17) and reset into patched firmware */
	{
		static const uint8_t log_off[2] = { 0x14, 0x00 };
		uint8_t ev[64];

		(void)hci_cmd(BT_WCN7850_OP_LOG, log_off, sizeof(log_off), ev, sizeof(ev), 500u);
		{
			uint32_t rn = hci_cmd(BT_WCN7850_OP_RESET, NULL, 0, ev, sizeof(ev), 2000u);

			if (rn < 7u || ev[1] != BT_WCN7850_EV_CC || ev[6] != 0) {
				say("bt: HCI_Reset after firmware failed (rx=%u)\n", rn);
				return false;
			}
		}
	}
	return true;
}

static void
wcn7850_power_down(void)
{
	if (irq_attached) {
		gic_v3_spi_detach(SE14_GIC_INTID);
		irq_attached = false;
	}
	if (en_changed) {
		(void)bt_en_set(false);
	}
	if (uart_changed && se != 0) {
		se14_stop_cmd(SE_GENI_M_CMD_CTRL, GENI_M_ACTIVE);
		se14_stop_cmd(SE_GENI_S_CMD_CTRL, GENI_S_ACTIVE);
		mmio_wr(se + SE_GENI_M_IRQ_EN, 0);
		mmio_wr(se + SE_GENI_S_IRQ_EN, 0);
		mmio_wr(se + SE_IRQ_EN, 0);
		uart_changed = false;
	}
}

static void __attribute__((noreturn))
wcn7850_thread(__unused void *param, __unused wait_result_t result)
{
	struct bt_wcn7850_ver ver;
	uint8_t ev[64], req;
	uint32_t want_baud = 115200u, fw = 1u;
	bool got_ver = false;

	{
		struct thread_precedence_policy pol = { .importance = 63 };

		(void)thread_policy_set(current_thread(), THREAD_PRECEDENCE_POLICY,
		    (thread_policy_t)&pol, THREAD_PRECEDENCE_POLICY_COUNT);
	}
	if (bt_level == -1) {
		se14_probe_only();
		board_bt_set_state(0);
		thread_terminate(current_thread());
	}
	if (!bt_en_set(true)) {
		goto failed;
	}
	sleep_ms(100);
	if (!se14_open()) {
		goto failed;
	}
	for (uint32_t os = 16u; os <= 32u && !got_ver; os += 16u) {
		if (!se14_config(115200u, os)) {
			continue;
		}
		sleep_ms(20);
		(void)se14_rx_drain();
		req = BT_WCN7850_EDL_VERSION;
		uint32_t n = hci_cmd(BT_WCN7850_OP_EDL, &req, 1u, ev, sizeof(ev), 500u);

		if (bt_wcn7850_parse_version(ev, n, &ver)) {
			got_ver = true;
		}
	}
	if (!got_ver) {
		say("bt: WCN7850 did not answer EDL_VERSION on SE14\n");
		goto failed;
	}
	say("bt: WCN7850 product %#x soc %#x rom %#x patch %#x (rom_ver %02x)\n",
	    ver.product, ver.soc, ver.rom, ver.patch, ver.rom_ver);

	if (bt_level < 2) {
		say("bt: WCN7850 identified (bt=1); powering down at run end\n");
		board_bt_set_state(3);
		thread_terminate(current_thread());
	}

	(void)PE_parse_boot_argn("bt_fw", &fw, sizeof(fw));
	(void)PE_parse_boot_argn("bt_baud", &want_baud, sizeof(want_baud));
	if (want_baud != 115200u && want_baud != 3000000u) {
		say("bt: unsupported bt_baud=%u, staying at 115200\n", want_baud);
		want_baud = 115200u;
	}
	if (want_baud == 3000000u && fw == 0) {
		say("bt: bt_baud=3000000 ignored with bt_fw=0 (ROM resets to 115200)\n");
		want_baud = 115200u;
	}
	if (want_baud == 3000000u && !switch_baud_3m()) {
		say("bt: 3 Mbaud switch failed, aborting\n");
		goto failed;
	}
	if (fw != 0) {
		if (!download_firmware(&ver)) {
			goto failed;
		}
	} else {
		uint32_t rn = hci_cmd(BT_WCN7850_OP_RESET, NULL, 0, ev, sizeof(ev), 2000u);

		if (rn < 7u || ev[1] != BT_WCN7850_EV_CC || ev[6] != 0) {
			goto failed;
		}
		say("bt: running ROM without firmware (bt_fw=0)\n");
	}
	if (gic_v3_spi_attach(SE14_GIC_INTID, false, se14_isr, NULL) == KERN_SUCCESS) {
		gic_v3_spi_mask(SE14_GIC_INTID);
		irq_attached = true;
		say("bt: attached SE14 GIC INTID %u\n", SE14_GIC_INTID);
	}
	{
		int err = board_bt_start(&wcn7850_ctrl);

		if (err != 0) {
			say("bt: board_bt_start failed (%d)\n", err);
			goto failed;
		}
	}
	say("bt: WCN7850 is Darwin's from here on\n");
	board_bt_set_state(2);
	thread_terminate(current_thread());

failed:
	say("bt: WCN7850 bring-up failed; powering down\n");
	wcn7850_power_down();
	board_bt_set_state(-1);
	thread_terminate(current_thread());
}

void
hakios_bt_wcn7850_init(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("bt", &bt_level, sizeof(bt_level)) ||
	    (bt_level != -1 && bt_level != 1 && bt_level != 2)) {
		bt_level = 0;
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_BLUETOOTH_WCN7850)) {
		bt_level = 0;
		return;
	}
	board_bt_set_state(1);
	if (kernel_thread_start(wcn7850_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		board_bt_set_state(-1);
	}
}

void
hakios_bt_wcn7850_quiesce(void)
{
	if (bt_level == 0) {
		return;
	}
	leaving = true;
	wcn7850_power_down();
}
