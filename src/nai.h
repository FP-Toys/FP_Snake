/* High-level emulation of the Nokia S30 "NAI" runtime
 * (C port of snake_re/java/src/nai/Runtime.java + Niff.java) */
#ifndef NAI_EMU_H
#define NAI_EMU_H

#include <stdint.h>
#include "c166.h"

#define NAI_W 128
#define NAI_H 128

/* NAI key codes (game handler: 0x10 up, 0x11 down, 0x14 right, 0x15 left) */
enum { NAI_K_UP = 0x10, NAI_K_DOWN = 0x11, NAI_K_RIGHT = 0x14, NAI_K_LEFT = 0x15 };

typedef struct {
	c166_t cpu;
	uint32_t fb[NAI_W * NAI_H];     /* 0xRRGGBB */
	int repaint;
	/* menu overlay (the real phone draws NaiMenu natively) */
	int menu_shown, menu_sel, level_sel;
	const uint16_t *text_shown;     /* text of a TextView item, NULL if none */
	/* time source in ms (set by the platform) */
	uint32_t (*get_ms)(void);
	int verbose;
} nai_t;

extern nai_t nai;

/* returns 0 on success; err receives a message on failure */
int nai_init(const uint8_t *data, int len, const char *record_file, char *err, int errlen);
void nai_start(void);
void nai_paint(void);
void nai_key(int code, int down);
void nai_tick(void);
/* app vt4 (Pause): what the phone does when the game is interrupted */
void nai_pause(void);

/* menu UI */
int nai_menu_count(void);
/* copies the label of item i as ASCII (non-ASCII -> '?') */
void nai_menu_label(int i, char *out, int outlen);
void nai_menu_title(char *out, int outlen);
int nai_level_active(void);
int nai_level_count(void);
/* returns 1 if an action was triggered */
int nai_menu_select(void);
void nai_menu_back(void);
/* 1 when the root menu is shown with nothing open on top of it */
int nai_menu_at_root(void);

/* ASCII copy of a UCS-2 string */
void nai_ucs2_ascii(const uint16_t *s, char *out, int outlen);

#endif
