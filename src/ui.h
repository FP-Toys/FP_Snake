/* Screen output and menu UI for the NAI emulator (shared by the phone and the PC test) */
#ifndef UI_H
#define UI_H

#include <stdint.h>

/* keys: NAI key codes (0x10 up, 0x11 down, 0x14 right, 0x15 left, ASCII digits, '*', '#')
 * plus two host-side keys */
enum { UI_SELECT = 0x100, UI_BACK = 0x101 };

void ui_event(int key, int down);
/* draws the current screen into an RGB565 framebuffer */
void ui_render(uint16_t *fb, int w, int h);
/* draws an error message */
void ui_error(uint16_t *fb, int w, int h, const char *msg);

#endif
