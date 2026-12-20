/*
 * Qualcomm PMIH010x hv-haptics (HAP) driver over SPMI v7 for OnePlus 13 (dodge, SM8750).
 * Hardware constants and sequence from hakios_devices_dodge (qcom,pmih010x@7/qcom,hv-haptics@f000);
 * SPMI transfers go through board/spmi.h under hakios_spmi_lock() shared with buttons and touch.
 */

#define HAP_DRIVER              0x7f0                   /* 0xf0xx: driver module */
#define HAP_PATTERN             0x7f1                   /* 0xf1xx: pattern engine */
#define HAP_BOOST               0x7f2                   /* 0xf2xx: boost regulator */

#define HAP_CFG_REVISION        0xf000
#define HAP_CFG_HPWR_INTF       0xf00b
#define HAP_CFG_FAULT_STATUS    0xf00c
#define HAP_CFG_RT_LRA_IMPED    0xf00e
#define HAP_CFG_INT_RT_STS      0xf010
#define HAP_CFG_EN_CTL          0xf046
#define HAP_EN                  (1u << 7)
#define HAP_CFG_VMAX            0xf048
#define HAP_CFG_DRV_WF_SEL      0xf049
#define HAP_CFG_AUTO_SHUTDOWN   0xf04a
#define HAP_CFG_SPMI_PLAY       0xf04c
#define HAP_PLAY                (1u << 7)
#define HAP_BRAKE_EN            (1u << 3)
#define HAP_SRC_DIRECT          1u
#define HAP_CFG_BRAKE_MODE      0xf050
#define HAP_CFG_TLRA_HIGH       0xf05c
#define HAP_CFG_FAULT_CLR       0xf066
#define HAP_FAULT_BOOST_UVLO    (1u << 4)
#define HAP_FAULT_CLR_ALL       0x1f

#define HAP_PTN_REVISION        0xf100
#define HAP_PTN_FIFO_READY      0xf108
#define HAP_PTN_DIRECT_PLAY     0xf126
#define HAP_PTN_BRAKE_SAMPLES   0xf170

#define HAP_BOOST_REVISION      0xf200
#define HAP_BOOST_STATUS        0xf208
#define HAP_BOOST_VREG_OK       (1u << 7)
#define HAP_BOOST_HW_CTRL       0xf241
#define HAP_BOOST_EN_CTL        0xf246
#define HAP_BOOST_EN            (1u << 7)

#define PMIH_LRA_PERIOD_US      7692u                   /* qcom,lra-period-us 0x1e0c */
#define PMIH_VMAX_MV            2400u                   /* qcom,vmax-mv 0x960 */
#define PMIH_VMAX_STEP_MV       50u

static const uint8_t pmih_brake_samples[8] = { 0xff, 0x3f, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00 };

static struct hakios_spmi pmih_arb;
static uint32_t pmih_amplitude = 0xc0;
static uint32_t pmih_tap_ms = 9;
static bool pmih_playing;
static bool pmih_written;

static struct {
	uint16_t    ppid;
	uint16_t    apid;
	bool        found, ours;
	vm_offset_t channel;
} pmih_periph[3] = { { HAP_DRIVER }, { HAP_PATTERN }, { HAP_BOOST } };

static int
pmih_slot(uint16_t ppid)
{
	for (unsigned i = 0; i < sizeof(pmih_periph) / sizeof(pmih_periph[0]); i++) {
		if (pmih_periph[i].ppid == ppid) {
			return (int)i;
		}
	}
	return -1;
}

static bool
pmih_retryable(const char *problem)
{
	return problem == SPMI_SAYS_DROPPED || problem == SPMI_SAYS_NO_ANSWER;
}

/* Read `count' (1..8) registers from a PMIH010x peripheral over SPMI under the shared bus lock. */
static const char *
pmih_spmi_read(uint16_t ppid, uint16_t reg, uint8_t *bytes, uint32_t count)
{
	int slot = pmih_slot(ppid);
	const char *problem = NULL;
	vm_offset_t obs;

	if (slot < 0 || !pmih_periph[slot].found) {
		return "no channel is that peripheral";
	}
	obs = hakios_spmi_observer(&pmih_arb, pmih_periph[slot].apid);
	for (int tries = 0; tries < 15; tries++) {
		if (!leaving) {
			hakios_spmi_lock();
		}
		problem = hakios_spmi_read(obs, (uint8_t)(reg & 0xff), bytes, count);
		if (!leaving) {
			hakios_spmi_unlock();
		}
		if (problem == NULL || !pmih_retryable(problem)) {
			break;
		}
		spin_us(100);
	}
	return problem;
}

/* Write `count' (1..8) registers to a PMIH010x peripheral over SPMI under the shared bus lock. */
static const char *
pmih_spmi_write(uint16_t ppid, uint16_t reg, const uint8_t *bytes, uint32_t count)
{
	int slot = pmih_slot(ppid);
	const char *problem = NULL;

	if (slot < 0 || !pmih_periph[slot].found) {
		return "no channel is that peripheral";
	}
	if (!pmih_periph[slot].ours) {
		return "the arbiter lets another system write that peripheral";
	}
	if (pmih_periph[slot].channel == 0) {
		return "the peripheral's write channel is not mapped";
	}
	for (int tries = 0; tries < 15; tries++) {
		if (!leaving) {
			hakios_spmi_lock();
		}
		problem = hakios_spmi_write_bytes(pmih_periph[slot].channel, (uint8_t)(reg & 0xff), bytes, count);
		if (!leaving) {
			hakios_spmi_unlock();
		}
		if (problem == NULL || !pmih_retryable(problem)) {
			break;
		}
		spin_us(100);
	}
	return problem;
}

static bool
pmih_read(uint16_t ppid, uint16_t reg, uint8_t *bytes, uint32_t count)
{
	const char *problem = pmih_spmi_read(ppid, reg, bytes, count);

	if (problem != NULL) {
		say("haptic: reading %#06x gave: %s\n", reg, problem);
		broken = true;
		return false;
	}
	return true;
}

static bool
pmih_put(uint16_t ppid, uint16_t reg, uint8_t value, bool quiet)
{
	uint8_t back = 0;

	if (pmih_spmi_write(ppid, reg, &value, 1) != NULL || !pmih_read(ppid, reg, &back, 1)) {
		say("haptic: writing %#06x = %#04x did not go through\n", reg, value);
		broken = true;
		return false;
	}
	if (back != value) {
		say("haptic: %#06x = %#04x read back %#04x\n", reg, value, back);
		broken = true;
		return false;
	}
	if (!quiet) {
		say("haptic: %#06x = %#04x\n", reg, value);
	}
	return true;
}

/* Locate the three PMIH010x haptics peripherals (0x7f0..0x7f2) in the SPMI v7 arbiter table. */
static bool
pmih_find_peripherals(void)
{
	uint32_t known;

	if (!hakios_spmi_map(&pmih_arb)) {
		say("haptic: the arbiter's windows cannot be mapped: nothing is done\n");
		return false;
	}
	known = pmih_arb.channels;
	say("haptic: the arbiter is version %#010x with %u channels\n", pmih_arb.version, known);
	if (!hakios_spmi_is_v7(&pmih_arb)) {
		say("haptic: expected SPMI v7 arbiter for PMIH010x: nothing more is done\n");
		return false;
	}
	for (uint32_t n = 0; n < known; n++) {
		uint32_t map = hakios_spmi_channel_map(&pmih_arb, n);
		uint16_t ppid;
		unsigned owner;
		int slot;

		if (map == 0) {
			continue;
		}
		ppid = (uint16_t)((map >> 8) & 0xfff);
		slot = pmih_slot(ppid);
		if (slot < 0) {
			continue;
		}
		owner = hakios_spmi_channel_owner(&pmih_arb, n);
		say("haptic: channel %u is haptics function %#x, written by system %u%s\n", n, ppid & 0xff, owner,
		    (map & (1u << 24)) ? ", which also gets its interrupts" : "");
		if (!pmih_periph[slot].found || owner == pmih_arb.system) {
			pmih_periph[slot].found = true;
			pmih_periph[slot].apid = (uint16_t)n;
			pmih_periph[slot].ours = owner == pmih_arb.system;
		}
	}
	for (unsigned i = 0; i < sizeof(pmih_periph) / sizeof(pmih_periph[0]); i++) {
		if (!pmih_periph[i].found) {
			say("haptic: no channel of the arbiter is haptics function %#x\n", pmih_periph[i].ppid & 0xff);
		} else if (pmih_periph[i].ours) {
			pmih_periph[i].channel = hakios_spmi_map_write(&pmih_arb, pmih_periph[i].apid);
		}
	}
	if (!pmih_periph[0].found || !pmih_periph[1].found || !pmih_periph[2].found) {
		say("haptic: missing peripherals: driver=%d pattern=%d boost=%d\n",
		    pmih_periph[0].found, pmih_periph[1].found, pmih_periph[2].found);
		return false;
	}
	if (!pmih_periph[0].ours || !pmih_periph[1].ours || !pmih_periph[2].ours) {
		say("haptic: peripherals not owned by APPS: driver=%d pattern=%d boost=%d\n",
		    pmih_periph[0].ours, pmih_periph[1].ours, pmih_periph[2].ours);
		return false;
	}
	if (pmih_periph[0].channel == 0 || pmih_periph[1].channel == 0 || pmih_periph[2].channel == 0) {
		say("haptic: failed to map write channels for haptics peripherals\n");
		return false;
	}
	return true;
}

static void
pmih_show_state(const char *why)
{
	uint8_t rev[2], fault = 0, rt = 0, hpwr = 0, imp[2] = { 0, 0 }, ready = 0, bstatus = 0;

	say("haptic: %s:\n", why);
	if (pmih_read(HAP_DRIVER, HAP_CFG_REVISION, rev, 2)) {
		say("haptic:   the driver's revision %#02x.%#02x\n", rev[1], rev[0]);
	}
	if (pmih_read(HAP_PATTERN, HAP_PTN_REVISION, rev, 2)) {
		say("haptic:   the pattern engine's revision %#02x.%#02x\n", rev[1], rev[0]);
	}
	if (pmih_read(HAP_BOOST, HAP_BOOST_REVISION, rev, 2)) {
		say("haptic:   the boost's revision %#02x.%#02x\n", rev[1], rev[0]);
	}
	if (pmih_read(HAP_BOOST, HAP_BOOST_STATUS, &bstatus, 1)) {
		say("haptic:   boost status %#02x\n", bstatus);
	}
	pmih_read(HAP_DRIVER, HAP_CFG_FAULT_STATUS, &fault, 1);
	pmih_read(HAP_DRIVER, HAP_CFG_INT_RT_STS, &rt, 1);
	pmih_read(HAP_DRIVER, HAP_CFG_HPWR_INTF, &hpwr, 1);
	pmih_read(HAP_DRIVER, HAP_CFG_RT_LRA_IMPED, imp, 2);
	pmih_read(HAP_PATTERN, HAP_PTN_FIFO_READY, &ready, 1);
	say("haptic:   fault %#02x, real-time status %#02x, hpwr %#02x, impedance %u mohm, fifo ready %#02x\n",
	    fault, rt, hpwr, (unsigned)imp[0] | (unsigned)imp[1] << 8, ready);
	if (fault != 0) {
		say("haptic:   (a fault is set: under-voltage, over-current, over-temperature, or boost)\n");
	}
}

static bool
pmih_boost_enable(bool enable)
{
	uint8_t value = enable ? HAP_BOOST_EN : 0;

	if (!pmih_put(HAP_BOOST, HAP_BOOST_EN_CTL, value, false)) {
		say("haptic: failed to %s boost converter\n", enable ? "enable" : "disable");
		return false;
	}
	if (enable) {
		uint8_t bstatus = 0, hw_ctrl = 0x01;

		(void)pmih_spmi_write(HAP_BOOST, HAP_BOOST_HW_CTRL, &hw_ctrl, 1);
		for (int i = 0; i < 25; i++) {
			wait_ms(1);
			if (pmih_read(HAP_BOOST, HAP_BOOST_STATUS, &bstatus, 1) && (bstatus & HAP_BOOST_VREG_OK)) {
				break;
			}
		}
		say("haptic: boost converter ready, status %#02x\n", bstatus);
	}
	return true;
}

static bool
pmih_module_enable(bool enable)
{
	uint8_t value = 0;

	if (!pmih_read(HAP_DRIVER, HAP_CFG_EN_CTL, &value, 1)) {
		return false;
	}
	value = enable ? HAP_EN : 0;
	if (enable) {
		spin_us(100);
	}
	return pmih_put(HAP_DRIVER, HAP_CFG_EN_CTL, value, true);
}

static bool
pmih_clear_faults(uint8_t *fault_out)
{
	uint8_t clear = HAP_FAULT_CLR_ALL, fault = 0, b_en = HAP_BOOST_EN;

	(void)pmih_spmi_write(HAP_BOOST, HAP_BOOST_EN_CTL, &b_en, 1);
	if (pmih_spmi_write(HAP_DRIVER, HAP_CFG_FAULT_CLR, &clear, 1) != NULL ||
	    !pmih_read(HAP_DRIVER, HAP_CFG_FAULT_STATUS, &fault, 1)) {
		return false;
	}
	for (int retry = 0; retry < 6 && fault != 0; retry++) {
		(void)pmih_spmi_write(HAP_BOOST, HAP_BOOST_EN_CTL, &b_en, 1);
		(void)pmih_spmi_write(HAP_DRIVER, HAP_CFG_FAULT_CLR, &clear, 1);
		(void)pmih_read(HAP_DRIVER, HAP_CFG_FAULT_STATUS, &fault, 1);
	}
	if (fault == HAP_FAULT_BOOST_UVLO) {
		uint8_t bstatus = 0;

		(void)pmih_read(HAP_BOOST, HAP_BOOST_STATUS, &bstatus, 1);
		say("haptic: transient boost UVLO 0x10 cleared (bstatus %#02x)\n", bstatus);
		fault = 0;
	}
	if (fault_out != NULL) {
		*fault_out = fault;
	}
	return fault == 0;
}

static bool
pmih_configure(void)
{
	uint32_t tlra = PMIH_LRA_PERIOD_US / 5u;
	uint8_t two[2], fault = 0, no_autosd = 0;

	pmih_written = true;
	if (!pmih_boost_enable(true) || !pmih_module_enable(true)) {
		return false;
	}
	wait_ms(2);
	(void)pmih_spmi_write(HAP_DRIVER, HAP_CFG_AUTO_SHUTDOWN, &no_autosd, 1);
	if (!pmih_clear_faults(&fault)) {
		say("haptic: the fault status is %#04x after clearing\n", fault);
		broken = true;
		return false;
	}
	if (!pmih_put(HAP_DRIVER, HAP_CFG_VMAX, PMIH_VMAX_MV / PMIH_VMAX_STEP_MV, false)) {
		return false;
	}
	two[0] = (uint8_t)(tlra >> 8);
	two[1] = (uint8_t)tlra;
	if (pmih_spmi_write(HAP_DRIVER, HAP_CFG_TLRA_HIGH, two, 2) != NULL) {
		say("haptic: writing the motor's period %u us gave a problem\n", PMIH_LRA_PERIOD_US);
		broken = true;
		return false;
	}
	if (!pmih_put(HAP_DRIVER, HAP_CFG_BRAKE_MODE, (1u << 6) | 0x01, false)) {
		return false;
	}
	if (pmih_spmi_write(HAP_PATTERN, HAP_PTN_BRAKE_SAMPLES, pmih_brake_samples, sizeof(pmih_brake_samples)) != NULL) {
		say("haptic: writing the brake pattern gave a problem\n");
		broken = true;
		return false;
	}
	if (!pmih_put(HAP_DRIVER, HAP_CFG_DRV_WF_SEL, 0x10 | 0x01, false)) {
		return false;
	}
	say("haptic: PMIH010x configured: %u mV, %u us period, tap %u ms, amp %#04x, brake ff 3f 1f, sine waveforms, module enabled\n",
	    PMIH_VMAX_MV, PMIH_LRA_PERIOD_US, pmih_tap_ms, pmih_amplitude);
	return true;
}

static bool
pmih_drive(uint8_t amp, uint32_t ms)
{
	uint8_t fault = 0;

	(void)pmih_clear_faults(NULL);
	if (!pmih_put(HAP_PATTERN, HAP_PTN_DIRECT_PLAY, amp, true) ||
	    !pmih_put(HAP_DRIVER, HAP_CFG_SPMI_PLAY, HAP_PLAY | HAP_BRAKE_EN | HAP_SRC_DIRECT, true)) {
		return false;
	}
	pmih_playing = true;
	wait_ms(ms);
	if (!pmih_put(HAP_DRIVER, HAP_CFG_SPMI_PLAY, HAP_SRC_DIRECT, true)) {
		return false;
	}
	pmih_playing = false;
	wait_ms(10);
	if (!pmih_read(HAP_DRIVER, HAP_CFG_FAULT_STATUS, &fault, 1)) {
		return false;
	}
	if (fault != 0 && !pmih_clear_faults(&fault)) {
		say("haptic: the fault register reads %#02x after driving at %#02x: giving up on the motor\n", fault, amp);
		broken = true;
		return false;
	}
	return true;
}

static uint8_t
pmih_amplitude_for(uint32_t peak)
{
	uint32_t low = pmih_amplitude / 5u, full = 24000u;

	return (uint8_t)(peak >= full ? pmih_amplitude : low + (pmih_amplitude - low) * peak / full);
}

static void
pmih_stop_hw(void)
{
	static const uint8_t stop_play = HAP_SRC_DIRECT, module_off = 0, boost_off = 0;

	(void)pmih_spmi_write(HAP_DRIVER, HAP_CFG_SPMI_PLAY, &stop_play, 1);
	(void)pmih_spmi_write(HAP_DRIVER, HAP_CFG_EN_CTL, &module_off, 1);
	(void)pmih_spmi_write(HAP_BOOST, HAP_BOOST_EN_CTL, &boost_off, 1);
	pmih_playing = false;
}

/* Serve /dev/hakios-haptic: translate Darwin Actuator waveforms into PMIH010x direct-play commands. */
static void
pmih_serve(void)
{
	enum { IDLE, TAP, LOOP, REST } state = IDLE;
	uint64_t since = 0, rest_until = 0, last_look = 0, tap_onset = 0, followed = 0;
	uint64_t tap_min_us = (uint64_t)pmih_tap_ms * 1000ull;
	uint8_t driving = 0;

	if (!haptic_register_dev()) {
		return;
	}
	while (!broken && !leaving) {
		uint64_t now = now_us();
		bool active = heard_us != 0 && now - heard_us < ACTIVE_US;
		uint32_t peak = heard_peak;
		uint8_t amp = pmih_amplitude_for(peak);
		uint8_t want = amp ? amp : 1;

		switch (state) {
		case IDLE:
		case TAP:
			if (active && onset_us != tap_onset && (onset_frames >= settle_frames || peak >= LOUD_ENOUGH ||
			    quiet_us > heard_us || now - onset_us >= SETTLE_US)) {
				uint64_t began = onset_us;

				if (state == TAP && pmih_playing) {
					if (!pmih_put(HAP_DRIVER, HAP_CFG_SPMI_PLAY, HAP_SRC_DIRECT, true)) {
						break;
					}
					pmih_playing = false;
					wait_ms(4);
				}
				if (!pmih_put(HAP_PATTERN, HAP_PTN_DIRECT_PLAY, want, true) ||
				    !pmih_put(HAP_DRIVER, HAP_CFG_SPMI_PLAY, HAP_PLAY | HAP_BRAKE_EN | HAP_SRC_DIRECT, true)) {
					break;
				}
				pmih_playing = true;
				driving = want;
				state = TAP;
				since = now;
				tap_onset = began;
				taps++;
				if (taps + loops <= TOLD_EVENTS) {
					say("haptic: tap %u: iOS waveform peak %u of 32768 -> direct %#04x\n",
					    taps, peak, driving);
				}
				break;
			}
			if (state == IDLE) {
				break;
			}
			if (active && quiet_us < tap_onset && now - since > TAP_US) {
				state = LOOP;
				since = followed = now;
				loops++;
				heard_peak = 0;
				if (taps + loops <= TOLD_EVENTS) {
					say("haptic: vibration %u: iOS goes on playing (peak %u): max %u ms\n",
					    loops, peak, HAPTIC_MAX_MS);
				}
			} else {
				uint64_t burst_us = (uint64_t)onset_frames * 1000ull / 48ull;
				uint64_t want_us = burst_us > tap_min_us ? (burst_us < 18000ull ? burst_us : 18000ull) : tap_min_us;

				if ((quiet_us > heard_us && now - since >= want_us) || (!active && now - since > TAP_US)) {
					if (pmih_playing && !pmih_put(HAP_DRIVER, HAP_CFG_SPMI_PLAY, HAP_SRC_DIRECT, true)) {
						break;
					}
					pmih_playing = false;
					state = IDLE;
				}
			}
			break;
		case LOOP:
			if (active && now - followed >= FOLLOW_US) {
				followed = now;
				heard_peak = 0;
				if (want != driving && (want > driving + 8 || want + 8 < driving)) {
					if (!pmih_put(HAP_PATTERN, HAP_PTN_DIRECT_PLAY, want, true)) {
						break;
					}
					driving = want;
				}
			}
			if (!active || now - since > HAPTIC_MAX_MS * 1000ull) {
				bool cut = now - since > HAPTIC_MAX_MS * 1000ull;

				if (cut) {
					capped++;
					rest_until = now + HAPTIC_MAX_MS * 1000ull;
				}
				if (!pmih_put(HAP_DRIVER, HAP_CFG_SPMI_PLAY, HAP_SRC_DIRECT, true)) {
					break;
				}
				pmih_playing = false;
				state = rest_until > now ? REST : IDLE;
				if (taps + loops <= TOLD_EVENTS + 1) {
					say("haptic: vibration %u: %s after %llu ms (last %#04x)\n", loops,
					    cut ? "CUT at the limit" : "iOS stopped", (now - since) / 1000, driving);
				}
			}
			break;
		case REST:
			if (now >= rest_until) {
				state = IDLE;
			}
			break;
		}
		if (!broken && state != IDLE && state != REST && now - last_look > 1000000) {
			uint8_t fault = 0;

			last_look = now;
			if (!pmih_read(HAP_DRIVER, HAP_CFG_FAULT_STATUS, &fault, 1)) {
				break;
			}
			if (fault != 0 && !pmih_clear_faults(&fault)) {
				say("haptic: fault %#02x while playing: stopping motor\n", fault);
				pmih_stop_hw();
				broken = true;
				break;
			}
		}
		if (leaving) {
			wait_ms(4);
		} else if (state == IDLE) {
			assert_wait((event_t)&onset_frames, THREAD_INTERRUPTIBLE);
			uint64_t check_now = now_us();

			if (broken || leaving || (heard_us != 0 && check_now - heard_us < ACTIVE_US)) {
				clear_wait(current_thread(), THREAD_AWAKENED);
			} else {
				thread_block(THREAD_CONTINUE_NULL);
			}
		} else {
			assert_wait_timeout((event_t)&onset_frames, THREAD_UNINT, state == TAP ? 1000 : 4000, NSEC_PER_USEC);
			thread_block(THREAD_CONTINUE_NULL);
		}
	}
	if (!leaving) {
		pmih_stop_hw();
		HakiosHapticsGone();
	}
}

static void
pmih_haptic_thread(__unused void *parameter, __unused wait_result_t result)
{
	say("haptic: level %u: %s\n", level,
	    level == 1 ? "a look, reading only" :
	    level == 2 ? "the driver configured, nothing played" :
	    level == 3 ? "one direct drive of 30 ms" : "the motor for iOS");
	if (!pmih_find_peripherals()) {
		goto done;
	}
	pmih_show_state("as found");
	if (level >= 2) {
		if (!pmih_configure()) {
			goto done;
		}
		pmih_show_state("after configuring");
	}
	if (level == 3 && !broken) {
		if (pmih_drive((uint8_t)pmih_amplitude, 30)) {
			say("haptic: drove the motor at %#04x for 30 ms with no fault reported\n", pmih_amplitude);
		}
		pmih_show_state("after driving");
	} else if (level == 4 && !broken) {
		pmih_serve();
	}
done:
	if (pmih_written && !leaving) {
		pmih_stop_hw();
	}
	say("haptic: done\n");
	thread_terminate(current_thread());
}

static void
pmih_haptic_init(void)
{
	thread_t thread;

	if (level > 4) {
		level = 4;
	}
	PE_parse_boot_argn("haptic_amp", &pmih_amplitude, sizeof(pmih_amplitude));
	if (pmih_amplitude > 0xff) {
		pmih_amplitude = 0xc0;
	}
	PE_parse_boot_argn("haptic_tap_ms", &pmih_tap_ms, sizeof(pmih_tap_ms));
	if (pmih_tap_ms < 4 || pmih_tap_ms > 30) {
		pmih_tap_ms = 9;
	}
	if (kernel_thread_start(pmih_haptic_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

static void
pmih_haptic_quiesce(void)
{
	if (pmih_written) {
		leaving = true;
		pmih_stop_hw();
		if (level == 4) {
			say("haptic: at the run's end: %u taps and %u vibrations played (%u cut at %u ms), from %llu frames iOS wrote; "
			    "the driver module and boost converter are disabled\n", taps, loops, capped, HAPTIC_MAX_MS, written_frames);
		}
	}
}
