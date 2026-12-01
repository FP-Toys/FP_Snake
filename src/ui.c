/* Screen output and menu UI for the NAI emulator.
 * The menu is a stand-in for the phone's native NaiMenu screen
 * (ported from snake_re/java/src/nai/Main.java). */
#include <string.h>
#include "nai.h"
#include "ui.h"

static const uint8_t font_data[] = {
#include "font8x16.h"
};
#define FONT_W 8
#define FONT_H 16

#define RGB565(r, g, b) (((r) >> 3) << 11 | ((g) >> 2) << 5 | (b) >> 3)

enum {
	COL_BG = RGB565(0x10, 0x10, 0x18),
	COL_TITLE = RGB565(0xB0, 0x18, 0x18),
	COL_SEL = RGB565(0x30, 0x60, 0xC0),
	COL_TEXT = 0xFFFF,
	COL_HINT = RGB565(0x90, 0x90, 0x90)
};

static void fill(uint16_t *fb, int w, int h, int x0, int y0, int rw, int rh, uint16_t c) {
	int x, y;
	if (x0 < 0) rw += x0, x0 = 0;
	if (y0 < 0) rh += y0, y0 = 0;
	if (x0 + rw > w) rw = w - x0;
	if (y0 + rh > h) rh = h - y0;
	for (y = y0; y < y0 + rh; y++)
		for (x = x0; x < x0 + rw; x++) fb[y * w + x] = c;
}

static int text(uint16_t *fb, int w, int h, int x, int y, const char *s, uint16_t c) {
	for (; *s; s++, x += FONT_W) {
		unsigned ch = (uint8_t)*s, gx, gy;
		const uint8_t *bm;
		if (ch < 0x20 || ch >= 0x80) ch = '?';
		bm = font_data + (ch - 0x20) * FONT_H;
		if (x + FONT_W > w) break;
		for (gy = 0; gy < FONT_H; gy++) {
			int yy = y + gy;
			if (yy < 0 || yy >= h) continue;
			for (gx = 0; gx < FONT_W; gx++)
				if (bm[gy] & (0x80 >> gx)) fb[yy * w + x + gx] = c;
		}
	}
	return x;
}

static void text_center(uint16_t *fb, int w, int h, int y, const char *s, uint16_t c) {
	int n = strlen(s), x = (w - n * FONT_W) / 2;
	text(fb, w, h, x < 0 ? 0 : x, y, s, c);
}

/* word-wrapped text, returns the next y */
static int text_wrap(uint16_t *fb, int w, int h, int x, int y, const char *s, uint16_t c) {
	int cols = (w - 2 * x) / FONT_W;
	char line[64];
	while (*s) {
		int n = 0, brk = -1;
		while (s[n] && s[n] != '\n' && n < cols) {
			if (s[n] == ' ') brk = n;
			n++;
		}
		if (s[n] && s[n] != '\n' && s[n] != ' ' && brk > 0) n = brk;
		if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
		memcpy(line, s, n); line[n] = 0;
		text(fb, w, h, x, y, line, c);
		y += FONT_H + 2;
		s += n;
		while (*s == ' ' || *s == '\n') s++;
	}
	return y;
}

static void menu_key(int c) {
	int n;
	if (c == UI_BACK) { nai_menu_back(); return; }
	if (c == '5') c = UI_SELECT;
	if (nai.text_shown) { if (c == UI_SELECT) nai.text_shown = NULL; return; }
	if (nai_level_active()) {
		n = nai_level_count();
		if (n <= 0) return;
		if (c == NAI_K_UP || c == '2') nai.level_sel = (nai.level_sel + 3 * n - 3) % n;
		else if (c == NAI_K_DOWN || c == '8') nai.level_sel = (nai.level_sel + 3) % n;
		else if (c == NAI_K_LEFT || c == '4') nai.level_sel = (nai.level_sel + n - 1) % n;
		else if (c == NAI_K_RIGHT || c == '6') nai.level_sel = (nai.level_sel + 1) % n;
		else if (c == UI_SELECT) nai_menu_select();
		return;
	}
	n = nai_menu_count();
	if (n == 0) return;
	if (c == NAI_K_UP || c == '2') nai.menu_sel = (nai.menu_sel + n - 1) % n;
	else if (c == NAI_K_DOWN || c == '8') nai.menu_sel = (nai.menu_sel + 1) % n;
	else if (c == UI_SELECT) nai_menu_select();
}

void ui_event(int key, int down) {
	if (nai.menu_shown) {
		if (down) menu_key(key);
		return;
	}
	if (key == UI_BACK) { if (down) nai_pause(); return; }
	if (key == UI_SELECT) key = '5';
	nai_key(key, down);
}

static void render_menu(uint16_t *fb, int w, int h) {
	char buf[64];
	int i, n, lh = FONT_H + 6, top = FONT_H + 8;
	fill(fb, w, h, 0, 0, w, h, COL_BG);
	fill(fb, w, h, 0, 0, w, top - 2, COL_TITLE);
	nai_menu_title(buf, sizeof(buf));
	text(fb, w, h, 6, 3, buf, COL_TEXT);
	if (nai_level_active()) {
		int cols = 3, cw = (w - 8) / cols, ch = 2 * FONT_H + 10;
		n = nai_level_count();
		for (i = 0; i < n; i++) {
			int x = 4 + (i % cols) * cw, y = top + 4 + (i / cols) * ch;
			buf[0] = '1' + i % 9; buf[1] = 0;
			if (i >= 9) { buf[0] = '1'; buf[1] = '0' + (i + 1) % 10; buf[2] = 0; }
			if (i == nai.level_sel) fill(fb, w, h, x + 1, y, cw - 2, ch - 2, COL_SEL);
			text(fb, w, h, x + (cw - (int)strlen(buf) * FONT_W) / 2, y + (ch - FONT_H) / 2 - 1, buf, COL_TEXT);
		}
	} else if (nai.text_shown) {
		static char tb[1024];
		nai_ucs2_ascii(nai.text_shown, tb, sizeof(tb));
		text_wrap(fb, w, h, 6, top + 4, tb, COL_TEXT);
		text_center(fb, w, h, h - FONT_H - 2, "Select = back", COL_HINT);
	} else {
		n = nai_menu_count();
		for (i = 0; i < n; i++) {
			int y = top + i * lh;
			if (y + lh > h - FONT_H - 4) break;
			nai_menu_label(i, buf, sizeof(buf));
			if (i == nai.menu_sel) fill(fb, w, h, 2, y, w - 4, lh, COL_SEL);
			text(fb, w, h, 8, y + (lh - FONT_H) / 2, buf, COL_TEXT);
		}
		text_center(fb, w, h, h - FONT_H - 2, "Select          Back", COL_HINT);
	}
}

static void render_game(uint16_t *fb, int w, int h) {
	int size = w < h ? w : h, ox = (w - size) / 2, oy = (h - size) / 2, x, y;
	uint16_t xmap[512];
	if (oy > 0) {
		fill(fb, w, h, 0, 0, w, oy, 0);
		fill(fb, w, h, 0, oy + size, w, h - oy - size, 0);
		if (h - oy - size >= FONT_H + 2)
			text_center(fb, w, h, h - FONT_H - 4, "2/4/6/8 move, 5 select", COL_HINT);
	}
	if (ox > 0) {
		fill(fb, w, h, 0, 0, ox, h, 0);
		fill(fb, w, h, ox + size, 0, w - ox - size, h, 0);
	}
	for (x = 0; x < size && x < 512; x++) xmap[x] = x * NAI_W / size;
	for (y = 0; y < size; y++) {
		const uint32_t *src = nai.fb + (y * NAI_H / size) * NAI_W;
		uint16_t *dst = fb + (oy + y) * w + ox;
		for (x = 0; x < size; x++) {
			uint32_t c = src[xmap[x]];
			dst[x] = (c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x001F);
		}
	}
}

void ui_render(uint16_t *fb, int w, int h) {
	if (nai.menu_shown) render_menu(fb, w, h);
	else render_game(fb, w, h);
}

void ui_error(uint16_t *fb, int w, int h, const char *msg) {
	fill(fb, w, h, 0, 0, w, h, COL_BG);
	fill(fb, w, h, 0, 0, w, FONT_H + 6, COL_TITLE);
	text(fb, w, h, 6, 3, "Emulation stopped", COL_TEXT);
	text_wrap(fb, w, h, 6, FONT_H + 12, msg, COL_TEXT);
}
