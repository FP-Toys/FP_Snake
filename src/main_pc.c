/* Headless PC test for the NAI emulator (same idea as `snake.jar --test`):
 *   nai_test game.bin seconds [ms:key ...]
 * key: up down left right sel back or a digit; frames are written to frames/fNNNNN.ppm */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nai.h"
#include "ui.h"

#define SW 240
#define SH 320

static uint32_t fake_ms;
static uint32_t get_ms(void) { return fake_ms; }
static uint16_t screen[SW * SH];

static void save_ppm(const char *fn) {
	FILE *f = fopen(fn, "wb");
	int i;
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", SW, SH);
	for (i = 0; i < SW * SH; i++) {
		unsigned c = screen[i];
		fputc((c >> 11) << 3, f); fputc((c >> 5 & 63) << 2, f); fputc((c & 31) << 3, f);
	}
	fclose(f);
}

static int key_code(const char *k) {
	if (!strcmp(k, "up")) return NAI_K_UP;
	if (!strcmp(k, "down")) return NAI_K_DOWN;
	if (!strcmp(k, "left")) return NAI_K_LEFT;
	if (!strcmp(k, "right")) return NAI_K_RIGHT;
	if (!strcmp(k, "sel")) return UI_SELECT;
	if (!strcmp(k, "back")) return UI_BACK;
	return (uint8_t)k[0];
}

int main(int argc, char **argv) {
	FILE *f;
	uint8_t *data;
	long len;
	char err[128];
	double secs;
	uint32_t last_save = 0, end;
	int frames = 0, i;
	clock_t c0;

	if (argc < 3) { fprintf(stderr, "usage: %s game.bin seconds [ms:key ...]\n", argv[0]); return 1; }
	f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
	data = malloc(len);
	if (fread(data, 1, len, f) != (size_t)len) return 1;
	fclose(f);
	secs = atof(argv[2]);
	nai.get_ms = get_ms;
	nai.verbose = getenv("NAI_VERBOSE") != NULL;
	if (nai_init(data, len, "test_records.dat", err, sizeof(err))) { printf("init failed: %s\n", err); return 1; }
	nai_start();
	c0 = clock();
	end = (uint32_t)(secs * 1000);
	for (fake_ms = 0; fake_ms < end; fake_ms += 5) {
		for (i = 3; i < argc; i++) {
			char *colon = strchr(argv[i], ':');
			int k;
			if (!colon || (uint32_t)atoi(argv[i]) != fake_ms) continue;
			k = key_code(colon + 1);
			printf("[%u ms] key %s (menu=%d)\n", fake_ms, colon + 1, nai.menu_shown);
			ui_event(k, 1); ui_event(k, 0);
		}
		nai_tick();
		if (nai.repaint) { nai_paint(); frames++; }
		if (nai.cpu.error) { printf("CPU error: %s\n", nai.cpu.errmsg); break; }
		if (fake_ms - last_save >= 500 || fake_ms == 0) {
			char fn[64];
			ui_render(screen, SW, SH);
			sprintf(fn, "frames/f%05u.ppm", fake_ms);
			save_ppm(fn);
			last_save = fake_ms;
		}
	}
	printf("frames=%d instructions=%u cpu=%.2fs menu=%d items=%d\n", frames, nai.cpu.icount,
			(double)(clock() - c0) / CLOCKS_PER_SEC, nai.menu_shown, nai_menu_count());
	for (i = 0; i < nai_menu_count(); i++) {
		char b[64];
		nai_menu_label(i, b, sizeof(b));
		printf("  item %d: %s\n", i, b);
	}
	return 0;
}
