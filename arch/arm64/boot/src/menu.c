/* Part of the loader (included by loader.c, not compiled alone): non-blocking SPMI v7 button menu below the banner. */
/* ------------------------------------------------------------------------ */

#define MENU_SPMI_CORE      0x0c400000UL
#define MENU_SPMI_OBSERVER  0x0c440000UL
#define MENU_SPMI_V7_CH_OFF 0x2000UL
#define MENU_SPMI_V7_STRIDE 0x20UL
#define MENU_SPMI_MAX_CH    1024u

#define MENU_PON_ID         0x013u
#define MENU_GPIO6_ID       0x18du

#define MENU_KEY_PWR        (1u << 0)
#define MENU_KEY_VOL_UP     (1u << 1)
#define MENU_KEY_VOL_DN     (1u << 2)

static int menu_spmi_ok;
static uint32_t menu_pon_ch, menu_gpio_ch;
static uint8_t menu_pon_kpdpwr = 0x80, menu_pon_resin = 0x40;
static int menu_sel;
static int menu_last_usb = -1;
static uint32_t menu_boot_held, menu_prev_raw, menu_stable;
static uint64_t menu_last_poll;

static int
menu_va_readable(uint64_t va)
{
	uint64_t par;

	__asm__ volatile ("at s1e1r, %1\nisb\nmrs %0, par_el1" : "=r" (par) : "r" (va) : "memory");
	return (par & 1ULL) == 0;
}

static int
menu_spmi_read_byte(uint32_t ch, uint8_t reg, uint8_t *out)
{
	uint64_t base = MENU_SPMI_OBSERVER + (uint64_t)ch * MENU_SPMI_V7_STRIDE;
	uint64_t freq = READ_SYSREG(CNTFRQ_EL0);
	uint64_t limit = freq > 0 ? (freq / 500ULL) : 40000ULL; /* 2 ms */

	for (int attempt = 0; attempt < 3; attempt++) {
		uint64_t t0 = READ_SYSREG(CNTVCT_EL0);

		*(volatile uint32_t *)(uintptr_t)(base + 0x00) = (1u << 27) | ((uint32_t)reg << 4);
		__asm__ volatile ("dsb sy" ::: "memory");
		for (;;) {
			uint32_t st = *(volatile uint32_t *)(uintptr_t)(base + 0x08);
			if (st & 0x1u) {
				if ((st & 0xeu) == 0) {
					*out = (uint8_t)(*(volatile uint32_t *)(uintptr_t)(base + 0x18) & 0xffu);
					return 1;
				}
				if (st & 0x8u) {
					break; /* STATUS_DROPPED: retry */
				}
				return 0;
			}
			if (READ_SYSREG(CNTVCT_EL0) - t0 >= limit) {
				break;
			}
		}
	}
	return 0;
}

static int
menu_read_keys_raw(uint32_t *out_keys)
{
	uint8_t pon_rt = 0, gpio_rt = 0;
	uint32_t keys = 0;

	if (!menu_spmi_ok) {
		return 0;
	}
	if (!menu_spmi_read_byte(menu_pon_ch, 0x10, &pon_rt) ||
	    !menu_spmi_read_byte(menu_gpio_ch, 0x10, &gpio_rt)) {
		return 0;
	}
	if (pon_rt & menu_pon_kpdpwr) {
		keys |= MENU_KEY_PWR;
	}
	if (pon_rt & menu_pon_resin) {
		keys |= MENU_KEY_VOL_UP;
	}
	if ((gpio_rt & 0x01u) == 0) {
		keys |= MENU_KEY_VOL_DN;
	}
	*out_keys = keys;
	return 1;
}

static void
menu_draw_line(uint64_t row, uint64_t attr, const char *text)
{
	uint64_t box_pad = con_cols > 56 ? (con_cols - 56) / 2 : 0;
	uint64_t len = 0;

	if (ST->con_out == NULL || ST->con_out->set_cursor_position == NULL || row >= con_rows - 1) {
		return;
	}
	while (text[len] != 0) {
		len++;
	}
	ST->con_out->set_cursor_position(ST->con_out, 0, row);
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
	console_pad(box_pad);
	console_attribute(attr);
	console_raw_puts(text);
	if (len < 56) {
		console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
		console_pad(56 - len);
	}
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
}

static void
menu_redraw(const char *status)
{
	char hdr[64];

	if (ST->con_out == NULL || ST->con_out->set_cursor_position == NULL || con_rows < 8) {
		return;
	}
	menu_last_usb = usb_connected;
	format_into(hdr, sizeof(hdr), "  [ Vol+/-: select   Power: ok ]   USB: %s",
	    usb_connected ? "connected" : "waiting");
	menu_draw_line(con_menu_row + 0, EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTCYAN, EFI_TEXT_BLACK), hdr);
	menu_draw_line(con_menu_row + 1,
	    EFI_TEXT_ATTRIBUTE(menu_sel == 0 ? EFI_TEXT_YELLOW : EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK),
	    menu_sel == 0 ? "  > [1] Reboot to Android" : "    [1] Reboot to Android");
	menu_draw_line(con_menu_row + 2,
	    EFI_TEXT_ATTRIBUTE(menu_sel == 1 ? EFI_TEXT_YELLOW : EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK),
	    menu_sel == 1 ? "  > [2] Reset USB" : "    [2] Reset USB");
	if (status != NULL) {
		char st_line[64];
		format_into(st_line, sizeof(st_line), "  %s", status);
		menu_draw_line(con_menu_row + 3, EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGREEN, EFI_TEXT_BLACK), st_line);
	}
}

static void
menu_init(void)
{
	menu_spmi_ok = 0;
	menu_sel = 0;
	menu_last_usb = -1;
	menu_last_poll = READ_SYSREG(CNTVCT_EL0);

	if (PLAT != NULL && str_eq(PLAT->name, "dodge") &&
	    menu_va_readable(MENU_SPMI_CORE) && menu_va_readable(MENU_SPMI_OBSERVER)) {
		uint32_t ver = *(volatile uint32_t *)(uintptr_t)MENU_SPMI_CORE;
		uint32_t nch = (*(volatile uint32_t *)(uintptr_t)(MENU_SPMI_CORE + 0x04)) & 0x7ffu;
		int found_pon = 0, found_gpio = 0;

		if (ver >= 0x70000000u && ver < 0x80000000u && nch > 0 && nch <= MENU_SPMI_MAX_CH) {
			for (uint32_t ch = 0; ch < nch; ch++) {
				uint32_t w = *(volatile uint32_t *)(uintptr_t)(MENU_SPMI_CORE + MENU_SPMI_V7_CH_OFF + 4 * ch);
				uint32_t id = (w >> 8) & 0xfffu;
				if (w == 0) {
					continue;
				}
				if (id == MENU_PON_ID && !found_pon) {
					menu_pon_ch = ch;
					found_pon = 1;
				} else if (id == MENU_GPIO6_ID && !found_gpio) {
					menu_gpio_ch = ch;
					found_gpio = 1;
				}
			}
		}
		if (found_pon && found_gpio) {
			uint8_t ptype = 0, psub = 0;
			if (menu_spmi_read_byte(menu_pon_ch, 0x04, &ptype) &&
			    menu_spmi_read_byte(menu_pon_ch, 0x05, &psub) && ptype == 0x01) {
				if (psub == 0x09) {
					menu_pon_kpdpwr = 0x80;
					menu_pon_resin = 0x40;
				} else {
					menu_pon_kpdpwr = 0x01;
					menu_pon_resin = 0x02;
				}
				menu_spmi_ok = 1;
				menu_boot_held = 0;
				(void)menu_read_keys_raw(&menu_boot_held);
				menu_prev_raw = menu_boot_held;
				menu_stable = menu_boot_held;
				print("menu: SPMI v7 ready (pon=%d gpio=%d sub=%x)\n",
				    (uint64_t)menu_pon_ch, (uint64_t)menu_gpio_ch, (uint64_t)psub);
			}
		}
	}
	menu_redraw(menu_spmi_ok ? "" : "keys unavailable; USB fastboot ready");
}

static void
menu_poll(void)
{
	uint64_t now = READ_SYSREG(CNTVCT_EL0), freq = READ_SYSREG(CNTFRQ_EL0);
	uint32_t raw = 0, pressed;

	if (usb_connected != menu_last_usb) {
		menu_redraw(usb_connected ? "USB connected" : "USB disconnected");
	}
	if (!menu_spmi_ok || freq == 0 || now - menu_last_poll < freq / 100) {
		return;
	}
	menu_last_poll = now;
	if (!menu_read_keys_raw(&raw)) {
		return;
	}
	menu_boot_held &= raw;
	if (raw != menu_prev_raw) {
		menu_prev_raw = raw;
		return;
	}
	pressed = raw & ~menu_stable & ~menu_boot_held;
	menu_stable = raw;
	if (pressed == 0) {
		return;
	}
	host_last_cmd = now;
	if (pressed & (MENU_KEY_VOL_UP | MENU_KEY_VOL_DN)) {
		menu_sel ^= 1;
		menu_redraw(NULL);
		return;
	}
	if (pressed & MENU_KEY_PWR) {
		if (menu_sel == 0) {
			menu_redraw("rebooting to Android...");
			BS->stall(100000);
			psci_system_reset();
		} else {
			menu_redraw("resetting USB...");
			int ok = usb_reinit();
			menu_redraw(ok ? "USB reset ok (waiting host)" : "USB reset failed");
		}
	}
}
