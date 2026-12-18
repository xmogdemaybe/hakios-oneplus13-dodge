/* Part of the loader (included by loader.c, not compiled alone): what the loader says, on the screen and into its log; the caches. */
/*
 * Set once the loader takes commands over USB: its log travels that way, and
 * the screen is left to the kernel (and to "oem screenshot").
 */
static int screen_quiet;

enum {
	EFI_TEXT_LIGHTGRAY = 7,
	EFI_TEXT_LIGHTGREEN = 10,
	EFI_TEXT_LIGHTCYAN = 11,
	EFI_TEXT_YELLOW = 14,
	EFI_TEXT_BLACK = 0,
};

#include "banner_art.h"

#define EFI_TEXT_ATTRIBUTE(fg, bg) ((fg) | ((bg) << 4))

static void print(const char *fmt, ...);

static void
console_attribute(uint64_t attribute)
{
	if (ST->con_out != NULL && ST->con_out->set_attribute != NULL) {
		ST->con_out->set_attribute(ST->con_out, attribute);
	}
}

static void
console_raw_puts(const char *s)
{
	char16 buf[64];
	int n = 0;

	if (ST->con_out == NULL) {
		return;
	}
	for (; *s != 0; s++) {
		if (*s == '\n') {
			if (n >= 61) {
				buf[n] = 0;
				ST->con_out->output_string(ST->con_out, buf);
				n = 0;
			}
			buf[n++] = '\r';
			buf[n++] = '\n';
		} else {
			buf[n++] = (char16)(uint8_t)*s;
			if (n >= 62) {
				buf[n] = 0;
				ST->con_out->output_string(ST->con_out, buf);
				n = 0;
			}
		}
	}
	if (n > 0) {
		buf[n] = 0;
		ST->con_out->output_string(ST->con_out, buf);
	}
}

static uint64_t con_cols = 80, con_rows = 25, con_menu_row = 20;

static void
console_pad(uint64_t n)
{
	char spaces[64];
	while (n > 0) {
		uint64_t k = n > 63 ? 63 : n;
		for (uint64_t i = 0; i < k; i++) {
			spaces[i] = ' ';
		}
		spaces[k] = 0;
		console_raw_puts(spaces);
		n -= k;
	}
}

static void
console_banner(void)
{
	if (ST->con_out != NULL && ST->con_out->query_mode != NULL &&
	    ST->con_out->set_mode != NULL && ST->con_out->mode != NULL &&
	    ST->con_out->mode->max_mode > 0) {
		uint64_t best_m = 0, best_area = 0, best_c = 80, best_r = 25;
		for (uint64_t m = 0; m < (uint64_t)ST->con_out->mode->max_mode; m++) {
			uint64_t c = 0, r = 0;
			if (!EFI_ERROR(ST->con_out->query_mode(ST->con_out, m, &c, &r)) && c * r >= best_area) {
				best_area = c * r;
				best_m = m;
				best_c = c;
				best_r = r;
			}
		}
		if (best_area > 0 && !EFI_ERROR(ST->con_out->set_mode(ST->con_out, best_m))) {
			con_cols = best_c;
			con_rows = best_r;
		}
	}
	if (ST->con_out != NULL && ST->con_out->enable_cursor != NULL) {
		ST->con_out->enable_cursor(ST->con_out, 0);
	}
	if (ST->con_out != NULL && ST->con_out->clear_screen != NULL) {
		ST->con_out->clear_screen(ST->con_out);
	}
	uint64_t pad = con_cols > BANNER_ART_W ? (con_cols - BANNER_ART_W) / 2 : 0;
	uint64_t box_pad = con_cols > 56 ? (con_cols - 56) / 2 : 0;
	uint64_t top_pad = con_rows > BANNER_ART_H + 16 ? 2 : 0;
	for (uint64_t i = 0; i < top_pad; i++) {
		console_raw_puts("\n");
	}
	for (int y = 0; y < BANNER_ART_H; y++) {
		char run[BANNER_ART_W + 1];
		int x = 0;
		console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
		console_pad(pad);
		while (x < BANNER_ART_W) {
			uint8_t attr = banner_art_attr[y][x];
			int n = 0;
			while (x < BANNER_ART_W && banner_art_attr[y][x] == attr) {
				run[n++] = banner_art_ch[y][x++];
			}
			run[n] = 0;
			console_attribute(attr);
			console_raw_puts(run);
		}
		console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
		console_raw_puts("\n");
	}
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTCYAN, EFI_TEXT_BLACK));
	console_pad(box_pad);
	console_raw_puts("+------------------------------------------------------+\n");
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_YELLOW, EFI_TEXT_BLACK));
	console_pad(box_pad);
	console_raw_puts("|  HakiOS  /  OnePlus 13 (dodge)                       |\n");
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTCYAN, EFI_TEXT_BLACK));
	console_pad(box_pad);
	console_raw_puts("+------------------------------------------------------+\n");
#ifdef HAKIOS_GIT_REV
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
	console_pad(box_pad);
	console_raw_puts("  build: " HAKIOS_GIT_REV "\n");
#endif
	con_menu_row = top_pad + BANNER_ART_H + 5;
	if (con_rows > 6 && con_menu_row > con_rows - 6) {
		con_menu_row = con_rows - 6;
	}
}

static void
console_progress(uint64_t done, uint64_t total, uint64_t elapsed_ms)
{
	char bar[35], info[96];
	uint64_t pct = total > 0 ? (done * 100) / total : 0;
	uint64_t filled = (pct * 32) / 100;
	uint64_t mb_done = done >> 20, mb_tot = total >> 20;
	uint64_t rate_tenths = (elapsed_ms > 0 && done > 0) ? (done * 10000ULL) / (elapsed_ms * (1ULL << 20)) : 0;
	uint64_t eta_s = (elapsed_ms > 0 && done > 0 && done < total) ? ((total - done) * elapsed_ms) / (done * 1000ULL) : 0;

	if (filled > 32) {
		filled = 32;
	}
	bar[0] = '[';
	for (uint64_t i = 0; i < 32; i++) {
		bar[1 + i] = i < filled ? '#' : '-';
	}
	bar[33] = ']';
	bar[34] = 0;

	format_into(info, sizeof(info), " %d%%  %d/%d MB  %d.%d MB/s  ETA %ds    ",
	    (int)pct, (int)mb_done, (int)mb_tot, (int)(rate_tenths / 10), (int)(rate_tenths % 10), (int)eta_s);
	uint64_t info_len = 0;
	while (info[info_len] != 0) {
		info_len++;
	}
	uint64_t total_len = 34 + info_len;
	uint64_t bar_pad = con_cols > total_len ? (con_cols - total_len) / 2 : 0;

	if (ST->con_out != NULL && ST->con_out->set_cursor_position != NULL && con_rows > 2) {
		ST->con_out->set_cursor_position(ST->con_out, 0, con_rows - 1);
	} else {
		console_raw_puts("\r");
	}
	console_pad(bar_pad);
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGREEN, EFI_TEXT_BLACK));
	console_raw_puts(bar);
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_YELLOW, EFI_TEXT_BLACK));
	console_raw_puts(info);
	console_attribute(EFI_TEXT_ATTRIBUTE(EFI_TEXT_LIGHTGRAY, EFI_TEXT_BLACK));
}

static int log_truncated;

static void
log_reset(void)
{
	log_len = 0;
	log_truncated = 0;
}

static void
put_char(char c)
{
	static int line_start = 1;
	char16 w[3] = { 0, 0, 0 };

	if (log_len < sizeof(log_buf) - 1) {
		log_buf[log_len++] = c;
	} else if (!log_truncated) {
		static const char marker[] = "\n[log truncated]\n";
		size_t mlen = sizeof(marker) - 1;
		if (sizeof(log_buf) - 1 >= mlen) {
			memcpy(log_buf + sizeof(log_buf) - 1 - mlen, marker, mlen);
		}
		log_truncated = 1;
	}
	if (ST->con_out != NULL && !screen_quiet) {
		if (c == '\n') {
			w[0] = '\r', w[1] = '\n';
			ST->con_out->output_string(ST->con_out, w);
			line_start = 1;
		} else {
			if (line_start && c != '\r') {
				uint64_t pad = con_cols > 56 ? (con_cols - 56) / 2 : 0;
				console_pad(pad);
				line_start = 0;
			}
			w[0] = (char16)(uint8_t)c;
			ST->con_out->output_string(ST->con_out, w);
		}
	}
}

static void
console_put(char c, void *unused)
{
	(void)unused;
	put_char(c);
}

/* onto the screen and into the log: the subset of printf format_with() knows */
static void
print(const char *fmt, ...)
{
	__builtin_va_list ap;

	__builtin_va_start(ap, fmt);
	format_with(console_put, NULL, fmt, ap);
	__builtin_va_end(ap);
}

#define READ_SYSREG(name) ({ uint64_t _v; __asm__ volatile ("mrs %0, " #name : "=r" (_v)); _v; })

/*
 * Write back and drop cached copies of a range. Required for memory the
 * kernel will touch with the MMU (and so the data cache) off: its early code
 * builds page tables that way, and a stale cached copy of those pages would
 * be what the table walker sees once caches are turned on again.
 */
static void
flush_dcache(uint64_t start, uint64_t end)
{
	uint64_t line = 4ULL << ((READ_SYSREG(CTR_EL0) >> 16) & 0xF);
	for (uint64_t p = start & ~(line - 1); p < end; p += line) {
		__asm__ volatile ("dc civac, %0" : : "r" (p) : "memory");
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
clean_dcache(uint64_t start, uint64_t end)
{
	uint64_t line = 4ULL << ((READ_SYSREG(CTR_EL0) >> 16) & 0xF);
	for (uint64_t p = start & ~(line - 1); p < end; p += line) {
		__asm__ volatile ("dc cvac, %0" : : "r" (p) : "memory");
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}
