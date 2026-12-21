/*
 * SM8750 Adreno 830 GPU DVFS policy (included by adreno8_hfi.c).
 *   - SPEED_SAFE_MAX=10 (832 MHz, shared across all 6 DT tables); 11..14 opt-in via adreno8_speed_unthrottled=1.
 *   - Unscaled GPU duty cycle (raw_permille) avoids f_now/f_1 overestimate on high OPPs.
 *   - TSENS group 2: >=95 C / !valid -> floor 1; >=90 C -> -1/tick; <85 C -> +1/2 ticks (200 ms).
 *   - Battery temp: >=42 C (clear <40) -> step_floor; >=45 C (clear <43) -> 1.
 *   - Early touch boost (default 800 ms) from any gear < eff_limit.
 *   - drain_us=0 on non-thermal changes (no stall if busy); SPEED_DRAIN_US (20 ms) on thermal cuts.
 *   - adreno8_speed_idle_tick() uses non-blocking lck_mtx_try_lock(&adreno8_dvfs_mtx).
 */

#include "../tsens.h"

extern int hakios_battery_temperature(void);

#define SPEED_TICK_NS             100000000ull
#define SPEED_UP_PERMILLE         200u
#define SPEED_TARGET_PERMILLE     350u
#define SPEED_DOWN_PERMILLE       100u
#define SPEED_DOWN_NS             500000000ull
#define SPEED_SAFE_MAX            10u
#define SPEED_DRAIN_US            20000u
#define SPEED_RISE_TICKS          2u
#define SPEED_THERMAL_CUT_TENTHS  950
#define SPEED_THERMAL_HOT_TENTHS  900
#define SPEED_THERMAL_COOL_TENTHS 850
#define SPEED_BATT_WARM_C         42
#define SPEED_BATT_WARM_CLEAR_C   40
#define SPEED_BATT_HOT_C          45
#define SPEED_BATT_HOT_CLEAR_C    43
#define SPEED_REPORT_NS           30000000000ull
#define SPEED_CUT_LOG_NS          2000000000ull
#define SPEED_TENTHS_NONE         (-2730)

static LCK_GRP_DECLARE(adreno8_dvfs_lock_group, "hakios-adreno8-dvfs");
static LCK_MTX_DECLARE(adreno8_dvfs_mtx, &adreno8_dvfs_lock_group);
static bool adreno8_dvfs_ready, adreno8_dvfs_stopping;
uint32_t adreno8_speed_floor = 1, adreno8_touch_ms = 800;
static uint32_t adreno8_speed_now = 1, adreno8_speed_changes, adreno8_speed_limit;
static uint32_t adreno8_thermal_limit, adreno8_cool_ticks, adreno8_batt_state, adreno8_batt_cap_cached, adreno8_report_changes;
static int32_t adreno8_peak_t = SPEED_TENTHS_NONE;
static uint64_t adreno8_speed_ticked, adreno8_speed_busy_seen, adreno8_speed_light_since;
static uint64_t adreno8_cut_log_at, adreno8_report_since, adreno8_time_ns[17];

void adreno8_dvfs_enable(void) { __atomic_store_n(&adreno8_dvfs_stopping, false, __ATOMIC_RELEASE); __atomic_store_n(&adreno8_dvfs_ready, true, __ATOMIC_RELEASE); }
void adreno8_speed_quiesce(void) { __atomic_store_n(&adreno8_dvfs_stopping, true, __ATOMIC_RELEASE); __atomic_store_n(&adreno8_dvfs_ready, false, __ATOMIC_RELEASE); }
void adreno8_dvfs_lock(void) { lck_mtx_lock(&adreno8_dvfs_mtx); }
void adreno8_dvfs_unlock(void) { lck_mtx_unlock(&adreno8_dvfs_mtx); }
void adreno8_speed_state(uint32_t *mhz, uint32_t *changes) { *mhz = adreno8_gx_count > 1 ? adreno8_gx_hz[adreno8_speed_now] / 1000000 : 0; *changes = adreno8_speed_changes; }

static uint32_t
adreno8_dvfs_batt_cap(uint32_t step_floor, uint32_t cap_max)
{
	int batt_c = hakios_battery_temperature();
	uint32_t next = adreno8_batt_state;

	if (batt_c >= -40 && batt_c != -273) {
		if (batt_c >= SPEED_BATT_HOT_C)
			next = 2;
		else if (batt_c >= SPEED_BATT_WARM_C)
			next = (adreno8_batt_state == 2 && batt_c >= SPEED_BATT_HOT_CLEAR_C) ? 2 : 1;
		else if (batt_c < SPEED_BATT_WARM_CLEAR_C)
			next = 0;
		else if (adreno8_batt_state == 2 && batt_c < SPEED_BATT_HOT_CLEAR_C)
			next = 1;
		if (next != adreno8_batt_state) {
			adreno8_batt_state = next;
			printf("adreno8-dvfs: battery %d C -> cap state %u\n", batt_c, next);
		}
	}
	return adreno8_batt_state == 2 ? 1u : adreno8_batt_state == 1 ? MIN(step_floor, cap_max) : cap_max;
}

static void
adreno8_dvfs_thermal_update(uint64_t now, uint32_t cap_max)
{
	int32_t tenths = SPEED_TENTHS_NONE;
	bool raw = false, valid = hakios_tsens_hottest_group(2, &tenths, &raw);
	uint64_t since_log = 0;

	if (adreno8_thermal_limit == 0)
		adreno8_thermal_limit = cap_max;
	if (!valid) {
		adreno8_thermal_limit = 1u;
		adreno8_cool_ticks = 0;
		absolutetime_to_nanoseconds(now - adreno8_cut_log_at, &since_log);
		if (adreno8_cut_log_at == 0 || since_log >= SPEED_CUT_LOG_NS) {
			adreno8_cut_log_at = now;
			printf("adreno8-dvfs: gpu tsens invalid -> cut cap 1 (%u MHz)\n", adreno8_gx_hz[1] / 1000000);
		}
		return;
	}
	if (tenths > adreno8_peak_t)
		adreno8_peak_t = tenths;
	if (tenths >= SPEED_THERMAL_CUT_TENTHS) {
		adreno8_thermal_limit = 1u;
		adreno8_cool_ticks = 0;
		absolutetime_to_nanoseconds(now - adreno8_cut_log_at, &since_log);
		if (adreno8_cut_log_at == 0 || since_log >= SPEED_CUT_LOG_NS) {
			adreno8_cut_log_at = now;
			printf("adreno8-dvfs: gpu hot %d.%d C >= 95.0 C -> cut cap 1 (%u MHz)%s\n",
			    tenths / 10, tenths < 0 ? -(tenths % 10) : tenths % 10,
			    adreno8_gx_hz[1] / 1000000, raw ? "" : " (cached)");
		}
	} else if (tenths >= SPEED_THERMAL_HOT_TENTHS) {
		adreno8_cool_ticks = 0;
		if (adreno8_thermal_limit > 1u)
			adreno8_thermal_limit--;
	} else if (tenths < SPEED_THERMAL_COOL_TENTHS) {
		if (++adreno8_cool_ticks >= SPEED_RISE_TICKS) {
			adreno8_cool_ticks = 0;
			if (adreno8_thermal_limit < cap_max)
				adreno8_thermal_limit++;
		}
	} else {
		adreno8_cool_ticks = 0;
	}
	if (adreno8_thermal_limit > cap_max)
		adreno8_thermal_limit = cap_max;
}

static void
adreno8_dvfs_report(uint64_t now, uint32_t eff_limit)
{
	uint64_t span_ns = 0;
	char line[224];
	int at;

	if (adreno8_report_since == 0) {
		adreno8_report_since = now;
		return;
	}
	absolutetime_to_nanoseconds(now - adreno8_report_since, &span_ns);
	if (span_ns < SPEED_REPORT_NS)
		return;
	at = snprintf(line, sizeof(line), "adreno8-dvfs: %llus:", span_ns / 1000000000ull);
	for (uint32_t i = 1; i < adreno8_gx_count && i < 17 && at < (int)sizeof(line) - 24; i++) {
		uint64_t pct = (adreno8_time_ns[i] * 100ull) / span_ns;
		adreno8_time_ns[i] = 0;
		if (pct != 0)
			at += snprintf(line + at, sizeof(line) - (size_t)at, " %u:%llu%%", adreno8_gx_hz[i] / 1000000, pct);
	}
	printf("%s; %u chg cap %u t %d batt %u\n",
	    line, adreno8_report_changes, eff_limit, adreno8_peak_t, adreno8_batt_state);
	adreno8_report_changes = 0;
	adreno8_peak_t = SPEED_TENTHS_NONE;
	adreno8_report_since = now;
}

void
adreno8_speed_tick(void)
{
	uint64_t now = mach_absolute_time(), since = 0, light = 0, touched, touch_age = 0, raw_permille = 0, busy_ns;
	uint32_t want = adreno8_speed_now, msg[3], floor, step_floor, load_want, eff_limit, batt_cap, unthrottled = 0;
	bool touch_boost = false, thermal_cut = false;

	if (__atomic_load_n(&adreno8_dvfs_stopping, __ATOMIC_ACQUIRE) ||
	    adreno8_speed_asked <= 1 || adreno8_speed_asked >= adreno8_gx_count ||
	    !adreno8_hfi_tables_sent || !adreno8_gmu_runs)
		return;
	if (adreno8_speed_limit == 0) {
		(void)PE_parse_boot_argn("adreno8_speed_unthrottled", &unthrottled, sizeof(unthrottled));
		adreno8_speed_limit = unthrottled ? adreno8_speed_asked : MIN(adreno8_speed_asked, SPEED_SAFE_MAX);
		adreno8_thermal_limit = adreno8_speed_limit;
		adreno8_batt_cap_cached = adreno8_speed_limit;
	}
	floor = adreno8_speed_floor < 1 ? 1 :
	    adreno8_speed_floor > adreno8_speed_asked ? adreno8_speed_asked : adreno8_speed_floor;
	step_floor = MIN(MAX(floor, 3u), adreno8_speed_limit);
	touched = __atomic_load_n(&hakios_touch_last, __ATOMIC_RELAXED);
	if (touched != 0 && touched <= now) {
		absolutetime_to_nanoseconds(now - touched, &touch_age);
		touch_boost = touch_age < (uint64_t)adreno8_touch_ms * 1000000ull;
	}
	if (adreno8_speed_ticked != 0)
		absolutetime_to_nanoseconds(now - adreno8_speed_ticked, &since);
	if (adreno8_speed_ticked != 0 && since < SPEED_TICK_NS) {
		batt_cap = adreno8_batt_cap_cached;
		eff_limit = MIN(MIN(adreno8_speed_limit, adreno8_thermal_limit), batt_cap);
		if (!touch_boost || adreno8_speed_now >= eff_limit)
			return;
	} else {
		if (adreno8_speed_ticked != 0 && adreno8_speed_now < 17)
			adreno8_time_ns[adreno8_speed_now] += since;
		busy_ns = (adreno8_retired_total - adreno8_speed_busy_seen) * 10000ull / 192ull;
		raw_permille = (adreno8_speed_ticked != 0 && since != 0) ? MIN(1000ull, (busy_ns * 1000ull) / since) : 0;
		adreno8_speed_ticked = now;
		adreno8_speed_busy_seen = adreno8_retired_total;
		adreno8_dvfs_thermal_update(now, adreno8_speed_limit);
		adreno8_batt_cap_cached = adreno8_dvfs_batt_cap(step_floor, adreno8_speed_limit);
		batt_cap = adreno8_batt_cap_cached;
		eff_limit = MIN(MIN(adreno8_speed_limit, adreno8_thermal_limit), batt_cap);
	}
	if (raw_permille >= SPEED_UP_PERMILLE || touch_boost) {
		load_want = touch_boost ? eff_limit : step_floor;
		while (load_want < eff_limit &&
		    (uint64_t)adreno8_gx_hz[load_want] * SPEED_TARGET_PERMILLE <
		    raw_permille * (uint64_t)adreno8_gx_hz[adreno8_speed_now])
			load_want++;
	} else if (raw_permille < SPEED_DOWN_PERMILLE) {
		load_want = floor;
	} else {
		load_want = MIN(adreno8_speed_now, step_floor);
	}
	if (load_want > adreno8_speed_now) {
		want = load_want;
		adreno8_speed_light_since = 0;
	} else if (load_want < adreno8_speed_now) {
		if (adreno8_speed_light_since == 0)
			adreno8_speed_light_since = now;
		absolutetime_to_nanoseconds(now - adreno8_speed_light_since, &light);
		if (light >= SPEED_DOWN_NS) {
			want = load_want;
			adreno8_speed_light_since = 0;
		}
	} else {
		adreno8_speed_light_since = 0;
	}
	if (want > eff_limit) {
		want = eff_limit;
		thermal_cut = true;
		adreno8_speed_light_since = 0;
	}
	want = MAX(want, MIN(floor, eff_limit));
	adreno8_dvfs_report(now, eff_limit);
	if (want == adreno8_speed_now || !adreno8_context_drained("GPU speed", thermal_cut ? SPEED_DRAIN_US : 0u))
		return;
	msg[0] = 1;
	msg[1] = want;
	msg[2] = adreno8_speeds[want - 1].bus;
	if (!adreno8_hfi_send(30, msg, 3, "GPU speed")) {
		printf("adreno8: the GPU speed vote for %u MHz was not acknowledged; staying at %u MHz\n",
		    adreno8_gx_hz[want] / 1000000, adreno8_gx_hz[adreno8_speed_now] / 1000000);
		adreno8_speed_asked = 1;
		return;
	}
	adreno8_speed_now = want;
	adreno8_speed_changes++;
	adreno8_report_changes++;
}

void
adreno8_speed_idle_tick(void)
{
	if (!__atomic_load_n(&adreno8_dvfs_ready, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&adreno8_dvfs_stopping, __ATOMIC_ACQUIRE) ||
	    adreno8_speed_asked <= 1 || !adreno8_hfi_tables_sent || !adreno8_gmu_runs ||
	    !lck_mtx_try_lock(&adreno8_dvfs_mtx))
		return;
	if (!__atomic_load_n(&adreno8_dvfs_stopping, __ATOMIC_ACQUIRE))
		adreno8_speed_tick();
	lck_mtx_unlock(&adreno8_dvfs_mtx);
}
