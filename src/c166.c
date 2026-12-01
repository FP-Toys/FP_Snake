/* Infineon C166 / C166S-V2 CPU core (C port of snake_re/java/src/nai/C166.java) */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "c166.h"

enum { N_ = 1, C_ = 2, V_ = 4, Z_ = 8, E_ = 16, FLAGS = 31 };

static inline int s16(int v) { return (int16_t)v; }
static inline int s8(int v) { return (int8_t)v; }

int c166_init(c166_t *cpu) {
	memset(cpu, 0, sizeof(*cpu));
	cpu->mem = calloc(C166_MEM_SIZE + 16, 1);
	if (!cpu->mem) return -1;
	cpu->dpp[0] = 0; cpu->dpp[1] = 1; cpu->dpp[2] = 2; cpu->dpp[3] = 3;
	cpu->sp = 0xFC00;
	return 0;
}

static void cpu_fail(c166_t *cpu, const char *msg, int a, int b) {
	if (cpu->error) return;
	cpu->error = 1;
	snprintf(cpu->errmsg, sizeof(cpu->errmsg), msg, a, b);
}

/* ---------------- SFRs ---------------- */
static int sfr_read(c166_t *cpu, int a) {
	switch (a) {
	case 0xFE00: return cpu->dpp[0];
	case 0xFE02: return cpu->dpp[1];
	case 0xFE04: return cpu->dpp[2];
	case 0xFE06: return cpu->dpp[3];
	case 0xFE08: return cpu->csp;
	case 0xFE0C: return cpu->mdh;
	case 0xFE0E: return cpu->mdl;
	case 0xFE12: return cpu->sp;
	case 0xFF10: return cpu->psw;
	case 0xFF0E: return cpu->mdc;
	case 0xFF1C: return 0;
	case 0xFF1E: return 0xFFFF;
	}
	return cpu->sfr[(a - 0xFE00) >> 1];
}

static void sfr_write(c166_t *cpu, int a, int v) {
	switch (a) {
	case 0xFE00: cpu->dpp[0] = v & 0x3FF; return;
	case 0xFE02: cpu->dpp[1] = v & 0x3FF; return;
	case 0xFE04: cpu->dpp[2] = v & 0x3FF; return;
	case 0xFE06: cpu->dpp[3] = v & 0x3FF; return;
	case 0xFE08: cpu->csp = v & 0xFF; return;
	case 0xFE0C: cpu->mdh = v; return;
	case 0xFE0E: cpu->mdl = v; return;
	case 0xFE12: cpu->sp = v; return;
	case 0xFF10: cpu->psw = v; return;
	case 0xFF0E: cpu->mdc = v; return;
	}
	cpu->sfr[(a - 0xFE00) >> 1] = v;
}

/* ---------------- physical memory ---------------- */
static inline int rd16p(c166_t *cpu, int p) {
	if (p >= 0xFE00 && p <= 0xFFFF) return sfr_read(cpu, p & ~1);
	return cpu->mem[p] | cpu->mem[p + 1] << 8;
}
static inline void wr16p(c166_t *cpu, int p, int v) {
	if (p >= 0xFE00 && p <= 0xFFFF) { sfr_write(cpu, p & ~1, v & 0xFFFF); return; }
	cpu->mem[p] = v; cpu->mem[p + 1] = v >> 8;
}
static inline int rd8p(c166_t *cpu, int p) {
	if (p >= 0xFE00 && p <= 0xFFFF) {
		int w = sfr_read(cpu, p & ~1);
		return (p & 1) ? w >> 8 : w & 0xFF;
	}
	return cpu->mem[p];
}
static inline void wr8p(c166_t *cpu, int p, int v) {
	v &= 0xFF;
	if (p >= 0xFE00 && p <= 0xFFFF) {
		int w = sfr_read(cpu, p & ~1);
		w = (p & 1) ? (w & 0xFF) | (v << 8) : (w & 0xFF00) | v;
		sfr_write(cpu, p & ~1, w);
		return;
	}
	cpu->mem[p] = v;
}

/* ---------------- logical addressing ---------------- */
static inline int phys(c166_t *cpu, int a) {
	a &= 0xFFFF;
	if (cpu->ext_n > 0)
		return cpu->ext_page ? (cpu->ext_val << 14) | (a & 0x3FFF) : (cpu->ext_val << 16) | a;
	return (cpu->dpp[a >> 14] << 14) | (a & 0x3FFF);
}
#define RD16(a) rd16p(cpu, phys(cpu, a))
#define WR16(a, v) wr16p(cpu, phys(cpu, a), v)
#define RD8(a) rd8p(cpu, phys(cpu, a))
#define WR8(a, v) wr8p(cpu, phys(cpu, a), v)

static inline int rb(c166_t *cpu, int n) {
	int w = cpu->r[n >> 1];
	return (n & 1) ? w >> 8 : w & 0xFF;
}
static inline void wb(c166_t *cpu, int n, int v) {
	int i = n >> 1, w = cpu->r[i];
	v &= 0xFF;
	cpu->r[i] = (n & 1) ? (w & 0xFF) | (v << 8) : (w & 0xFF00) | v;
}
static inline int gr(c166_t *cpu, int reg) {
	return reg >= 0xF0 ? cpu->r[reg & 15] : sfr_read(cpu, 0xFE00 + 2 * reg);
}
static inline void gw(c166_t *cpu, int reg, int v) {
	v &= 0xFFFF;
	if (reg >= 0xF0) cpu->r[reg & 15] = v;
	else sfr_write(cpu, 0xFE00 + 2 * reg, v);
}
static inline int grb(c166_t *cpu, int reg) {
	return reg >= 0xF0 ? rb(cpu, reg & 15) : sfr_read(cpu, 0xFE00 + 2 * reg) & 0xFF;
}
static inline void gwb(c166_t *cpu, int reg, int v) {
	if (reg >= 0xF0) wb(cpu, reg & 15, v);
	else {
		int a = 0xFE00 + 2 * reg;
		sfr_write(cpu, a, (sfr_read(cpu, a) & 0xFF00) | (v & 0xFF));
	}
}

/* ---------------- bits ---------------- */
static inline int bit_addr(int q) { return q >= 0x80 ? 0xFF00 + 2 * (q - 0x80) : 0xFD00 + 2 * q; }
static int bit_rd(c166_t *cpu, int q, int b) {
	int w = q >= 0xF0 ? cpu->r[q & 15] : rd16p(cpu, bit_addr(q));
	return (w >> b) & 1;
}
static void bit_wr(c166_t *cpu, int q, int b, int v) {
	int a, w;
	if (q >= 0xF0) {
		w = cpu->r[q & 15];
		cpu->r[q & 15] = (v ? w | (1 << b) : w & ~(1 << b)) & 0xFFFF;
		return;
	}
	a = bit_addr(q);
	w = rd16p(cpu, a);
	wr16p(cpu, a, v ? w | (1 << b) : w & ~(1 << b));
}

void c166_push(c166_t *cpu, int v) {
	cpu->sp = (cpu->sp - 2) & 0xFFFF;
	wr16p(cpu, (3 << 14) | (cpu->sp & 0x3FFF), v);
}
int c166_pop(c166_t *cpu) {
	int v = rd16p(cpu, (3 << 14) | (cpu->sp & 0x3FFF));
	cpu->sp = (cpu->sp + 2) & 0xFFFF;
	return v;
}

/* ---------------- flags ---------------- */
static void fl_mov(c166_t *cpu, int res, int mask) {
	int sb = (mask + 1) >> 1, p = cpu->psw & ~(N_ | Z_ | E_);
	if (res & sb) p |= N_;
	if ((res & mask) == 0) p |= Z_;
	if ((res & mask) == sb) p |= E_;
	cpu->psw = p;
}
static void fl_logic(c166_t *cpu, int res, int mask) {
	fl_mov(cpu, res, mask);
	cpu->psw &= ~(C_ | V_);
}

/* op 0..7 = ADD ADDC SUB SUBC CMP XOR AND OR; returns -1 for CMP */
static int alu(c166_t *cpu, int op, int a, int b, int mask) {
	int sb = (mask + 1) >> 1, p = cpu->psw, cin = (p & C_) ? 1 : 0, res, np = 0;
	if (op <= 1) {
		res = a + b + (op == 1 ? cin : 0);
		if (res > mask) np |= C_;
		res &= mask;
		if ((~(a ^ b)) & (a ^ res) & sb) np |= V_;
	} else if (op <= 4) {
		res = a - b - (op == 3 ? cin : 0);
		if (res < 0) np |= C_;
		res &= mask;
		if ((a ^ b) & (a ^ res) & sb) np |= V_;
	} else {
		res = op == 5 ? a ^ b : op == 6 ? a & b : a | b;
	}
	if (res & sb) np |= N_;
	if (res == 0) {
		if (op == 1 || op == 3) { if (p & Z_) np |= Z_; }
		else np |= Z_;
	}
	if (b == sb) np |= E_;
	cpu->psw = (p & ~FLAGS) | np;
	return op == 4 ? -1 : res;
}

static int cond(c166_t *cpu, int cc) {
	int p = cpu->psw;
	int n = !!(p & N_), c = !!(p & C_), v = !!(p & V_), z = !!(p & Z_), e = !!(p & E_);
	switch (cc) {
	case 0: return 1;
	case 1: return !z && !e;
	case 2: return z;
	case 3: return !z;
	case 4: return v;
	case 5: return !v;
	case 6: return n;
	case 7: return !n;
	case 8: return c;
	case 9: return !c;
	case 10: return !(z || (n != v));
	case 11: return z || (n != v);
	case 12: return n != v;
	case 13: return n == v;
	case 14: return !(c || z);
	default: return c || z;
	}
}

/* 0 ROL 1 ROR 2 SHL 3 SHR 4 ASHR */
static int shift(c166_t *cpu, int kind, int val, int cnt) {
	int p = cpu->psw & ~FLAGS, res;
	cnt &= 15;
	if (cnt == 0) res = val;
	else if (kind == 2) {
		res = val << cnt;
		if (res & 0x10000) p |= C_;
		res &= 0xFFFF;
	} else if (kind == 3) {
		if ((val >> (cnt - 1)) & 1) p |= C_;
		if (val & ((1 << cnt) - 1)) p |= V_;
		res = val >> cnt;
	} else if (kind == 4) {
		int sv = s16(val);
		if ((sv >> (cnt - 1)) & 1) p |= C_;
		if (val & ((1 << cnt) - 1)) p |= V_;
		res = (sv >> cnt) & 0xFFFF;
	} else if (kind == 0) {
		res = ((val << cnt) | (val >> (16 - cnt))) & 0xFFFF;
		if (res & 1) p |= C_;
	} else {
		res = ((val >> cnt) | (val << (16 - cnt))) & 0xFFFF;
		if (res & 0x8000) p |= C_;
		if (val & ((1 << cnt) - 1)) p |= V_;
	}
	if (res & 0x8000) p |= N_;
	if (res == 0) p |= Z_;
	cpu->psw = p;
	return res;
}

void c166_run(c166_t *cpu, uint32_t max_steps, int stop_seg, int stop_ip) {
	uint32_t steps = 0;
	while (!cpu->error) {
		if (cpu->csp >= C166_HOST_SEG) {
			if (cpu->csp == stop_seg && cpu->ip == stop_ip) return;
			cpu->host(cpu, cpu->csp, cpu->ip);
			continue;
		}
		c166_step(cpu);
		if (++steps >= max_steps) {
			cpu_fail(cpu, "step limit at %02X:%04X", cpu->csp, cpu->ip);
			return;
		}
	}
}

static const int CMPD[4] = { 1, 2, -1, -2 };

#define BAD() cpu_fail(cpu, "bad opcode %02X at %06X", op, pc)

void c166_step(c166_t *cpu) {
	const uint8_t *m = cpu->mem;
	int *r = cpu->r;
	int pc = (cpu->csp << 16) | cpu->ip;
	int op = m[pc], b1 = m[pc + 1];
	int lo = op & 15, hi = op >> 4;
	int L = (lo >= 2 && lo <= 7) || lo == 10 ? 4 : 2;
	int w2 = m[pc + 2] | m[pc + 3] << 8;
	int nip = (cpu->ip + L) & 0xFFFF;
	int ext_active = cpu->ext_n > 0;
	int n = b1 >> 4, mm = b1 & 15;
	int res, v;

	cpu->ip = nip;
	cpu->icount++;

	switch (lo) {
	case 0:
		if (hi < 8) { res = alu(cpu, hi, r[n], r[mm], 0xFFFF); if (res >= 0) r[n] = res; }
		else if (hi < 12) { alu(cpu, 4, r[mm], n, 0xFFFF); r[mm] = (r[mm] + CMPD[hi - 8]) & 0xFFFF; }
		else if (hi == 12) { v = rb(cpu, n); r[mm] = v; fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 13) { v = rb(cpu, n); if (v & 0x80) v |= 0xFF00; r[mm] = v; fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 14) { r[mm] = n; fl_mov(cpu, n, 0xFFFF); }
		else { v = r[mm]; r[n] = v; fl_mov(cpu, v, 0xFFFF); }
		break;
	case 1:
		if (hi < 8) { res = alu(cpu, hi, rb(cpu, n), rb(cpu, mm), 0xFF); if (res >= 0) wb(cpu, n, res); }
		else if (hi == 8) r[n] = alu(cpu, 2, 0, r[n], 0xFFFF);
		else if (hi == 9) { v = (~r[n]) & 0xFFFF; r[n] = v; fl_logic(cpu, v, 0xFFFF); }
		else if (hi == 10) wb(cpu, n, alu(cpu, 2, 0, rb(cpu, n), 0xFF));
		else if (hi == 11) { v = (~rb(cpu, n)) & 0xFF; wb(cpu, n, v); fl_logic(cpu, v, 0xFF); }
		else if (hi == 13) { /* ATOMIC/EXTR */ }
		else if (hi == 14) { wb(cpu, mm, n); fl_mov(cpu, n, 0xFF); }
		else if (hi == 15) { v = rb(cpu, mm); wb(cpu, n, v); fl_mov(cpu, v, 0xFF); }
		else BAD();
		break;
	case 2:
		if (hi < 8) { res = alu(cpu, hi, gr(cpu, b1), RD16(w2), 0xFFFF); if (res >= 0) gw(cpu, b1, res); }
		else if (hi < 12) { alu(cpu, 4, r[mm], RD16(w2), 0xFFFF); r[mm] = (r[mm] + CMPD[hi - 8]) & 0xFFFF; }
		else if (hi == 12) { v = RD8(w2); gw(cpu, b1, v); fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 13) { v = RD8(w2); if (v & 0x80) v |= 0xFF00; gw(cpu, b1, v); fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 14) { c166_push(cpu, gr(cpu, b1)); c166_push(cpu, nip); cpu->ip = w2; }
		else { v = RD16(w2); gw(cpu, b1, v); fl_mov(cpu, v, 0xFFFF); }
		break;
	case 3:
		if (hi < 8) { res = alu(cpu, hi, grb(cpu, b1), RD8(w2), 0xFF); if (res >= 0) gwb(cpu, b1, res); }
		else if (hi == 15) { v = RD8(w2); gwb(cpu, b1, v); fl_mov(cpu, v, 0xFF); }
		else BAD();
		break;
	case 4:
		if (hi < 8) { res = alu(cpu, hi, RD16(w2), gr(cpu, b1), 0xFFFF); if (res >= 0) WR16(w2, res); }
		else if (hi == 8) { v = RD16(w2); WR16(r[mm], v); fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 9) { v = RD16(r[mm]); WR16(w2, v); fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 10) { v = RD8(w2); WR8(r[mm], v); fl_mov(cpu, v, 0xFF); }
		else if (hi == 11) { v = RD8(r[mm]); WR8(w2, v); fl_mov(cpu, v, 0xFF); }
		else if (hi == 12) { v = r[n]; WR16((r[mm] + w2) & 0xFFFF, v); fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 13) { v = RD16((r[mm] + w2) & 0xFFFF); r[n] = v; fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 14) { v = rb(cpu, n); WR8((r[mm] + w2) & 0xFFFF, v); fl_mov(cpu, v, 0xFF); }
		else { v = RD8((r[mm] + w2) & 0xFFFF); wb(cpu, n, v); fl_mov(cpu, v, 0xFF); }
		break;
	case 5:
		if (hi < 8) { res = alu(cpu, hi, RD8(w2), grb(cpu, b1), 0xFF); if (res >= 0) WR8(w2, res); }
		else if (hi == 10 || hi == 11) { }
		else if (hi == 12) { v = grb(cpu, b1); WR16(w2, v); fl_mov(cpu, v, 0xFFFF); }
		else if (hi == 13) { v = grb(cpu, b1); if (v & 0x80) v |= 0xFF00; WR16(w2, v); fl_mov(cpu, v, 0xFFFF); }
		else BAD();
		break;
	case 6:
		if (hi < 8) { res = alu(cpu, hi, gr(cpu, b1), w2, 0xFFFF); if (res >= 0) gw(cpu, b1, res); }
		else if (hi < 12) { alu(cpu, 4, r[mm], w2, 0xFFFF); r[mm] = (r[mm] + CMPD[hi - 8]) & 0xFFFF; }
		else if (hi == 12) { c166_push(cpu, gr(cpu, b1)); gw(cpu, b1, w2); }
		else if (hi == 13) { v = RD16(w2); c166_push(cpu, gr(cpu, b1)); gw(cpu, b1, v); }
		else if (hi == 14) { gw(cpu, b1, w2); fl_mov(cpu, w2, 0xFFFF); }
		else { v = gr(cpu, b1); WR16(w2, v); fl_mov(cpu, v, 0xFFFF); }
		break;
	case 7: {
		int d8 = w2 & 0xFF;
		if (hi < 8) { res = alu(cpu, hi, grb(cpu, b1), d8, 0xFF); if (res >= 0) gwb(cpu, b1, res); }
		else if (hi == 13) {
			int sub = (b1 >> 6) & 3, rng = ((b1 >> 4) & 3) + 1;
			if (sub == 1 || sub == 3) { cpu->ext_page = 1; cpu->ext_val = w2 & 0x3FF; }
			else { cpu->ext_page = 0; cpu->ext_val = d8; }
			cpu->ext_n = rng; cpu->ext_set = 1;
		}
		else if (hi == 14) { gwb(cpu, b1, d8); fl_mov(cpu, d8, 0xFF); }
		else if (hi == 15) { v = grb(cpu, b1); WR8(w2, v); fl_mov(cpu, v, 0xFF); }
		break;
	}
	case 8: case 9: {
		int bt = lo == 9;
		int mask = bt ? 0xFF : 0xFFFF;
		if (hi < 8) {
			int src;
			if (mm < 8) src = mm;
			else {
				int ri = mm & 3;
				src = bt ? RD8(r[ri]) : RD16(r[ri]);
				if (mm >= 12) r[ri] = (r[ri] + (bt ? 1 : 2)) & 0xFFFF;
			}
			if (bt) { res = alu(cpu, hi, rb(cpu, n), src, 0xFF); if (res >= 0) wb(cpu, n, res); }
			else { res = alu(cpu, hi, r[n], src, 0xFFFF); if (res >= 0) r[n] = res; }
		} else {
			int sz = bt ? 1 : 2;
			switch (hi) {
			case 8: r[mm] = (r[mm] - sz) & 0xFFFF; v = bt ? rb(cpu, n) : r[n]; if (bt) WR8(r[mm], v); else WR16(r[mm], v); break;
			case 9: v = bt ? RD8(r[mm]) : RD16(r[mm]); r[mm] = (r[mm] + sz) & 0xFFFF; if (bt) wb(cpu, n, v); else r[n] = v; break;
			case 10: v = bt ? RD8(r[mm]) : RD16(r[mm]); if (bt) wb(cpu, n, v); else r[n] = v; break;
			case 11: v = bt ? rb(cpu, n) : r[n]; if (bt) WR8(r[mm], v); else WR16(r[mm], v); break;
			case 12: v = bt ? RD8(r[mm]) : RD16(r[mm]); if (bt) WR8(r[n], v); else WR16(r[n], v); break;
			case 13: v = bt ? RD8(r[mm]) : RD16(r[mm]); if (bt) WR8(r[n], v); else WR16(r[n], v); r[n] = (r[n] + sz) & 0xFFFF; break;
			case 14: v = bt ? RD8(r[mm]) : RD16(r[mm]); r[mm] = (r[mm] + sz) & 0xFFFF; if (bt) WR8(r[n], v); else WR16(r[n], v); break;
			default: BAD(); v = 0;
			}
			fl_mov(cpu, v, mask);
		}
		break;
	}
	case 10:
		if (hi <= 1) {
			int mask = m[pc + 2], data = m[pc + 3], w;
			int is_r = b1 >= 0xF0;
			int a = bit_addr(b1);
			w = is_r ? r[b1 & 15] : rd16p(cpu, a);
			if (hi == 0) w = (w & ~mask) | (data & mask);
			else w = (w & ~(mask << 8)) | ((data & mask) << 8);
			w &= 0xFFFF;
			if (is_r) r[b1 & 15] = w; else wr16p(cpu, a, w);
		} else if (hi < 8) {
			int qq = b1, zz = m[pc + 2], qb = m[pc + 3] >> 4, zb = m[pc + 3] & 15;
			int s = bit_rd(cpu, qq, qb), d = bit_rd(cpu, zz, zb), rr, p;
			switch (hi) {
			case 2: rr = -1; break;
			case 3: rr = 1 - s; break;
			case 4: rr = s; break;
			case 5: rr = d | s; break;
			case 6: rr = d & s; break;
			default: rr = d ^ s;
			}
			if (rr >= 0) bit_wr(cpu, zz, zb, rr);
			p = cpu->psw & ~FLAGS;
			if (s == 0) p |= Z_;
			cpu->psw = p;
		} else if (hi < 12) {
			int qb = m[pc + 3] >> 4, bit = bit_rd(cpu, b1, qb);
			int t = (nip + 2 * s8(m[pc + 2])) & 0xFFFF;
			if (hi == 8) { if (bit) cpu->ip = t; }
			else if (hi == 9) { if (!bit) cpu->ip = t; }
			else if (hi == 10) { if (bit) { bit_wr(cpu, b1, qb, 0); cpu->ip = t; } }
			else { if (!bit) { bit_wr(cpu, b1, qb, 1); cpu->ip = t; } }
		} else if (hi == 12) { if (cond(cpu, b1 >> 4)) { c166_push(cpu, nip); cpu->ip = w2; } }
		else if (hi == 13) { c166_push(cpu, cpu->csp); c166_push(cpu, nip); cpu->csp = b1; cpu->ip = w2; }
		else if (hi == 14) { if (cond(cpu, b1 >> 4)) cpu->ip = w2; }
		else { cpu->csp = b1; cpu->ip = w2; }
		break;
	case 11:
		if (hi <= 1) {
			uint32_t rs;
			int p;
			if (hi == 0) rs = (uint32_t)(s16(r[n]) * s16(r[mm]));
			else rs = (uint32_t)r[n] * (uint32_t)r[mm];
			cpu->mdh = rs >> 16; cpu->mdl = rs & 0xFFFF;
			p = cpu->psw & ~FLAGS;
			if (rs == 0) p |= Z_;
			if ((int32_t)rs < 0) p |= N_;
			cpu->psw = p;
		} else if (hi >= 4 && hi <= 7) {
			int dv = r[n], p = cpu->psw & ~FLAGS;
			int32_t a, b;
			uint32_t q;
			if (hi == 4) { a = s16(cpu->mdl); b = s16(dv); }
			else if (hi == 5) { a = cpu->mdl; b = dv; }
			else if (hi == 6) { a = (int32_t)((uint32_t)cpu->mdh << 16 | cpu->mdl); b = s16(dv); }
			else { a = 0; b = dv; }
			if (b == 0) p |= V_;
			else {
				if (hi == 7) {
					uint32_t ua = (uint32_t)cpu->mdh << 16 | cpu->mdl;
					q = ua / (uint32_t)b;
					cpu->mdl = q & 0xFFFF;
					cpu->mdh = (ua - q * (uint32_t)b) & 0xFFFF;
				} else {
					uint32_t ua = a < 0 ? 0u - (uint32_t)a : (uint32_t)a;
					uint32_t ub = b < 0 ? 0u - (uint32_t)b : (uint32_t)b;
					q = ua / ub;
					if ((a < 0) != (b < 0)) q = 0u - q;
					cpu->mdl = q & 0xFFFF;
					cpu->mdh = ((uint32_t)a - q * (uint32_t)b) & 0xFFFF;
				}
				if (q == 0) p |= Z_;
				if ((q & 0x8000) && hi != 5 && hi != 7) p |= N_;
			}
			cpu->psw = p;
		} else if (hi == 2) {
			int c = 0;
			v = r[mm];
			if (v) while (!(v & 0x8000)) { v = (v << 1) & 0xFFFF; c++; }
			r[n] = c;
		}
		else if (hi == 9) cpu_fail(cpu, "TRAP at %06X%c", pc, ' ');
		else if (hi == 10) { if (cond(cpu, n)) { c166_push(cpu, nip); cpu->ip = r[mm]; } }
		else if (hi == 11) { c166_push(cpu, nip); cpu->ip = (nip + 2 * s8(b1)) & 0xFFFF; }
		else if (hi == 12) cpu->ip = c166_pop(cpu);
		else if (hi == 13) { cpu->ip = c166_pop(cpu); cpu->csp = c166_pop(cpu) & 0xFF; }
		else if (hi == 14) { cpu->ip = c166_pop(cpu); gw(cpu, b1, c166_pop(cpu)); }
		else if (hi == 15) { cpu->ip = c166_pop(cpu); cpu->csp = c166_pop(cpu) & 0xFF; cpu->psw = c166_pop(cpu); }
		else BAD();
		break;
	case 12:
		switch (hi) {
		case 0: r[n] = shift(cpu, 0, r[n], r[mm]); break;
		case 2: r[n] = shift(cpu, 1, r[n], r[mm]); break;
		case 4: r[n] = shift(cpu, 2, r[n], r[mm]); break;
		case 6: r[n] = shift(cpu, 3, r[n], r[mm]); break;
		case 10: r[n] = shift(cpu, 4, r[n], r[mm]); break;
		case 1: r[mm] = shift(cpu, 0, r[mm], n); break;
		case 3: r[mm] = shift(cpu, 1, r[mm], n); break;
		case 5: r[mm] = shift(cpu, 2, r[mm], n); break;
		case 7: r[mm] = shift(cpu, 3, r[mm], n); break;
		case 11: r[mm] = shift(cpu, 4, r[mm], n); break;
		case 9: if (cond(cpu, n)) cpu->ip = r[mm]; break;
		case 12: break;
		case 13: {
			int sub = (b1 >> 6) & 3, rng = ((b1 >> 4) & 3) + 1;
			v = r[mm];
			if (sub == 1 || sub == 3) { cpu->ext_page = 1; cpu->ext_val = v & 0x3FF; }
			else { cpu->ext_page = 0; cpu->ext_val = v & 0xFF; }
			cpu->ext_n = rng; cpu->ext_set = 1;
			break;
		}
		case 14: c166_push(cpu, gr(cpu, b1)); break;
		case 15: gw(cpu, b1, c166_pop(cpu)); break;
		default: BAD();
		}
		break;
	case 13:
		if (cond(cpu, hi)) cpu->ip = (nip + 2 * s8(b1)) & 0xFFFF;
		break;
	case 14: {
		int old = bit_rd(cpu, b1, hi);
		bit_wr(cpu, b1, hi, 0);
		cpu->psw = (cpu->psw & ~FLAGS) | (old ? N_ : Z_);
		break;
	}
	default: {
		int old = bit_rd(cpu, b1, hi);
		bit_wr(cpu, b1, hi, 1);
		cpu->psw = (cpu->psw & ~FLAGS) | (old ? N_ : Z_);
	}
	}
	if (cpu->ext_set) cpu->ext_set = 0;
	else if (ext_active) cpu->ext_n--;
}
