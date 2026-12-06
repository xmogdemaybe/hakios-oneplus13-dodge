/*
 * OnePlus 13 (dodge) alert slider: AK09970 Hall sensor on GPIO80 (SDA) / GPIO81 (SCL), I2C address 0x10.
 * Open-drain bit-bang restoring original GPIO muxes on every transfer; completely independent of SPMI and SPI SE4.
 */

#include <kern/sched_prim.h>
#include <sys/sysctl.h>

#define SLIDER_GPIO_BASE_PIN    80u
#define SLIDER_GPIO_SDA_PIN     0u
#define SLIDER_GPIO_SCL_PIN     1u

struct slider_i2c_bus {
	vm_offset_t     base;
	uint32_t        saved_cfg[2];
	uint32_t        saved_data[2];
	int             fault;
};

static uint32_t slider_position;
static int slider_calibration[9];
static int slider_probe_mode;

SYSCTL_DECL(_kern_hakios);
SYSCTL_UINT(_kern_hakios, OID_AUTO, slider, CTLFLAG_RD | CTLFLAG_LOCKED, &slider_position, 0,
    "alert slider: 0 unknown, 1 bottom/ring, 2 middle/silent, 3 top/DND");

static uint32_t
slider_pin_read(const struct slider_i2c_bus *b, unsigned pin, unsigned offset)
{
	return *(volatile uint32_t *)(b->base + pin * 0x1000u + offset);
}

static void
slider_pin_write(const struct slider_i2c_bus *b, unsigned pin, unsigned offset, uint32_t value)
{
	*(volatile uint32_t *)(b->base + pin * 0x1000u + offset) = value;
	__asm__ volatile("dsb osh" ::: "memory");
}

static void
slider_i2c_line(struct slider_i2c_bus *b, unsigned pin, int high)
{
	if (!high) {
		slider_pin_write(b, pin, 4, b->saved_data[pin] & ~2u);
	}
	slider_pin_write(b, pin, 0, (b->saved_cfg[pin] & ~0x3ffu) | 3u | 0x2000u | (high ? 0u : 0x200u));
}

static int
slider_i2c_high(struct slider_i2c_bus *b)
{
	slider_i2c_line(b, SLIDER_GPIO_SCL_PIN, 1);
	for (unsigned i = 0; i < 1000; i++) {
		if (slider_pin_read(b, SLIDER_GPIO_SCL_PIN, 4) & 1u) {
			return 0;
		}
		delay(1);
	}
	b->fault = -2;
	return -2;
}

static int
slider_i2c_start(struct slider_i2c_bus *b)
{
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 1);
	if (slider_i2c_high(b) != 0) {
		return b->fault;
	}
	delay(4);
	if (!(slider_pin_read(b, SLIDER_GPIO_SDA_PIN, 4) & 1u)) {
		b->fault = -3;
		return -3;
	}
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 0);
	delay(4);
	slider_i2c_line(b, SLIDER_GPIO_SCL_PIN, 0);
	delay(4);
	return 0;
}

static void
slider_i2c_stop(struct slider_i2c_bus *b)
{
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 0);
	delay(4);
	(void)slider_i2c_high(b);
	delay(4);
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 1);
	delay(4);
}

static int
slider_i2c_tx(struct slider_i2c_bus *b, uint8_t byte)
{
	int nack;

	for (int i = 7; i >= 0; i--) {
		slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, (byte >> i) & 1);
		delay(4);
		if (slider_i2c_high(b) != 0) {
			return b->fault;
		}
		delay(4);
		slider_i2c_line(b, SLIDER_GPIO_SCL_PIN, 0);
		delay(4);
	}
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 1);
	delay(4);
	if (slider_i2c_high(b) != 0) {
		return b->fault;
	}
	delay(4);
	nack = slider_pin_read(b, SLIDER_GPIO_SDA_PIN, 4) & 1u;
	slider_i2c_line(b, SLIDER_GPIO_SCL_PIN, 0);
	delay(4);
	return nack ? -1 : 0;
}

static int
slider_i2c_rx(struct slider_i2c_bus *b, uint8_t *value, int ack)
{
	uint8_t v = 0;

	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 1);
	for (unsigned i = 0; i < 8; i++) {
		delay(4);
		if (slider_i2c_high(b) != 0) {
			return b->fault;
		}
		delay(4);
		v = (uint8_t)((v << 1) | (slider_pin_read(b, SLIDER_GPIO_SDA_PIN, 4) & 1u));
		slider_i2c_line(b, SLIDER_GPIO_SCL_PIN, 0);
	}
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, !ack);
	delay(4);
	if (slider_i2c_high(b) != 0) {
		return b->fault;
	}
	delay(4);
	slider_i2c_line(b, SLIDER_GPIO_SCL_PIN, 0);
	slider_i2c_line(b, SLIDER_GPIO_SDA_PIN, 1);
	*value = v;
	return 0;
}

/* Perform one AK09970 I2C read/write transaction and restore original GPIO80/81 pin states. */
static int
slider_i2c_transfer(struct slider_i2c_bus *b, uint8_t reg, uint8_t *data, unsigned n, int writing)
{
	int r;

	if (data == NULL || n == 0 || n > 8) {
		return -4;
	}
	b->fault = 0;
	for (unsigned p = 0; p < 2; p++) {
		b->saved_cfg[p] = slider_pin_read(b, p, 0);
		b->saved_data[p] = slider_pin_read(b, p, 4);
	}
	r = slider_i2c_start(b);
	if (r == 0) {
		r = slider_i2c_tx(b, 0x20);
	}
	if (r == 0) {
		r = slider_i2c_tx(b, reg);
	}
	if (!writing) {
		if (r == 0) {
			r = slider_i2c_start(b);
		}
		if (r == 0) {
			r = slider_i2c_tx(b, 0x21);
		}
	}
	for (unsigned i = 0; r == 0 && i < n; i++) {
		r = writing ? slider_i2c_tx(b, data[i]) : slider_i2c_rx(b, &data[i], i + 1 < n);
	}
	slider_i2c_stop(b);
	if (r == 0 && b->fault != 0) {
		r = b->fault;
	}
	for (unsigned p = 0; p < 2; p++) {
		slider_pin_write(b, p, 0, b->saved_cfg[p] & ~0x200u);
		slider_pin_write(b, p, 4, b->saved_data[p]);
		slider_pin_write(b, p, 0, b->saved_cfg[p]);
	}
	return r;
}

static int
slider_abs(int a)
{
	return a < 0 ? -a : a;
}

static int
slider_calibration_valid(const int *c)
{
	int a, b;

	for (unsigned i = 0; i < 9; i++) {
		if (c[i] < -32768 || c[i] > 32767) {
			return 0;
		}
	}
	a = c[0] - c[3];
	b = c[3] - c[6];
	return slider_abs(a) >= 2000 && slider_abs(b) >= 2000 && ((a > 0) == (b > 0));
}

static unsigned
slider_classify_position(const int *c, int x, int y, int z)
{
	static const unsigned positions[3] = { HAKIOS_SLIDER_UP, HAKIOS_SLIDER_MIDDLE, HAKIOS_SLIDER_DOWN };
	int width_up, width_down, sign, v, up, mid, down;
	unsigned index;

	if (!slider_calibration_valid(c)) {
		return 0;
	}
	width_up = slider_abs(c[0] - c[3]) * 6 / 10;
	width_down = slider_abs(c[3] - c[6]) * 6 / 10;
	sign = c[0] > c[6] ? 1 : -1;
	v = x * sign;
	up = c[0] * sign;
	mid = c[3] * sign;
	down = c[6] * sign;
	if (v > mid + width_up && v < up + width_up) {
		index = 0;
	} else if (v > down + width_down && v < up - width_up) {
		index = 1;
	} else if (v > down - width_down && v < mid - width_down) {
		index = 2;
	} else {
		return 0;
	}
	if (slider_abs(z - c[index * 3 + 2]) > 7000 || slider_abs(y - c[index * 3 + 1]) > 7000) {
		return 0;
	}
	return positions[index];
}

static void
slider_sleep_ms(unsigned ms)
{
	static int event;
	uint64_t deadline;

	clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
	assert_wait_deadline((event_t)&event, THREAD_UNINT, deadline);
	thread_block(THREAD_CONTINUE_NULL);
}

static void
slider_worker(__unused void *argument, __unused wait_result_t result)
{
	vm_offset_t tlmm_base = hakios_board()->pins.tlmm;
	struct slider_i2c_bus bus;
	uint8_t id[2] = { 0 }, mode = 0x2a;
	unsigned candidate = 0, failures = 0, samples = 0;
	int error;

	if (tlmm_base == 0) {
		printf("op13-slider: missing pins.tlmm in SoC DTS\n");
		goto done;
	}
	bus.base = ml_io_map(tlmm_base + SLIDER_GPIO_BASE_PIN * 0x1000UL, 0x4000);
	if (bus.base == 0) {
		printf("op13-slider: no map of GPIO80/81 pins\n");
		goto done;
	}
	error = slider_i2c_transfer(&bus, 0, id, 2, 0);
	if (error != 0 || id[0] != 0x48 || id[1] != 0xc1) {
		printf("op13-slider: sensor ID failed error=%d id=%02x%02x; stopped\n", error, id[0], id[1]);
		goto done;
	}
	if (slider_i2c_transfer(&bus, 0x21, &mode, 1, 1) != 0) {
		printf("op13-slider: mode write failed error=%d\n", bus.fault);
		goto done;
	}
	printf("op13-slider: AK09970 ready (id=48c1); 100ms poll, 2-sample debounce\n");
	for (;;) {
		uint8_t b[7] = { 0 };
		int x, y, z;
		unsigned now;

		slider_sleep_ms(100);
		error = slider_i2c_transfer(&bus, 0x17, b, 7, 0);
		if (error != 0) {
			candidate = 0;
			if (++failures >= 5) {
				printf("op13-slider: bus stopped error=%d\n", error);
				break;
			}
			continue;
		}
		failures = 0;
		if (!(b[0] & 1u)) {
			candidate = 0;
			continue;
		}
		x = (int16_t)((b[5] << 8) | b[6]);
		y = (int16_t)((b[3] << 8) | b[4]);
		z = (int16_t)((b[1] << 8) | b[2]);
		now = slider_classify_position(slider_calibration, x, y, z);
		if (slider_probe_mode || samples++ < 3) {
			printf("op13-slider: sample x=%d y=%d z=%d position=%u\n", x, y, z, now);
		}
		if (now != 0 && now == candidate && now != slider_position) {
			slider_position = now;
			printf("op13-slider: position=%u x=%d y=%d z=%d\n", now, x, y, z);
			hakios_touch_post(HAKIOS_SLIDER, now, 0, 0);
		}
		candidate = now;
	}
done:
	thread_terminate(current_thread());
}

/* Start the AK09970 alert slider polling thread when enabled via boot-args and board DTS. */
static void
hakios_op13_slider_init(void)
{
	int enabled = 0, powered = 0, probe = 0;
	char text[128] = { 0 };
	thread_t thread;

	if (!hakios_board_has(HAKIOS_HAS_SLIDER_AK09970)) {
		return;
	}
	PE_parse_boot_argn("slider", &enabled, sizeof(enabled));
	PE_parse_boot_argn("slider_power", &powered, sizeof(powered));
	PE_parse_boot_argn("slider_probe", &probe, sizeof(probe));
	if (enabled != 1 || powered != 1) {
		return;
	}
	slider_probe_mode = probe == 1;
	if (slider_probe_mode) {
		slider_calibration[0] = 3000;
		slider_calibration[3] = 0;
		slider_calibration[6] = -3000;
	} else if (!PE_parse_boot_arg_str("slider_cal", text, sizeof(text)) ||
	    sscanf(text, "%d,%d,%d,%d,%d,%d,%d,%d,%d",
	    &slider_calibration[0], &slider_calibration[1], &slider_calibration[2],
	    &slider_calibration[3], &slider_calibration[4], &slider_calibration[5],
	    &slider_calibration[6], &slider_calibration[7], &slider_calibration[8]) != 9 ||
	    !slider_calibration_valid(slider_calibration)) {
		printf("op13-slider: missing/invalid factory calibration; no GPIO access\n");
		return;
	}
	if (kernel_thread_start(slider_worker, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
