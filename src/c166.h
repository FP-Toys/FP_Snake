/* Infineon C166 / C166S-V2 CPU core (C port of snake_re/java/src/nai/C166.java) */
#ifndef C166_H
#define C166_H

#include <stdint.h>

#define C166_HOST_SEG 0xF0
#define C166_MEM_SIZE (1 << 24)

typedef struct c166 {
	uint8_t *mem;           /* 16 MB + slack */
	int r[16];
	int dpp[4];
	int csp, ip, sp, psw, mdl, mdh, mdc;
	uint32_t icount;
	/* SFRs without special handling, 0xFE00..0xFFFF */
	uint16_t sfr[0x100];
	int ext_n, ext_set, ext_page, ext_val;
	/* error state: set by bad opcodes / traps, stops run() */
	int error;
	char errmsg[64];
	void (*host)(struct c166 *cpu, int seg, int ip);
} c166_t;

int c166_init(c166_t *cpu);
void c166_push(c166_t *cpu, int v);
int c166_pop(c166_t *cpu);
void c166_step(c166_t *cpu);
/* runs until the host segment is reached with csp == stop_seg && ip == stop_ip */
void c166_run(c166_t *cpu, uint32_t max_steps, int stop_seg, int stop_ip);

#endif
