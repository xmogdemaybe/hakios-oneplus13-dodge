/*
 * The touch screen of the OnePlus 13 (dodge, SM8750): a Synaptics S3910 on SPI, as a source of
 * touch records for /dev/hakios-touch (board/input.h). Only with boot-arg touchscreen=1 (or synaptics=1).
 *
 * Ported from hakios_devices_dodge/drivers/input/hakios.synaptics.c:
 *   - the SPI bus is GPIO 48/49/50/51 of the TLMM, bit-banged (mode 0, MSB first);
 *   - the panel's AVDD is GPIO3 of the PM8550VS (SPMI page 0x8a, ppid 0x98a), powered through the
 *     arbiter's write side (0x0c500000, opcode 0);
 *   - VDD_IO 1.8V is ldo.b4 of the PM8550, voted through the apps RSC drv@2 at 0x16520000
 *     (command addresses from the AOP command database at 0x81c60000);
 *   - the protocol is Synaptics TouchCom, keeping the firmware's own default report config.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <sys/board/input.h>
#include <sys/systm.h>
#include "time.h"
#include "log.h"

extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t, vm_size_t);
extern kern_return_t thread_terminate(thread_t);

static uint32_t
s39_rd(uintptr_t a)
{
	return *(volatile uint32_t *)a;
}

static void
s39_wr(uintptr_t a, uint32_t v)
{
	*(volatile uint32_t *)a = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

static void
s39_delay(unsigned us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

#define S39_TLMM_PA      0x0f100000ULL /* TLMM per-pin register bank */
#define S39_RSC_PA       0x16520000ULL /* apps rsc drv@2 */
#define S39_DB_PA        0x81c60000ULL /* aop cmd-db */
#define S39_SPMI_CORE_PA 0x0c400000ULL
#define S39_SPMI_CNFG_PA 0x0c42d000ULL
#define S39_SPMI_OBS_PA  0x0c440000ULL
#define S39_SPMI_CHN_PA  0x0c500000ULL
#define S39_SPMI_CHN_SZ  0x00400000ULL
#define S39_MAX          2048

struct s39_hw {
	uintptr_t gpio, rsc, db, spmi_core, spmi_cnfg, spmi_obs, spmi_chn;
	uint32_t regulator, rsc_id, last_status, slot;
	uint8_t header[4], data[S39_MAX + 3];
	unsigned length;
};

static uintptr_t
s39_cfg(struct s39_hw *h, unsigned pin)
{
	return h->gpio + 0x1000 * pin;
}

static void
s39_set(struct s39_hw *h, unsigned pin, unsigned high)
{
	s39_wr(s39_cfg(h, pin) + 4, high ? 2 : 0);
}

static unsigned
s39_get(struct s39_hw *h, unsigned pin)
{
	return s39_rd(s39_cfg(h, pin) + 4) & 1;
}

static void
s39_pin(struct s39_hw *h, unsigned pin, unsigned output, unsigned high)
{
	if (output) {
		s39_set(h, pin, high);
	}
	/* Preserve eGPIO/security bits; mux GPIO, no pull, 6 mA. */
	uint32_t v = s39_rd(s39_cfg(h, pin));
	s39_wr(s39_cfg(h, pin), (v & ~0x3ffu) | (2 << 6) | (output << 9));
}

static uint16_t
s39_le16(const uint8_t *p)
{
	return p[0] | (uint16_t)p[1] << 8;
}

static uint32_t
s39_le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t
s39_find_ldob4(struct s39_hw *h)
{
	const uint8_t *db = (const uint8_t *)h->db;
	if (s39_le32(db + 4) != 0x0c0330db) {
		return 0;
	}
	for (unsigned s = 0; s < 8; s++) {
		const uint8_t *d = db + 8 + s * 16;
		unsigned off = s39_le16(d + 2), n = s39_le16(d + 6);
		if (!s39_le16(d) || n > 512 || off + n * 24 > 0x20000 - 144) {
			continue;
		}
		for (unsigned i = 0; i < n; i++) {
			const uint8_t *e = db + 144 + off + 24 * i;
			if (e[0] == 'l' && e[1] == 'd' && e[2] == 'o' && e[3] == 'b' &&
			    e[4] == '4' && !e[5] && !e[6] && !e[7]) {
				return s39_le32(e + 16);
			}
		}
	}
	return 0;
}

/*
 * PM8550VS GPIO3 = AVDD 2.8V. Reads go through the observer channel (0x0c440000 + 0x20*apid);
 * writes go through the chnls channel (0x0c500000 + 0x1000*apid) with opcode 0.
 */
static int
s39_obs_read(struct s39_hw *h, int apid, uint8_t off, uint8_t *val)
{
	volatile uint32_t *o = (volatile uint32_t *)(h->spmi_obs + 0x20 * apid);
	uint32_t st = 0;

	hakios_spmi_lock();
	o[0] = (13u << 27) | ((uint32_t)off << 4) | 0u;
	for (int t = 0; t < 2000000; t++) {
		st = o[2];
		if (st & 1) {
			break;
		}
	}
	if ((st & 1) && !(st & 0xe)) {
		*val = o[6] & 0xff;
		hakios_spmi_unlock();
		return 0;
	}
	hakios_spmi_unlock();
	return (st & 0xf) ? -(int)(st & 0xf) : -1;
}

static int
s39_chwn(struct s39_hw *h, int apid, uint32_t opc, uint8_t off, uint8_t val)
{
	volatile uint32_t *w = (volatile uint32_t *)(h->spmi_chn + 0x1000 * apid);
	uint32_t st = 0;

	hakios_spmi_lock();
	w[4] = val;                                /* WDATA +0x10 */
	w[0] = (opc << 27) | ((uint32_t)off << 4); /* CMD +0x00 */
	for (int t = 0; t < 1000000; t++) {
		st = w[2];                         /* STATUS +0x08 */
		if (st & 1) {
			break;
		}
	}
	hakios_spmi_unlock();
	if ((st & 1) && !(st & 0xe)) {
		return 0;
	}
	return (st & 0xf) ? -(int)(st & 0xf) : -1;
}

static int
s39_avdd(struct s39_hw *h, int *apid_out)
{
	uintptr_t core = h->spmi_core;
	unsigned cnt = s39_rd(core + 4) & 0x7ff;
	int apid = -1;
	if (cnt == 0 || cnt > 1024) {
		cnt = 1024;
	}
	for (unsigned i = 0; i < cnt; i++) {
		uint32_t v = s39_rd(core + 0x2000 + 4 * i);
		if (v && ((v >> 8) & 0xfff) == 0x98a) {
			unsigned owner = s39_rd(h->spmi_cnfg + 4 * i) & 7;
			if (owner == 0 && (uint64_t)(i + 1) * 0x1000ULL <= S39_SPMI_CHN_SZ) {
				apid = (int)i;
				break;
			}
		}
	}
	if (apid < 0) {
		hakios_say("s3910: avdd gpio3(0x98a) EE0 channel not found\n");
		return -1;
	}
	if (apid_out != NULL) {
		*apid_out = apid;
	}
	h->last_status = (uint32_t)apid;
	if (s39_chwn(h, apid, 0, 0x46, 0x00) != 0) { /* AVDD off */
		return -2;
	}
	s39_delay(100000);
	static const struct { uint8_t off, val; } seq[] = {
		{0x40, 0x02}, {0x41, 0x01}, {0x42, 0x04}, {0x43, 0x00},
		{0x44, 0x80}, {0x45, 0x01}, {0x46, 0x80},
	};
	for (unsigned i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
		if (s39_chwn(h, apid, 0, seq[i].off, seq[i].val) != 0) {
			return -3;
		}
	}
	uint8_t post[7] = { 0 };
	for (unsigned i = 0; i < 7; i++) {
		if (s39_obs_read(h, apid, (uint8_t)(0x40 + i), &post[i]) != 0) {
			return -4;
		}
	}
	hakios_say("s3910: avdd gpio3(0x98a) apid=%d real: 40=%02x 41=%02x 42=%02x 43=%02x 44=%02x 45=%02x 46=%02x\n",
	    apid, post[0], post[1], post[2], post[3], post[4], post[5], post[6]);
	return (post[6] & 0x80) ? 0 : -5;
}

/* One 3-command AMC vote through an idle ACTIVE TCS slot. */
static int
s39_tcs_vote(struct s39_hw *h, const uint32_t addrs[3], const uint32_t values[3])
{
	uintptr_t base = h->rsc + 0xd00, t = 0;
	for (unsigned slot = 0; slot < 3; slot++) {
		uintptr_t candidate = base + slot * 672;
		if (s39_rd(candidate + 0x28) && !(s39_rd(candidate + 0x24) & 0x1000000) && !s39_rd(candidate + 0x2c)) {
			t = candidate;
			h->slot = slot;
			break;
		}
	}
	if (!t) {
		return -12;
	}
	uint32_t mask = 1u << h->slot, irq = s39_rd(base);
	uint32_t control = s39_rd(t + 0x24), wait = s39_rd(t + 0x20);
	s39_wr(t + 0x24, control & ~0x10000u);
	uint32_t saved[9];
	for (unsigned i = 0; i < 3; i++) {
		for (unsigned j = 0; j < 3; j++) {
			saved[i * 3 + j] = s39_rd(t + 0x34 + i * 24 + j * 4);
		}
	}
	s39_wr(base + 8, mask);
	for (unsigned i = 0; i < 3; i++) {
		s39_wr(t + 0x34 + i * 24, 0x10108);
		s39_wr(t + 0x38 + i * 24, addrs[i]);
		s39_wr(t + 0x3c + i * 24, values[i]);
	}
	s39_wr(t + 0x20, 7);
	s39_wr(t + 0x2c, 7);
	s39_wr(base, irq | mask);
	s39_wr(t + 0x24, 0x10000);
	s39_wr(t + 0x24, 0x1010000);
	unsigned i;
	for (i = 0; i < 2000 && !(s39_rd(base + 4) & mask); i++) {
		s39_delay(100);
	}
	h->last_status = s39_rd(base + 4);
	int rc = (i == 2000) ? -13 : 0;
	s39_wr(t + 0x24, 0x10000);
	s39_wr(t + 0x24, 0);
	s39_wr(t + 0x2c, 0);
	s39_wr(t + 0x20, wait);
	s39_wr(base + 8, mask);
	s39_wr(base, irq);
	for (unsigned a = 0; a < 3; a++) {
		for (unsigned j = 0; j < 3; j++) {
			s39_wr(t + 0x34 + a * 24 + j * 4, saved[a * 3 + j]);
		}
	}
	s39_wr(t + 0x24, control);
	return rc;
}

static int s39_avdd_apid = -1;

static int
s39_power(struct s39_hw *h)
{
	h->regulator = s39_find_ldob4(h);
	h->rsc_id = s39_rd(h->rsc);
	if (!h->regulator) {
		return -10;
	}
	/* ldo.b4 (VDD_IO 1.8V): voltage, enable, HPM */
	uint32_t la[3] = { h->regulator + 0, h->regulator + 4, h->regulator + 8 };
	uint32_t lv[3] = { 1800, 1, 4 };
	hakios_rpmh_lock();
	int rc = s39_tcs_vote(h, la, lv);
	hakios_rpmh_unlock();
	hakios_say("s3910: vote ldo.b4 rc=%d status=%#x\n", rc, h->last_status);
	if (rc) {
		return rc;
	}
	rc = s39_avdd(h, &s39_avdd_apid);
	if (rc) {
		hakios_say("s3910: avdd failed rc=%d\n", rc);
		return rc;
	}
	s39_delay(200000);
	return 0;
}

static void
s39_bus_init(struct s39_hw *h)
{
	s39_pin(h, 51, 1, 1); /* CS inactive first */
	s39_pin(h, 50, 1, 0);
	s39_pin(h, 49, 1, 1);
	s39_pin(h, 48, 0, 0);
	s39_pin(h, 162, 0, 0);
}

static void
s39_reset(struct s39_hw *h)
{
	s39_pin(h, 161, 1, 0);
	s39_delay(10000);
	s39_set(h, 161, 1);
	s39_delay(80000);
}

/* Mode 0, MSB first. Bit-bang transport avoids GENI firmware/clock assumptions. */
static void
s39_spi(struct s39_hw *h, const uint8_t *tx, uint8_t *rx, unsigned n)
{
	s39_set(h, 51, 0);
	s39_delay(2);
	for (unsigned i = 0; i < n; i++) {
		uint8_t v = tx ? tx[i] : 0xff, r = 0;
		for (unsigned b = 0; b < 8; b++) {
			s39_set(h, 49, (v >> (7 - b)) & 1);
			s39_set(h, 50, 1);
			r = (r << 1) | s39_get(h, 48);
			s39_set(h, 50, 0);
		}
		if (rx) {
			rx[i] = r;
		}
	}
	s39_delay(2);
	s39_set(h, 51, 1);
	s39_delay(10);
}

/* Return report/status code, or a negative transport error. */
static int
s39_read(struct s39_hw *h)
{
	h->length = 0;
	s39_spi(h, 0, h->header, 4);
	if (h->header[0] != 0xa5) {
		return -20;
	}
	unsigned n = s39_le16(h->header + 2);
	if (h->header[1] == 0 || h->header[1] == 0xff) {
		return 0;
	}
	if (n > S39_MAX) {
		return -21;
	}
	if (n) {
		s39_spi(h, 0, h->data, n + 3);
		if (h->data[0] != 0xa5 || h->data[1] != 3 || h->data[n + 2] != 0x5a) {
			return -22;
		}
		for (unsigned i = 0; i < n; i++) {
			h->data[i] = h->data[i + 2];
		}
	}
	h->length = n;
	return h->header[1];
}

static int
s39_command(struct s39_hw *h, uint8_t cmd, const uint8_t *p, unsigned n)
{
	uint8_t out[259];
	if (n > 256) {
		return -23;
	}
	out[0] = cmd;
	out[1] = (uint8_t)n;
	out[2] = (uint8_t)(n >> 8);
	for (unsigned i = 0; i < n; i++) {
		out[i + 3] = p[i];
	}
	s39_spi(h, out, 0, n + 3);
	for (unsigned i = 0; i < 100; i++) {
		s39_delay(2000);
		if (s39_get(h, 162)) {
			continue;
		}
		int r = s39_read(h);
		if (r < 0 || (r > 0 && r < 0x10)) {
			return r;
		}
	}
	return -24;
}

static struct s39_hw hw;

#define S39_MAX_CFG 256
static uint8_t rep_cfg[S39_MAX_CFG];
static unsigned rep_cfg_len;
static unsigned fw_max_x, fw_max_y;

struct s39_obj { unsigned id, cls, x, y; };

static unsigned
getbits(const uint8_t *rep, unsigned rep_bits, unsigned off, unsigned bits)
{
	if (!bits || bits > 32 || off + bits > rep_bits) {
		return 0;
	}
	unsigned out = 0, rem = bits, bo = off % 8, by = off / 8;
	while (rem) {
		unsigned d = rep[by] >> bo;
		unsigned avail = 8 - bo, take = avail < rem ? avail : rem;
		d &= 0xffu >> (8 - take);
		out |= d << (bits - rem);
		bo = 0;
		by++;
		rem -= take;
	}
	return out;
}

static void
commit_obj(struct s39_obj cur, struct s39_obj objs[10], unsigned *mask, unsigned *seen)
{
	if (cur.id >= 10 || (*seen & (1u << cur.id))) {
		return;
	}
	*seen |= 1u << cur.id;
	if (cur.cls == 1 || cur.cls == 2 || cur.cls == 3 || cur.cls == 5 || cur.cls == 8) {
		objs[cur.id].cls = cur.cls;
		objs[cur.id].x = cur.x;
		objs[cur.id].y = cur.y;
		*mask |= 1u << cur.id;
	}
}

static int
s39_decode_frame(const uint8_t *rep, unsigned rep_len, struct s39_obj objs[10], unsigned *mask)
{
	if (!rep_cfg_len || !fw_max_x || !fw_max_y) {
		return -1;
	}
	unsigned rep_bits = rep_len * 8;
	unsigned off = 0, num_active = 0, have_num = 0;
	unsigned seen = 0, idx = 0, loop_next = 0, objects = 0, loop_start_off = 0;
	unsigned steps = 0, max_steps = rep_cfg_len * 16u + 16u;
	struct s39_obj cur = { 0, 0, 0, 0 };
	int cur_valid = 0;
	*mask = 0;
	memset(objs, 0, 10 * sizeof(*objs));

	while (idx < rep_cfg_len && steps++ < max_steps) {
		unsigned code = rep_cfg[idx++];
		switch (code) {
		case 0x00:
			goto done;
		case 0x01:
		case 0x02:
			loop_next = idx;
			loop_start_off = off;
			objects = 0;
			cur_valid = 0;
			break;
		case 0x03:
			if (cur_valid) {
				commit_obj(cur, objs, mask, &seen);
				memset(&cur, 0, sizeof(cur));
				cur_valid = 0;
			}
			objects++;
			if (objects >= 16 || off <= loop_start_off || off > rep_bits) {
				goto done;
			}
			if ((have_num && objects < num_active) || (!have_num && off < rep_bits)) {
				loop_start_off = off;
				idx = loop_next;
			}
			break;
		case 0x04:
			off = (off + 7) & ~7u;
			break;
		default: {
			if (idx >= rep_cfg_len) {
				goto done;
			}
			unsigned bits = rep_cfg[idx++];
			if (off + bits > rep_bits) {
				goto done;
			}
			unsigned v = getbits(rep, rep_bits, off, bits);
			switch (code) {
			case 0x18: num_active = v; have_num = 1; break;
			case 0x06: cur.id = v; cur_valid = 1; break;
			case 0x07: cur.cls = v; break;
			case 0x08: cur.x = v; break;
			case 0x09: cur.y = v; break;
			default: break;
			}
			off += bits;
			break;
		}
		}
	}
done:
	if (cur_valid) {
		commit_obj(cur, objs, mask, &seen);
	}
	for (unsigned i = 0; i < 10; i++) {
		if (*mask & (1u << i)) {
			if (objs[i].x > fw_max_x) {
				objs[i].x = fw_max_x;
			}
			if (objs[i].y > fw_max_y) {
				objs[i].y = fw_max_y;
			}
		}
	}
	return 0;
}

static struct s39_obj last[10];
static unsigned active;
static volatile bool s39_leaving;
static volatile bool s39_busy;

static void
release_all(void)
{
	for (unsigned i = 0; i < 10; i++) {
		if (active & (1u << i)) {
			hakios_touch_post(HAKIOS_TOUCH_UP, i,
			    (uint32_t)last[i].x * 65535 / (fw_max_x ? fw_max_x : 1),
			    (uint32_t)last[i].y * 65535 / (fw_max_y ? fw_max_y : 1));
		}
	}
	active = 0;
}

static int
s39_bringup(struct s39_hw *h)
{
	int rc;
	rc = s39_command(h, 0x2d, 0, 0); /* CMD_EXIT_DEEP_SLEEP */
	if (rc != 1) {
		printf("s3910: exit deep sleep rc=%d\n", rc);
	}
	(void)s39_command(h, 0x27, 0, 0); /* CMD_REZERO */
	rc = s39_command(h, 0x20, 0, 0);  /* GET_APP_INFO */
	if (rc != 1 || h->length < 38) {
		return -1;
	}
	if (!fw_max_x) {
		fw_max_x = s39_le16(h->data + 32);
		fw_max_y = s39_le16(h->data + 34);
		hakios_say("s3910: app status=%#x max=%u,%u objs=%u cfgid=%.16s\n",
		    s39_le16(h->data + 2), fw_max_x, fw_max_y, s39_le16(h->data + 36), (const char *)h->data + 16);
	}
	if (!fw_max_x || !fw_max_y) {
		return -3;
	}
	rc = s39_command(h, 0x25, 0, 0); /* GET_TOUCH_REPORT_CONFIG */
	if (rc == 1 && h->length && h->length <= S39_MAX_CFG && !rep_cfg_len) {
		rep_cfg_len = h->length;
		memcpy(rep_cfg, h->data, rep_cfg_len);
		hakios_say("s3910: report config kept (%u bytes)\n", rep_cfg_len);
	}
	if (!rep_cfg_len) {
		return -4;
	}
	{ uint8_t q[3] = { 0x01, 1, 0 }; (void)s39_command(h, 0x24, q, 3); }
	{ uint8_t q[3] = { 0xd4, 0, 0 }; (void)s39_command(h, 0x24, q, 3); }
	{ uint8_t q[3] = { 0xfe, 0, 0 }; (void)s39_command(h, 0x24, q, 3); }
	{ uint8_t q[1] = { 0x11 }; rc = s39_command(h, 0x05, q, 1); }
	if (rc != 1) {
		return -2;
	}
	{ uint8_t q[3] = { 0xf2, 150, 0 }; (void)s39_command(h, 0x24, q, 3); }
	{ uint8_t q[3] = { 0xf5, 150, 0 }; (void)s39_command(h, 0x24, q, 3); }
	return 0;
}

static void
s39_stall_diag(struct s39_hw *h)
{
	int rc = s39_command(h, 0x20, 0, 0);
	unsigned st = (rc == 1 && h->length >= 4) ? s39_le16(h->data + 2) : 0xdead;
	printf("s3910: stall diag: app status=%#x", st);
	static const uint8_t ids[] = { 0xf2, 0xf5, 0x11, 0x01, 0xd4 };
	for (unsigned i = 0; i < sizeof(ids); i++) {
		rc = s39_command(h, 0x23, &ids[i], 1);
		printf(" dc%02x=", ids[i]);
		if (rc == 1 && h->length >= 2) {
			printf("%u", s39_le16(h->data));
		} else {
			printf("?");
		}
	}
	printf("\n");
}

static void
s39_recover(struct s39_hw *h)
{
	hakios_say("s3910: stream stalled -- recovering\n");
	s39_stall_diag(h);
	release_all();
	s39_bus_init(h);
	s39_reset(h);
	{
		uint8_t bare[4];
		uint8_t magic[1] = { 0x07 };
		s39_spi(h, magic, 0, 1);
		s39_delay(100);
		s39_spi(h, 0, bare, 4);
		printf("s3910: detect bare: %02x %02x %02x %02x\n", bare[0], bare[1], bare[2], bare[3]);
		unsigned n = bare[2] | (unsigned)bare[3] << 8;
		if (bare[0] == 0xa5 && n >= 24 && n <= 200) {
			s39_spi(h, 0, h->data, n + 3);
			for (unsigned i = 0; i < n; i++) {
				h->data[i] = h->data[i + 2];
			}
			h->length = n;
		}
	}
	if (s39_bringup(h)) {
		hakios_say("s3910: recovery bringup FAILED\n");
	}
}

static void
s3910_thread(__unused void *arg, __unused wait_result_t wait)
{
	struct s39_hw *h = &hw;
	int rc = -1;
	unsigned reports = 0, bad = 0, errors = 0, delta_frames = 0;

	h->gpio = ml_io_map(S39_TLMM_PA, 0x100000);
	h->rsc = ml_io_map(S39_RSC_PA, 0x10000);
	h->db = ml_io_map_wcomb(S39_DB_PA, 0x20000);
	h->spmi_core = ml_io_map(S39_SPMI_CORE_PA, 0x4000);
	h->spmi_cnfg = ml_io_map(S39_SPMI_CNFG_PA, 0x4000);
	h->spmi_obs = ml_io_map(S39_SPMI_OBS_PA, 0x10000);
	h->spmi_chn = ml_io_map(S39_SPMI_CHN_PA, S39_SPMI_CHN_SZ);
	if (!h->gpio || !h->rsc || !h->db || !h->spmi_core || !h->spmi_cnfg || !h->spmi_obs || !h->spmi_chn) {
		goto failed;
	}

	rc = s39_power(h);
	hakios_say("s3910: power rc=%d RSC=%#x ldob4=%#x slot=%u status=%#x\n",
	    rc, h->rsc_id, h->regulator, h->slot, h->last_status);
	if (rc) {
		goto failed;
	}

	s39_bus_init(h);
	s39_reset(h);
	{
		uint8_t bare[4];
		uint8_t magic[1] = { 0x07 };
		s39_spi(h, magic, 0, 1);
		s39_delay(100);
		s39_spi(h, 0, bare, 4);
		printf("s3910: detect bare: %02x %02x %02x %02x\n", bare[0], bare[1], bare[2], bare[3]);
		unsigned n = bare[2] | (unsigned)bare[3] << 8;
		if (bare[0] != 0xa5 || n < 24 || n > 200) {
			rc = -52;
			goto failed;
		}
		s39_spi(h, 0, h->data, n + 3);
		if (h->data[0] != 0xa5 || h->data[1] != 3 || h->data[n + 2] != 0x5a) {
			rc = -53;
			goto failed;
		}
		for (unsigned i = 0; i < n; i++) {
			h->data[i] = h->data[i + 2];
		}
		h->length = n;
		rc = bare[1];
	}
	printf("s3910: boot msg rc=%d len=%u data=%02x %02x %c%c%c%c%c\n",
	    rc, h->length, h->data[0], h->data[1],
	    h->data[2], h->data[3], h->data[4], h->data[5], h->data[6]);
	if (rc != 0x10 || h->data[0] != 1 || h->data[1] != 1 || memcmp(h->data + 2, "S3910", 5)) {
		goto failed;
	}

	if (s39_bringup(h)) {
		rc = -60;
		goto failed;
	}

	uint64_t last_report_us = now_us(), recover_until_us = 0;
	unsigned irq_zero_empty = 0;
	for (unsigned tick = 0; !__atomic_load_n(&s39_leaving, __ATOMIC_SEQ_CST); tick++) {
		uint64_t t_now = now_us();
		if (active && t_now >= recover_until_us && (t_now - last_report_us) > 500000ULL) {
			recover_until_us = t_now + 2000000ULL;
			s39_recover(h);
			last_report_us = now_us();
			irq_zero_empty = 0;
		}
		if (!s39_get(h, 162) || tick % 20 == 0) {
			__atomic_store_n(&s39_busy, true, __ATOMIC_SEQ_CST);
			if (__atomic_load_n(&s39_leaving, __ATOMIC_SEQ_CST)) {
				__atomic_store_n(&s39_busy, false, __ATOMIC_SEQ_CST);
				break;
			}
			bool irq_low = !s39_get(h, 162);
			rc = s39_read(h);
			while (1) {
				if (rc < 0) {
					if (++errors >= 20) {
						errors = 0;
						recover_until_us = now_us() + 2000000ULL;
						s39_recover(h);
						last_report_us = now_us();
						irq_zero_empty = 0;
						rc = 0;
						continue;
					}
					bad++;
				} else {
					errors = 0;
					if (rc == 0x11) {
						struct s39_obj point[10];
						unsigned mask = 0;
						if (fw_max_x == 0 || fw_max_y == 0 ||
						    s39_decode_frame(h->data, h->length, point, &mask)) {
							bad++;
							release_all();
						} else {
							irq_zero_empty = 0;
							for (unsigned i = 0; i < 10; i++) {
								if (mask & (1u << i)) {
									unsigned nx = (uint32_t)point[i].x * 65535 / fw_max_x;
									unsigned ny = (uint32_t)point[i].y * 65535 / fw_max_y;
									hakios_touch_post(active & (1u << i) ? HAKIOS_TOUCH_MOVE : HAKIOS_TOUCH_DOWN, i, nx, ny);
									last[i] = point[i];
								} else if (active & (1u << i)) {
									hakios_touch_post(HAKIOS_TOUCH_UP, i,
									    (uint32_t)last[i].x * 65535 / fw_max_x,
									    (uint32_t)last[i].y * 65535 / fw_max_y);
								}
							}
							active = mask;
							reports++;
							last_report_us = now_us();
							if (reports <= 20) {
								printf("s3910: report=%u active=%#x\n", reports, active);
							}
						}
					} else if (rc == 0x10) {
						release_all();
						s39_recover(h);
						last_report_us = now_us();
						irq_zero_empty = 0;
					} else if (rc == 0) {
						if (irq_low) {
							if (++irq_zero_empty >= 25 && now_us() >= recover_until_us) {
								irq_zero_empty = 0;
								recover_until_us = now_us() + 2000000ULL;
								s39_recover(h);
								last_report_us = now_us();
							}
						} else {
							irq_zero_empty = 0;
						}
					} else if (rc == 0x12) {
						delta_frames++;
						int n = (int)h->length / 2;
						static unsigned shown;
						if (shown++ % 200 == 0) {
							int tv[5] = { 0 }, ti[5] = { 0 };
							for (int i = 0; i < n; i++) {
								int v = (int)(int16_t)s39_le16(h->data + 2 * i);
								unsigned a = (unsigned)(v < 0 ? -v : v);
								for (int k = 0; k < 5; k++) {
									unsigned ak = (unsigned)(tv[k] < 0 ? -tv[k] : tv[k]);
									if (a > ak) {
										for (int m = 4; m > k; m--) {
											tv[m] = tv[m - 1];
											ti[m] = ti[m - 1];
										}
										tv[k] = v;
										ti[k] = i;
										break;
									}
								}
							}
							printf("s3910: D f=%u top: %d@%d %d@%d %d@%d %d@%d %d@%d\n",
							    delta_frames, tv[0], ti[0], tv[1], ti[1], tv[2], ti[2], tv[3], ti[3], tv[4], ti[4]);
						}
					}
				}
				if (rc != 0x23) {
					break;
				}
				rc = s39_read(h);
			}
			__atomic_store_n(&s39_busy, false, __ATOMIC_SEQ_CST);
		} else {
			irq_zero_empty = 0;
		}
		if (tick % 2000 == 0) {
			printf("s3910: t=%u.%03us reports=%u bad=%u active=%#x irq=%u\n",
			    tick / 1000, tick % 1000, reports, bad, active, s39_get(h, 162));
		}
		s39_delay(1000);
	}
failed:
	release_all();
	if (h->gpio != 0) {
		s39_set(h, 161, 0);
	}
	if (h->spmi_chn != 0 && s39_avdd_apid >= 0) {
		(void)s39_chwn(h, s39_avdd_apid, 0, 0x46, 0x00);
	}
	hakios_say("s3910: stopped rc=%d header=%02x %02x %02x %02x\n", rc,
	    h->header[0], h->header[1], h->header[2], h->header[3]);
	thread_terminate(current_thread());
}

void
hakios_synaptics_quiesce(void)
{
	__atomic_store_n(&s39_leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 50 && __atomic_load_n(&s39_busy, __ATOMIC_SEQ_CST); i++) {
		delay(1000);
	}
	if (hw.gpio != 0) {
		s39_set(&hw, 161, 0);
	}
}

void
hakios_synaptics_init(void)
{
	int32_t enabled = 0;
	thread_t thread;

	/* boot-arg touchscreen=1: start the Synaptics S3910 touch driver on dodge */
	if ((!PE_parse_boot_argn("touchscreen", &enabled, sizeof(enabled)) || enabled != 1) &&
	    (!PE_parse_boot_argn("synaptics", &enabled, sizeof(enabled)) || enabled != 1)) {
		return;
	}
	hakios_say("synaptics: S3910 dodge preserve-mode\n");
	if (kernel_thread_start(s3910_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
