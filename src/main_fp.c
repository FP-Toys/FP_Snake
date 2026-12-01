/* NAI emulator for feature phones running FPDoom's runtime (UMS9117 / SC6531).
 * Usage (libc_server): libc_server -- [fpdoom options] nai [game.bin]
 * The game file (default snake_niff.bin) and the high-score file are read from the
 * libc_server working directory. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syscode.h"
#include "nai.h"
#include "ui.h"

void lcd_appinit(void) {
	struct sys_display *disp = &sys_data.display;
	disp->w2 = disp->w1;
	disp->h2 = disp->h1;
}

void keytrn_init(void) {
	uint8_t keymap[64];
	int i;
	sys_getkeymap(keymap);
	for (i = 0; i < 64; i++) {
		sys_data.keytrn[0][i] = keymap[i];
		sys_data.keytrn[1][i] = keymap[i] | 1 << 15;
	}
}

#define X(num, name) KEYPAD_##name = num,
enum { KEYPAD_ENUM(X) };
#undef X

static int map_key(int k) {
	switch (k & 0x7fff) {
	case KEYPAD_UP: return NAI_K_UP;
	case KEYPAD_DOWN: return NAI_K_DOWN;
	case KEYPAD_LEFT: return NAI_K_LEFT;
	case KEYPAD_RIGHT: return NAI_K_RIGHT;
	case KEYPAD_CENTER: case KEYPAD_LSOFT: return UI_SELECT;
	case KEYPAD_RSOFT: return UI_BACK;
	case KEYPAD_STAR: return '*';
	case KEYPAD_HASH: return '#';
	}
	k &= 0x7fff;
	if (k >= KEYPAD_0 && k <= KEYPAD_9) return '0' + k - KEYPAD_0;
	return -1;
}

static uint32_t t0;
static uint32_t get_ms(void) { return sys_timer_ms() - t0; }

int main(int argc, char **argv) {
	const char *fn = argc > 1 ? argv[1] : "snake_niff.bin";
	struct sys_display *disp = &sys_data.display;
	int w = disp->w2, h = disp->h2;
	uint8_t *mem, *data;
	uint16_t *fb;
	long len;
	FILE *f;
	char err[128];
	uint32_t last_show = 0;

	t0 = sys_timer_ms();
	nai.get_ms = get_ms;

	mem = malloc(w * h * 2 + 31);
	fb = (uint16_t*)(((intptr_t)mem + 31) & ~31);
	memset(fb, 0, w * h * 2);
	sys_framebuffer(fb);
	sys_start();

	f = fopen(fn, "rb");
	if (!f) {
		snprintf(err, sizeof(err), "cannot open %s", fn);
		goto fail;
	}
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	data = malloc(len);
	if (!data || fread(data, 1, len, f) != (size_t)len) {
		fclose(f);
		snprintf(err, sizeof(err), "cannot read %s", fn);
		goto fail;
	}
	fclose(f);
	printf("%s: %ld bytes\n", fn, len);

	if (nai_init(data, len, "snake_records.dat", err, sizeof(err))) goto fail;
	nai_start();

	for (;;) {
		int type, key;
		uint32_t now;
		while ((type = sys_event(&key)) != EVENT_END) {
			if (type == EVENT_QUIT) return 0;
			if (type == EVENT_KEYDOWN || type == EVENT_KEYUP) {
				int k = map_key(key);
				if (k >= 0) ui_event(k, type == EVENT_KEYDOWN);
			}
		}
		nai_tick();
		if (nai.repaint) nai_paint();
		if (nai.cpu.error) {
			snprintf(err, sizeof(err), "%s", nai.cpu.errmsg);
			goto fail;
		}
		now = get_ms();
		if (now - last_show >= 20) {
			sys_wait_refresh();
			ui_render(fb, w, h);
			sys_start_refresh();
			last_show = now;
		} else sys_wait_ms(1);
	}

fail:
	printf("error: %s\n", err);
	sys_wait_refresh();
	ui_error(fb, w, h, err);
	sys_start_refresh();
	for (;;) {
		int type, key;
		type = sys_event(&key);
		if (type == EVENT_QUIT) break;
		if (type == EVENT_END) sys_wait_ms(20);
	}
	return 1;
}
