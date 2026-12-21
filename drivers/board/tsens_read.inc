/*
 * Shared TSENS v2 MMIO mapping and per-group reader with stale cache.
 * Included only by drivers/board/thermal.c (single owner, no duplicate maps).
 */

#define TSENS_STALE_MS  200ULL

static vm_offset_t tsens[TH_CONTROLLERS];
static uint32_t tsens_phys[TH_CONTROLLERS];
static uint64_t tsens_cache[TH_CONTROLLERS][TH_SENSORS]; /* ((now_ms + 1) << 16) | (uint16_t)(int16_t)tenths */
static bool tsens_ready;

static uint64_t
tsens_now_ms(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return (ns / NSEC_PER_MSEC) + 1ULL;
}

static void
tsens_group_range(unsigned group, unsigned *first, unsigned *last)
{
	switch (tsens_phys[group]) {
	case 0x0c228000u:       /* dodge d0 */
		*first = 1;
		*last = 14;
		break;
	case 0x0c229000u:       /* dodge d1 */
		*first = 1;
		*last = 6;
		break;
	case 0x0c22a000u:       /* dodge GPU */
		*first = 1;
		*last = 8;
		break;
	default:
		*first = 0;
		*last = TH_SENSORS - 1;
		break;
	}
}

void
hakios_tsens_init(void)
{
	const struct hakios_board *board;

	if (__atomic_load_n(&tsens_ready, __ATOMIC_ACQUIRE)) {
		return;
	}
	board = hakios_board();
	if (board == NULL) {
		return;
	}
	for (unsigned c = 0; c < TH_CONTROLLERS; c++) {
		tsens_phys[c] = board->thermal.tsens[c];
		tsens[c] = tsens_phys[c] ? ml_io_map(tsens_phys[c], 0x200) : 0;
	}
	__atomic_store_n(&tsens_ready, true, __ATOMIC_RELEASE);
}

bool
hakios_tsens_hottest_group(unsigned group, int32_t *tenths, bool *raw_peak)
{
	int32_t hot = TH_NONE;
	bool hot_is_raw = false;
	unsigned first, last;
	uint64_t now_ms;

	if (tenths != NULL) {
		*tenths = TH_NONE;
	}
	if (raw_peak != NULL) {
		*raw_peak = false;
	}
	if (group >= TH_CONTROLLERS || !__atomic_load_n(&tsens_ready, __ATOMIC_ACQUIRE) ||
	    tsens[group] == 0) {
		return false;
	}
	tsens_group_range(group, &first, &last);
	now_ms = tsens_now_ms();
	for (unsigned s = first; s <= last && s < TH_SENSORS; s++) {
		int32_t t = TH_NONE;
		bool is_raw = false;

		for (unsigned again = 0; again < 4 && t == TH_NONE; again++) {
			t = th_tsens_tenths(rd(tsens[group] + TSENS_STATUS(s)));
		}
		if (t != TH_NONE) {
			uint64_t packed = (now_ms << 16) | (uint16_t)(int16_t)t;

			__atomic_store_n(&tsens_cache[group][s], packed, __ATOMIC_RELEASE);
			is_raw = true;
		} else {
			uint64_t cached = __atomic_load_n(&tsens_cache[group][s], __ATOMIC_ACQUIRE);

			if (cached != 0) {
				uint64_t cached_ms = cached >> 16;

				if (now_ms >= cached_ms && now_ms - cached_ms <= TSENS_STALE_MS) {
					t = (int32_t)(int16_t)(cached & 0xffffu);
				}
			}
		}
		if (t != TH_NONE && (t > hot || (t == hot && is_raw && !hot_is_raw))) {
			hot = t;
			hot_is_raw = is_raw;
		}
	}
	if (hot != TH_NONE) {
		if (tenths != NULL) {
			*tenths = hot;
		}
		if (raw_peak != NULL) {
			*raw_peak = hot_is_raw;
		}
		return true;
	}
	return false;
}
