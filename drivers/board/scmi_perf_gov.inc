/*
 * Dynamic SCMI CPU performance governor (scmi_perf=3), included by scmi_perf.c.
 *
 *   - 50 ms tick reading per-core ml_cpu_idle_time() mapped to SCMI domains via MPIDR cluster affinity.
 *   - Busiest core in each domain drives target frequency for 80% busy (BUSY_TARGET = 800),
 *     with stock dodge WALT hispeed jump at >= 90% busy (d0 >= 1344 MHz, d1 >= 1689.6 MHz).
 *   - Edge-only touch boost wake via hakios_scmi_perf_touch() (550 ms window, target <= 2500 MHz).
 *   - Per-domain progressive thermal loop using shared hakios_tsens_hottest_group() with monotonic timers:
 *       >= 95.0 C or !valid -> floor; >= 90.0 C (50 ms/step down); >= 82.0 C shed above boost;
 *       d0: 80.0..86.0 C proportional envelope clamp, < 86.0 C -> boost (100 ms), < 84.0 C -> env_cap (200 ms);
 *       d1: 74.0..82.0 C proportional envelope clamp, < 82.0 C -> boost (100 ms), < 80.0 C -> env_cap (200 ms).
 *       d0 may jump directly above boost when valid && t < 80.0 C; d1 keeps the +2 step/tick rise cap.
 *   - Battery temperature guard via hakios_battery_temperature():
 *       >= 42 C (clear < 40 C) -> cap to boost level;
 *       >= 45 C (clear < 43 C) -> cap to floor (level 0).
 *   - Immediate scale-up / cap-down; 200 ms debounce on non-thermal scale-down.
 *   - Stops cleanly when gov_stopping is set by hakios_scmi_perf_quiesce().
 */

#include <kern/sched_prim.h>
#include <kern/thread.h>

#include "tsens.h"

extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);
extern int hakios_battery_temperature(void);
extern void adreno8_speed_idle_tick(void);
extern uint64_t hakios_touch_last;

#define GOV_MAX_CPUS            16
#define GOV_TICK_MS             50
#define GOV_MIN_SPAN_MS         15
#define GOV_DOWN_MS             200
#define GOV_BOOST_MS            550
#define GOV_BOOST_MHZ           2500
#define GOV_BUSY_TARGET         800     /* thousandths */
#define GOV_HISPEED_BUSY        900     /* thousandths */
#define GOV_HISPEED_D0_KHZ      1344000
#define GOV_HISPEED_D1_KHZ      1689600
#define GOV_REPORT_MS           30000
#define GOV_BATT_WARM_C         42
#define GOV_BATT_WARM_CLEAR_C   40
#define GOV_BATT_HOT_C          45
#define GOV_BATT_HOT_CLEAR_C    43
#define GOV_DERATE_TENTHS       740
#define GOV_HOT_TENTHS          900
#define GOV_RELEASE_TENTHS      820
#define GOV_RELEASE_FULL_TENTHS 800
#define GOV_D0_DERATE_TENTHS       800
#define GOV_D0_RELEASE_TENTHS      860
#define GOV_D0_RELEASE_FULL_TENTHS 840
#define GOV_CUT_TENTHS          950
#define GOV_HOT_STEP_MS         50
#define GOV_RECOVER_FAST_MS     100
#define GOV_RECOVER_SLOW_MS     200
#define GOV_CUT_LOG_MS          2000
#define GOV_TENTHS_NONE         (-2730)

static bool gov_running;
static bool gov_ours[SCMI_DOMAINS_MAX];
static bool gov_refused[SCMI_DOMAINS_MAX];
static uint32_t gov_boost[SCMI_DOMAINS_MAX];
static uint32_t gov_hispeed[SCMI_DOMAINS_MAX];
static uint32_t gov_thermal_cap[SCMI_DOMAINS_MAX];
static uint64_t gov_hot_since[SCMI_DOMAINS_MAX];
static uint64_t gov_cool_since[SCMI_DOMAINS_MAX];
static int32_t gov_peak_t[SCMI_DOMAINS_MAX];
static int32_t gov_last_t[SCMI_DOMAINS_MAX];
static bool gov_last_valid[SCMI_DOMAINS_MAX];
static uint64_t gov_cut_log_at[SCMI_DOMAINS_MAX];
static uint64_t gov_low_since[SCMI_DOMAINS_MAX];
static uint64_t gov_at[SCMI_DOMAINS_MAX][SCMI_MAX_LEVELS];
static uint32_t gov_changes[SCMI_DOMAINS_MAX];
static uint32_t gov_bg_caps[SCMI_DOMAINS_MAX];
static uint64_t gov_boost_abs;
static uint64_t gov_min_span_abs;
static uint64_t gov_hot_step_abs;
static uint64_t gov_recover_fast_abs;
static uint64_t gov_recover_slow_abs;
static uint64_t gov_cut_log_abs;
static uint8_t gov_batt_state;          /* 0: normal, 1: >=42 C (boost cap), 2: >=45 C (floor cap) */
static int gov_poke;

static uint32_t
gov_batt_cap(unsigned domain)
{
	int batt_c = hakios_battery_temperature();
	uint8_t next = gov_batt_state;

	if (batt_c >= -40 && batt_c != -273) {
		if (batt_c >= GOV_BATT_HOT_C) {
			next = 2;
		} else if (batt_c >= GOV_BATT_WARM_C) {
			next = (gov_batt_state == 2 && batt_c >= GOV_BATT_HOT_CLEAR_C) ? 2 : 1;
		} else if (batt_c < GOV_BATT_WARM_CLEAR_C) {
			next = 0;
		} else if (gov_batt_state == 2 && batt_c < GOV_BATT_HOT_CLEAR_C) {
			next = 1;
		}
		if (next != gov_batt_state) {
			gov_batt_state = next;
			hakios_say("scmi-gov: battery %d C -> cap state %u\n", batt_c, next);
		}
	}
	if (gov_batt_state == 2) {
		return scmi_floor[domain];
	}
	if (gov_batt_state == 1) {
		return MIN(gov_boost[domain], scmi_top[domain]);
	}
	return scmi_top[domain];
}

static uint32_t
gov_update_thermal(unsigned d, uint64_t now)
{
	uint32_t cap = __atomic_load_n(&gov_thermal_cap[d], __ATOMIC_RELAXED);
	int32_t t = GOV_TENTHS_NONE;
	int32_t derate = (d == 0) ? GOV_D0_DERATE_TENTHS : GOV_DERATE_TENTHS;
	int32_t release = (d == 0) ? GOV_D0_RELEASE_TENTHS : GOV_RELEASE_TENTHS;
	int32_t release_full = (d == 0) ? GOV_D0_RELEASE_FULL_TENTHS : GOV_RELEASE_FULL_TENTHS;
	bool raw = false;
	bool valid = hakios_tsens_hottest_group(d, &t, &raw);

	gov_last_valid[d] = valid;
	gov_last_t[d] = valid ? t : GOV_TENTHS_NONE;

	if (!valid) {
		cap = scmi_floor[d];
		gov_hot_since[d] = 0;
		gov_cool_since[d] = 0;
		if (now - gov_cut_log_at[d] >= gov_cut_log_abs) {
			gov_cut_log_at[d] = now;
			hakios_say("scmi-gov: d%u tsens invalid -> cut cap %u (floor)\n", d, cap);
		}
	} else {
		if (t > gov_peak_t[d]) {
			gov_peak_t[d] = t;
		}
		if (t >= GOV_CUT_TENTHS) {
			cap = scmi_floor[d];
			gov_hot_since[d] = 0;
			gov_cool_since[d] = 0;
			if (now - gov_cut_log_at[d] >= gov_cut_log_abs) {
				gov_cut_log_at[d] = now;
				hakios_say("scmi-gov: d%u hot %d.%d C >= 95.0 C -> cut cap %u (floor)%s\n",
				    d, t / 10, t < 0 ? -(t % 10) : t % 10, cap, raw ? "" : " (cached)");
			}
		} else if (t >= GOV_HOT_TENTHS) {
			gov_cool_since[d] = 0;
			if (gov_hot_since[d] == 0) {
				gov_hot_since[d] = now;
			} else if (now - gov_hot_since[d] >= gov_hot_step_abs) {
				gov_hot_since[d] = now;
				if (cap > scmi_floor[d]) {
					cap--;
				}
			}
		} else {
			uint32_t env_cap = scmi_top[d];

			gov_hot_since[d] = 0;
			if (t >= derate) {
				if (t >= release) {
					env_cap = gov_boost[d];
				} else if (scmi_top[d] > gov_boost[d]) {
					env_cap = gov_boost[d] +
					    ((scmi_top[d] - gov_boost[d]) * (uint32_t)(release - t)) /
					    (uint32_t)(release - derate);
				}
				if (cap > env_cap) {
					cap = env_cap;
				}
			}
			if (t < release && cap < gov_boost[d]) {
				if (gov_cool_since[d] == 0) {
					gov_cool_since[d] = now;
				} else if (now - gov_cool_since[d] >= gov_recover_fast_abs) {
					gov_cool_since[d] = now;
					cap++;
				}
			} else if (t < release_full && cap < env_cap) {
				if (gov_cool_since[d] == 0) {
					gov_cool_since[d] = now;
				} else if (now - gov_cool_since[d] >= gov_recover_slow_abs) {
					gov_cool_since[d] = now;
					cap++;
				}
			} else if (t < release) {
				gov_cool_since[d] = 0;
			}
		}
	}
	cap = MIN(MAX(cap, scmi_floor[d]), scmi_top[d]);
	__atomic_store_n(&gov_thermal_cap[d], cap, __ATOMIC_RELEASE);
	return cap;
}

static void
gov_report(uint64_t span_abs)
{
	uint64_t span_ns = 0;

	absolutetime_to_nanoseconds(span_abs, &span_ns);
	if (span_ns == 0) {
		return;
	}
	for (unsigned d = 0; d < scmi_domains; d++) {
		char line[224];
		int at;

		if (!gov_ours[d] || scmi_level_count[d] == 0) {
			continue;
		}
		at = snprintf(line, sizeof(line), "scmi-gov: d%u %llus:", d, span_ns / NSEC_PER_SEC);
		for (uint32_t i = 0; i < scmi_level_count[d] && at < (int)sizeof(line) - 24; i++) {
			uint64_t ns = 0;
			uint64_t pct;

			absolutetime_to_nanoseconds(gov_at[d][i], &ns);
			gov_at[d][i] = 0;
			pct = ns * 100 / span_ns;
			if (pct != 0) {
				at += snprintf(line + at, sizeof(line) - (size_t)at, " %u:%llu%%",
				    scmi_level_khz[d][i] / 1000, pct);
			}
		}
		hakios_say("%s; %u chg%s cap %u t %d batt %u bgcap %u uiq %u\n", line,
		    gov_changes[d], gov_refused[d] ? " (refused)" : "",
		    __atomic_load_n(&gov_thermal_cap[d], __ATOMIC_RELAXED),
		    gov_peak_t[d], gov_batt_state,
		    gov_bg_caps[d], qos_take_ui_quanta(d));
		gov_changes[d] = 0;
		gov_bg_caps[d] = 0;
		gov_peak_t[d] = GOV_TENTHS_NONE;
	}
}

static void
gov_thread(__unused void *argument, __unused wait_result_t result)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t idle_before[GOV_MAX_CPUS] = { 0 };
	uint64_t then, report_since, down_abs = 0, report_abs = 0;

	nanoseconds_to_absolutetime((uint64_t)GOV_DOWN_MS * NSEC_PER_MSEC, &down_abs);
	nanoseconds_to_absolutetime((uint64_t)GOV_REPORT_MS * NSEC_PER_MSEC, &report_abs);

	then = report_since = mach_absolute_time();
	for (unsigned i = 0; i < topology->num_cpus && i < GOV_MAX_CPUS; i++) {
		ml_cpu_idle_time((int)i, &idle_before[i]);
	}

	while (!__atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE)) {
		uint32_t busy[SCMI_DOMAINS_MAX] = { 0 };
		uint64_t now, span, touched;
		bool short_span, touch_boost;

		assert_wait_timeout(&gov_poke, THREAD_UNINT, GOV_TICK_MS, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);
		if (__atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE)) {
			break;
		}
		now = mach_absolute_time();
		span = now - then;
		if (span == 0) {
			continue;
		}
		short_span = (span < gov_min_span_abs);
		if (!short_span) {
			for (unsigned i = 0; i < topology->num_cpus && i < GOV_MAX_CPUS; i++) {
				uint32_t d = (topology->cpus[i].phys_id >> 16) & 0xff;
				uint64_t idle = 0, idle_span;

				if (d >= scmi_domains || !ml_cpu_idle_time((int)i, &idle)) {
					continue;
				}
				idle_span = idle >= idle_before[i] ? MIN(idle - idle_before[i], span) : span;
				idle_before[i] = idle;
				busy[d] = MAX(busy[d], (uint32_t)((span - idle_span) * 1000 / span));
			}
		}
		touched = __atomic_load_n(&hakios_touch_last, __ATOMIC_RELAXED);
		touch_boost = touched != 0 && now >= touched && now - touched < gov_boost_abs;

		for (unsigned d = 0; d < scmi_domains; d++) {
			uint32_t cur, count, want, eff_cap, tcap, bcap, target_khz;
			bool ui_active;

			if (!gov_ours[d] || scmi_level_count[d] == 0) {
				continue;
			}
			cur = scmi_now[d];
			count = scmi_level_count[d];
			if (!short_span && cur < count) {
				gov_at[d][cur] += span;
			}
			if (gov_refused[d] || cur >= count) {
				continue;
			}
			if (short_span) {
				want = cur;
			} else {
				target_khz = (uint32_t)((uint64_t)scmi_level_khz[d][cur] * busy[d] / GOV_BUSY_TARGET);
				want = scmi_floor[d];
				while (want < scmi_top[d] && scmi_level_khz[d][want] < target_khz) {
					want++;
				}
				if (busy[d] >= GOV_HISPEED_BUSY && want < gov_hispeed[d]) {
					want = gov_hispeed[d];
				}
			}
			tcap = gov_update_thermal(d, now);
			bcap = gov_batt_cap(d);
			ui_active = touch_boost || qos_ui_expiry_recent(d, now);
			if (touch_boost && want < gov_boost[d]) {
				want = gov_boost[d];
			}
			if (!ui_active && want > gov_boost[d]) {
				want = gov_boost[d];
				gov_bg_caps[d]++;
			}
			if (want > gov_boost[d]) {
				bool d0_cool = (d == 0 && gov_last_valid[d] && gov_last_t[d] < GOV_D0_DERATE_TENTHS);

				if (!d0_cool) {
					uint32_t rise_cap = MAX(cur, gov_boost[d]) + 2;

					if (want > rise_cap) {
						want = rise_cap;
					}
				}
			}
			eff_cap = MIN(MIN(tcap, bcap), scmi_top[d]);
			eff_cap = MAX(eff_cap, scmi_floor[d]);
			want = MIN(want, eff_cap);

			if (short_span) {
				if (want > cur || eff_cap < cur) {
					gov_low_since[d] = 0;
				}
			} else if (want > cur || eff_cap < cur) {
				gov_low_since[d] = 0;
			} else if (want < cur) {
				if (gov_low_since[d] == 0) {
					gov_low_since[d] = now;
				}
				if (now - gov_low_since[d] < down_abs) {
					want = cur;
				}
			} else {
				gov_low_since[d] = 0;
			}
			if (want != cur && !__atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE)) {
				int status = scmi_set(d, want);

				if (status == 0) {
					gov_changes[d]++;
					gov_low_since[d] = 0;
				} else if (status >= -100) {
					gov_refused[d] = true;
					hakios_say("scmi-gov: d%u level %u kHz refused (status %d); stopped\n",
					    d, scmi_level_khz[d][want], status);
				}
			}
		}
		if (!__atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE)) {
			adreno8_speed_idle_tick();
		}
		if (!short_span) {
			then = now;
			if (now - report_since >= report_abs) {
				gov_report(now - report_since);
				report_since = now;
			}
		}
	}
}

static void
gov_start(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	thread_t thread;
	bool any = false;

	nanoseconds_to_absolutetime((uint64_t)GOV_BOOST_MS * NSEC_PER_MSEC, &gov_boost_abs);
	nanoseconds_to_absolutetime((uint64_t)GOV_MIN_SPAN_MS * NSEC_PER_MSEC, &gov_min_span_abs);
	nanoseconds_to_absolutetime((uint64_t)GOV_HOT_STEP_MS * NSEC_PER_MSEC, &gov_hot_step_abs);
	nanoseconds_to_absolutetime((uint64_t)GOV_RECOVER_FAST_MS * NSEC_PER_MSEC, &gov_recover_fast_abs);
	nanoseconds_to_absolutetime((uint64_t)GOV_RECOVER_SLOW_MS * NSEC_PER_MSEC, &gov_recover_slow_abs);
	nanoseconds_to_absolutetime((uint64_t)GOV_CUT_LOG_MS * NSEC_PER_MSEC, &gov_cut_log_abs);

	for (unsigned i = 0; i < topology->num_cpus && i < GOV_MAX_CPUS; i++) {
		uint32_t d = (topology->cpus[i].phys_id >> 16) & 0xff;

		if (d < scmi_domains) {
			gov_ours[d] = true;
			any = true;
		}
	}
	if (!any) {
		hakios_say("scmi-gov: no matching SCMI domains for online CPUs\n");
		return;
	}
	for (unsigned d = 0; d < scmi_domains; d++) {
		uint32_t boost_idx = scmi_floor[d];
		uint32_t hs_khz = (d == 0) ? GOV_HISPEED_D0_KHZ : (d == 1) ? GOV_HISPEED_D1_KHZ : 0;
		uint32_t hs_idx = scmi_floor[d];
		bool hs_found = false;

		for (uint32_t i = scmi_floor[d]; i <= scmi_top[d] && i < scmi_level_count[d]; i++) {
			if (scmi_level_khz[d][i] <= GOV_BOOST_MHZ * 1000) {
				boost_idx = i;
			}
			if (hs_khz != 0 && !hs_found && scmi_level_khz[d][i] >= hs_khz) {
				hs_idx = i;
				hs_found = true;
			}
		}
		if (hs_khz != 0 && !hs_found) {
			hs_idx = scmi_top[d];
		}
		gov_boost[d] = boost_idx;
		gov_hispeed[d] = hs_idx;
		gov_hot_since[d] = 0;
		gov_cool_since[d] = 0;
		gov_peak_t[d] = GOV_TENTHS_NONE;
		gov_last_t[d] = GOV_TENTHS_NONE;
		gov_last_valid[d] = false;
		gov_cut_log_at[d] = 0;
		__atomic_store_n(&gov_thermal_cap[d], scmi_top[d], __ATOMIC_RELAXED);
		if (gov_ours[d]) {
			uint32_t start_idx = MIN(MAX(boost_idx, scmi_floor[d]), scmi_top[d]);
			int status = scmi_set(d, start_idx);

			hakios_say("scmi-gov: d%u init %u MHz (idx %u, range %u..%u MHz, boost %u MHz, hispeed %u MHz): status %d\n",
			    d, scmi_level_khz[d][start_idx] / 1000, start_idx,
			    scmi_level_khz[d][scmi_floor[d]] / 1000,
			    scmi_level_khz[d][scmi_top[d]] / 1000,
			    scmi_level_khz[d][boost_idx] / 1000,
			    scmi_level_khz[d][hs_idx] / 1000, status);
			if (status != 0 && status >= -100) {
				gov_refused[d] = true;
			}
		}
	}
	gov_stopping = false;
	qos_register();
	__atomic_store_n(&gov_running, true, __ATOMIC_RELEASE);
	if (kernel_thread_start(gov_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "scmi-gov");
		thread_deallocate(thread);
	} else {
		__atomic_store_n(&gov_running, false, __ATOMIC_RELEASE);
		hakios_say("scmi-gov: failed to start governor thread\n");
	}
}

bool
hakios_scmi_perf_is_governed(void)
{
	return __atomic_load_n(&gov_running, __ATOMIC_ACQUIRE);
}

void
hakios_scmi_perf_set_thermal_cap(unsigned domain, uint32_t max_level)
{
	uint32_t clamped;

	if (domain >= scmi_handed || scmi_level_count[domain] == 0) {
		return;
	}
	clamped = MIN(MAX(max_level, scmi_floor[domain]), scmi_top[domain]);
	__atomic_store_n(&gov_thermal_cap[domain], clamped, __ATOMIC_RELEASE);
	if (__atomic_load_n(&gov_running, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE) &&
	    clamped < scmi_now[domain]) {
		thread_wakeup(&gov_poke);
	}
}

void
hakios_scmi_perf_touch(uint64_t prev, uint64_t now)
{
	if (!__atomic_load_n(&gov_running, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE)) {
		return;
	}
	if (prev == 0 || now < prev || now - prev >= gov_boost_abs) {
		thread_wakeup(&gov_poke);
	}
}
