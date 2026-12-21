/*
 * SM8845 CPU performance over SCMI.
 * Transport adapted from hakios-sm8845 (805567b), macan power driver.
 * The firmware owns the clocks and its own (LMh) limits; it clamps every level asked for to them.
 *
 *   scmi_perf=1   the levels and limits are logged, nothing changed (thermal=2 is given no domain)
 *   scmi_perf=2   each domain is also asked for its highest level (the UI is drawn by the CPUs);
 *                 the level it was found at stays the floor that thermal=2 holds it back to
 *   scmi_perf=3   dynamic 50 ms governor (scmi_perf_gov.inc): floor 0, touch boost, battery/thermal caps
 *   scmi_perf_mhz=N  optional ceiling in MHz for scmi_perf=2/3 (0: unlimited, full SCMI level table)
 *
 * Each domain's attributes (PERFORMANCE_DOMAIN_ATTRIBUTES) are logged: whether this agent may set its
 * level and its limits, whether it has fast channels, its sustained frequency.
 *
 * board/thermal.c uses hakios_scmi_perf_domain() and hakios_scmi_perf_set() when the SoC has no EPSS.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>

#include "kernel.h"
#include "cache.h"
#include "board.h"
#include "log.h"
#include <sys/systm.h>

#define SCMI_SHMEM_SIZE 0x200UL
#define SCMI_MAILBOX_SIZE 0x1000UL
#define SCMI_WORDS        ((SCMI_SHMEM_SIZE - 0x1c) / 4)
#define SCMI_PERF               0x13
#define SCMI_VERSION            0x0
#define SCMI_ATTRIBUTES         0x1
#define SCMI_PERF_DOMAIN_ATTRIBUTES 0x3
#define SCMI_PERF_DESCRIBE_LEVELS 0x4
#define SCMI_PERF_LIMITS_GET    0x6
#define SCMI_PERF_LEVEL_SET     0x7
#define SCMI_PERF_LEVEL_GET     0x8
#define SCMI_DOMAINS_MAX  4
#define SCMI_MAX_LEVELS   32

static vm_offset_t scmi_shmem, scmi_mailbox;
static uint32_t scmi_token, scmi_doorbell;
static unsigned scmi_domains;                   /* domains with their level table and boot level known */
static unsigned scmi_handed;                    /* of those, the ones thermal=2 may set: scmi_perf=2's, once raised */
static unsigned scmi_level_count[SCMI_DOMAINS_MAX];
static uint32_t scmi_level_key[SCMI_DOMAINS_MAX][SCMI_MAX_LEVELS];
static uint32_t scmi_level_khz[SCMI_DOMAINS_MAX][SCMI_MAX_LEVELS];
static uint32_t scmi_found[SCMI_DOMAINS_MAX], scmi_top[SCMI_DOMAINS_MAX], scmi_now[SCMI_DOMAINS_MAX];
static uint32_t scmi_floor[SCMI_DOMAINS_MAX];   /* index into scmi_level_key/khz: boot level (or higher floor) */
static uint32_t scmi_desc_out[SCMI_WORDS];
static LCK_GRP_DECLARE(scmi_lock_group, "hakios-scmi-perf");
static LCK_MTX_DECLARE(scmi_lock, &scmi_lock_group);   /* one message on the channel at a time */

static volatile uint32_t *
scmi_word(unsigned offset)
{
	return (volatile uint32_t *)(scmi_shmem + offset);
}

static void
scmi_ring(void)
{
	hakios_barrier();
	*(volatile uint32_t *)(scmi_mailbox + scmi_doorbell) = 1;
	hakios_barrier();
}

/*
 * One SCMI message of the performance protocol. Returns the SCMI status (0: success), or -100 and
 * below when the channel did not answer; `out` gets the answer's words after the status. -100: nothing
 * was sent (the channel was not free); -101 and below: sent, and the answer not there or not readable.
 */
static int
scmi_query(uint32_t message, const uint32_t *in, unsigned nin, uint32_t *out, unsigned nout, unsigned *nanswer)
{
	uint32_t header, length;
	unsigned i, words;

	for (i = 0; i < 1000 && !(*scmi_word(0x4) & 1); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (nin > SCMI_WORDS || !(*scmi_word(0x4) & 1)) {
		return -100;
	}
	header = ((++scmi_token & 0x3ff) << 18) | (SCMI_PERF << 10) | message;
	*scmi_word(0x10) = 0;
	*scmi_word(0x14) = 4 + 4 * nin;
	*scmi_word(0x18) = header;
	for (i = 0; i < nin; i++) {
		*scmi_word(0x1c + 4 * i) = in[i];
	}
	hakios_barrier();
	*scmi_word(0x4) = 0;
	scmi_ring();
	for (i = 0; i < 5000 && !(*scmi_word(0x4) & 1); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (!(*scmi_word(0x4) & 1)) {
		return -101;
	}
	if (*scmi_word(0x4) & 2) {
		return -102;
	}
	if (*scmi_word(0x18) != header) {
		return -103;
	}
	length = *scmi_word(0x14);
	if (length < 8 || length > SCMI_SHMEM_SIZE - 0x18 || (length & 3)) {
		return -104;
	}
	words = (length - 8) / 4;
	for (i = 0; i < nout && i < words; i++) {
		out[i] = *scmi_word(0x20 + 4 * i);
	}
	if (nanswer != NULL) {
		*nanswer = words;
	}
	return (int)*scmi_word(0x1c);
}

void hakios_scmi_perf_init(void);
int hakios_scmi_perf_domain(unsigned domain, uint32_t *found, uint32_t *top);
int hakios_scmi_perf_set(unsigned domain, uint32_t level);
bool hakios_scmi_perf_is_governed(void);
void hakios_scmi_perf_set_thermal_cap(unsigned domain, uint32_t max_level);
void hakios_scmi_perf_touch(uint64_t prev, uint64_t now);
static int scmi_set(unsigned domain, uint32_t level);

static bool gov_stopping;

#include "scmi_perf_qos.inc"
#include "scmi_perf_gov.inc"

void
hakios_scmi_perf_init(void)
{
	const struct hakios_board *board = hakios_board();
	uint32_t version, attributes, enabled = 0, cap_mhz = 0;
	unsigned words;

	if (!hakios_board_has(HAKIOS_HAS_CPUFREQ_SCMI) ||
	    !PE_parse_boot_argn("scmi_perf", &enabled, sizeof(enabled)) || enabled < 1 || enabled > 3) {
		return;
	}
	PE_parse_boot_argn("scmi_perf_mhz", &cap_mhz, sizeof(cap_mhz));
	scmi_doorbell = board->scmi_perf.doorbell;
	if (!board->scmi_perf.shmem || !board->scmi_perf.mailbox ||
	    scmi_doorbell > SCMI_MAILBOX_SIZE - sizeof(uint32_t) || (scmi_doorbell & 3)) {
		hakios_say("scmi-perf: invalid channel description\n");
		return;
	}
	scmi_shmem = ml_io_map(board->scmi_perf.shmem, SCMI_SHMEM_SIZE);
	scmi_mailbox = ml_io_map(board->scmi_perf.mailbox, SCMI_MAILBOX_SIZE);
	if (!scmi_shmem || !scmi_mailbox) {
		hakios_say("scmi-perf: cannot map SCMI channel\n");
		return;
	}
	if (scmi_query(SCMI_VERSION, NULL, 0, &version, 1, &words) != 0 || words < 1 ||
	    scmi_query(SCMI_ATTRIBUTES, NULL, 0, &attributes, 1, &words) != 0 || words < 1) {
		hakios_say("scmi-perf: SCMI performance protocol unavailable\n");
		return;
	}

	uint32_t domains = MIN(attributes & 0xffff, SCMI_DOMAINS_MAX);
	uint32_t entry = version >= 0x40000 ? 5 : 3;    /* words per level: SCMI 4.0 adds frequency (kHz) and index */
	uint32_t ceiling_khz = cap_mhz * 1000;
	hakios_say("scmi-perf: SCMI performance %u.%u, %u domains (entry %u words, cap %u MHz)\n",
	    version >> 16, version & 0xffff, domains, entry, cap_mhz);
	for (uint32_t domain = 0; domain < domains; domain++) {
		uint32_t level = 0, limits[2] = { 0, 0 }, attr[4];
		uint32_t count = 0, boot_idx = 0, top_idx = 0;
		bool have_level, have_limits, have_boot = false, indexed = false;
		int lim_status;

		/* what this agent may do with the domain, as the firmware says (PERFORMANCE_DOMAIN_ATTRIBUTES) */
		if (scmi_query(SCMI_PERF_DOMAIN_ATTRIBUTES, &domain, 1, attr, 4, &words) == 0 && words >= 1) {
			hakios_say("scmi-perf: domain %u attributes %#x: set limits %u, set level %u, fast channels %u, "
			    "level indexing %u, sustained %u kHz at level %u\n", domain, attr[0], attr[0] >> 31, (attr[0] >> 30) & 1,
			    (attr[0] >> 27) & 1, (attr[0] >> 25) & 1, words >= 4 ? attr[2] : 0, words >= 4 ? attr[3] : 0);
			indexed = (entry == 5) && ((attr[0] >> 25) & 1);
		}

		for (uint32_t start = 0; count < SCMI_MAX_LEVELS;) {
			uint32_t in[2] = { domain, start }, returned, remaining;
			int st = scmi_query(SCMI_PERF_DESCRIBE_LEVELS, in, 2, scmi_desc_out, SCMI_WORDS - 1, &words);

			if (st != 0 || words < 1) {
				if (start == 0) {
					hakios_say("scmi-perf: domain %u describe levels failed (status %d, words %u)\n",
					    domain, st, words);
				}
				break;
			}
			returned = scmi_desc_out[0] & 0xfff;
			remaining = scmi_desc_out[0] >> 16;
			if (returned == 0 || 1 + returned * entry > words) {
				break;
			}
			for (uint32_t i = 0; i < returned && count < SCMI_MAX_LEVELS; i++) {
				const uint32_t *e = &scmi_desc_out[1 + i * entry];
				uint32_t key = indexed ? e[4] : e[0];
				uint32_t khz = (entry == 5 && e[3] != 0) ? e[3] : e[0];
				uint32_t j = count++;

				for (; j > 0 && scmi_level_khz[domain][j - 1] > khz; j--) {
					scmi_level_khz[domain][j] = scmi_level_khz[domain][j - 1];
					scmi_level_key[domain][j] = scmi_level_key[domain][j - 1];
				}
				scmi_level_khz[domain][j] = khz;
				scmi_level_key[domain][j] = key;
			}
			start += returned;
			if (remaining == 0) {
				break;
			}
		}

		have_level = scmi_query(SCMI_PERF_LEVEL_GET, &domain, 1, &level, 1, &words) == 0 && words >= 1;
		if (have_level) {
			for (uint32_t i = 0; i < count; i++) {
				if (scmi_level_key[domain][i] == level) {
					boot_idx = i;
					have_boot = true;
					break;
				}
			}
			hakios_say("scmi-perf: domain %u current level %u (%u kHz)\n", domain, level,
			    have_boot ? scmi_level_khz[domain][boot_idx] : 0);
		}
		lim_status = scmi_query(SCMI_PERF_LIMITS_GET, &domain, 1, limits, 2, &words);
		have_limits = lim_status == 0 && words >= 2;
		if (have_limits) {
			hakios_say("scmi-perf: domain %u limits %u..%u\n", domain, limits[1], limits[0]);
		} else {
			hakios_say("scmi-perf: domain %u limits unavailable (status %d, words %u)\n",
			    domain, lim_status, words);
		}
		if (count > 0) {
			for (uint32_t i = 0; i < count; i++) {
				if (ceiling_khz == 0 || scmi_level_khz[domain][i] <= ceiling_khz) {
					top_idx = i;
				}
			}
			if (have_boot && top_idx < boot_idx) {
				top_idx = boot_idx;
			}
			hakios_say("scmi-perf: domain %u described %u levels: min %u kHz (key %u), max %u kHz (key %u), "
			    "cap %u kHz (idx %u, key %u)\n", domain, count,
			    scmi_level_khz[domain][0], scmi_level_key[domain][0],
			    scmi_level_khz[domain][count - 1], scmi_level_key[domain][count - 1],
			    scmi_level_khz[domain][top_idx], top_idx, scmi_level_key[domain][top_idx]);
		}
		/* only a prefix of domains with a described table and known boot level is handed on */
		if (count == 0 || !have_level || !have_boot || domain != scmi_domains) {
			continue;
		}
		scmi_level_count[domain] = count;
		scmi_found[domain] = scmi_now[domain] = boot_idx;
		scmi_top[domain] = top_idx;
		scmi_floor[domain] = boot_idx;
		scmi_domains++;
	}
	if (enabled == 2) {
		for (unsigned domain = 0; domain < scmi_domains; domain++) {
			int status = scmi_set(domain, scmi_top[domain]);
			uint32_t level = 0;

			lck_mtx_lock(&scmi_lock);
			if (scmi_query(SCMI_PERF_LEVEL_GET, &domain, 1, &level, 1, &words) != 0 || words < 1) {
				level = UINT32_MAX;
			}
			lck_mtx_unlock(&scmi_lock);
			hakios_say("scmi-perf: domain %u asked for idx %u (key %u, %u kHz): status %d, now key %d\n",
			    domain, scmi_top[domain], scmi_level_key[domain][scmi_top[domain]],
			    scmi_level_khz[domain][scmi_top[domain]], status, (int)level);
			/*
			 * Not raised (or not known to be): thermal=2 starts from the top, and its first step down would ask for
			 * the top less one -- above where the domain is, while the phone is hot. Its top is the level found, so
			 * it is never moved; one the firmware took without an answer is put back at the run's end.
			 */
			if (status != 0) {
				scmi_top[domain] = scmi_found[domain];
			}
		}
		scmi_handed = scmi_domains;
	} else if (enabled == 3) {
		for (unsigned domain = 0; domain < scmi_domains; domain++) {
			scmi_floor[domain] = 0;
		}
		scmi_handed = scmi_domains;
		gov_start();
	}
}

/*
 * At the run's end (osfmk/arm64/loader_return.c; the other processors stopped, interrupts off): each domain asked back to
 * the level it was found at. The loader runs a next kernel without a reset: one left at the top finds it there, takes it for
 * where the firmware left it, and thermal=2 has nothing to hold back from it. No lock is taken -- nobody else runs -- and the
 * channel's waits are bounded (scmi_query()).
 */
void
hakios_scmi_perf_quiesce(void)
{
	unsigned domain, i;

	__atomic_store_n(&gov_stopping, true, __ATOMIC_RELEASE);
	for (domain = 0; domain < scmi_domains && scmi_now[domain] == scmi_found[domain]; domain++) {
	}
	if (domain == scmi_domains) {
		return;
	}
	/*
	 * A core stopped in scmi_query() after the channel's free bit was cleared and before the doorbell was rung leaves a
	 * message the firmware was never told of, and the channel busy for good: every level below would be given up on.
	 * The lock held by nobody who will run again says a message is under way; once the firmware has had as long as it
	 * is given to answer one, the doorbell is rung for it, once, and the answer waited for as long again.
	 */
	if (!(*scmi_word(0x4) & 1)) {
		bool held = !lck_mtx_try_lock(&scmi_lock);

		if (!held) {
			lck_mtx_unlock(&scmi_lock);
		}
		for (i = 0; held && i < 5000 && !(*scmi_word(0x4) & 1); i++) {
			delay_for_interval(10, NSEC_PER_USEC);
		}
		if (held && !(*scmi_word(0x4) & 1)) {
			hakios_say("scmi-perf: at the run's end: the channel busy with a message never rung for: rung\n");
			scmi_ring();
			for (i = 0; i < 5000 && !(*scmi_word(0x4) & 1); i++) {
				delay_for_interval(10, NSEC_PER_USEC);
			}
		}
	}
	for (domain = 0; domain < scmi_domains; domain++) {
		uint32_t key = scmi_level_key[domain][scmi_found[domain]];
		uint32_t in[2] = { domain, key };
		unsigned words;
		int status;

		if (scmi_now[domain] == scmi_found[domain]) {
			continue;
		}
		status = scmi_query(SCMI_PERF_LEVEL_SET, in, 2, NULL, 0, &words);
		if (status == 0) {
			scmi_now[domain] = scmi_found[domain];
		}
		hakios_say("scmi-perf: at the run's end: domain %u back at idx %u (key %u, %u kHz): status %d\n",
		    domain, scmi_found[domain], key, scmi_level_khz[domain][scmi_found[domain]], status);
	}
}

/* A domain's levels for the thermal limiter: 0 when there is no such domain, or none it may set (scmi_perf=1). */
int
hakios_scmi_perf_domain(unsigned domain, uint32_t *found, uint32_t *top)
{
	if (domain >= scmi_handed) {
		return 0;
	}
	*found = scmi_found[domain];
	*top = scmi_top[domain];
	return 1;
}

/* Ask for a level of a domain handed on to thermal (clamped to its floor and its top); the SCMI status, 0: done. */
int
hakios_scmi_perf_set(unsigned domain, uint32_t level)
{
	if (domain >= scmi_handed) {
		return -1;
	}
	return scmi_set(domain, level);
}

static int
scmi_set(unsigned domain, uint32_t level)
{
	uint32_t in[2], was;
	unsigned words;
	int status;

	/* (the top wins over a floor above it: a domain not raised has the level found for its top) */
	if (scmi_level_count[domain] == 0) {
		return -1;
	}
	level = MIN(MAX(level, scmi_floor[domain]), scmi_top[domain]);
	in[0] = domain;
	in[1] = scmi_level_key[domain][level];
	lck_mtx_lock(&scmi_lock);
	was = scmi_now[domain];
	/*
	 * (not known from before the doorbell is rung until the answer is read: a core stopped in between -- the way back to
	 * the loader -- leaves the quiesce to put the domain back whatever it is, not take it for the level it was)
	 */
	scmi_now[domain] = UINT32_MAX;
	status = scmi_query(SCMI_PERF_LEVEL_SET, in, 2, NULL, 0, &words);
	if (status == 0) {
		scmi_now[domain] = level;
	} else if (status >= -100) {
		/* (nothing sent, or refused by the firmware: where it was) */
		scmi_now[domain] = was;
	}
	/* (-101 and below: the doorbell was rung and no answer can be read: the firmware may have taken the level, unknown) */
	lck_mtx_unlock(&scmi_lock);
	return status;
}
