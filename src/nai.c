/* High-level emulation of the Nokia S30 "NAI" runtime
 * (C port of snake_re/java/src/nai/Runtime.java + Niff.java).
 * Method indices were recovered from the RM-908 main firmware:
 *   NaiApi vtable @0x9BAE56, NaiCanvas @0x807712, NaiStringIf @0x807952, NaiMenu @0x80FB84,
 *   NaiRecordPool @0x807E82, app runner @0x8106FA. */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "nai.h"

nai_t nai;

#define W NAI_W
#define H NAI_H
#define STACK_PAGE 0x040
#define HEAP_START 0x400000
#define HEAP_END 0x800000
#define RET_SEG 0xFF
#define MAXSTR 512

#define LOG(...) do { if (nai.verbose) printf(__VA_ARGS__); } while (0)

static const uint8_t font_data[] = {
#include "font8x16.h"
};
#define FONT_W 8
#define FONT_H 16
#define FONT_ASC 12
#define FONT_DESC 4

/* ---------------------------------------------------------------- objects */
enum { CLS_OTHER, CLS_API, CLS_CANVAS, CLS_STRING, CLS_POOL, CLS_MENU,
	CLS_TEXTVIEW, CLS_LEVEL, CLS_ACTION };

typedef struct hobj {
	int addr, cid, kind;
	uint32_t fg, bg;
	int mode, clip[4];
	int delegate, arg1, arg2, focus, lv_min, lv_max;
	int pool;               /* record pool index, -1 if none */
	int nitems, cap;
	int *items;
	int label_ok;
	uint16_t label[48];
} hobj_t;

#define OBJ_HASH 8192
#define TOMB ((hobj_t*)1)
static hobj_t *otab[OBJ_HASH];

static unsigned ohash(int a) { return ((unsigned)a * 2654435761u) >> 19; }

static hobj_t *obj_get(int addr) {
	unsigned i = ohash(addr) & (OBJ_HASH - 1);
	for (;;) {
		hobj_t *o = otab[i];
		if (!o) return NULL;
		if (o != TOMB && o->addr == addr) return o;
		i = (i + 1) & (OBJ_HASH - 1);
	}
}
static void obj_put(hobj_t *n) {
	unsigned i = ohash(n->addr) & (OBJ_HASH - 1);
	int tomb = -1;
	for (;;) {
		hobj_t *o = otab[i];
		if (!o) break;
		if (o == TOMB) { if (tomb < 0) tomb = i; }
		else if (o->addr == n->addr) { free(o->items); free(o); otab[i] = n; return; }
		i = (i + 1) & (OBJ_HASH - 1);
	}
	otab[tomb >= 0 ? (unsigned)tomb : i] = n;
}
static void obj_remove(int addr) {
	unsigned i = ohash(addr) & (OBJ_HASH - 1);
	for (;;) {
		hobj_t *o = otab[i];
		if (!o) return;
		if (o != TOMB && o->addr == addr) {
			free(o->items); free(o);
			otab[i] = TOMB;
			return;
		}
		i = (i + 1) & (OBJ_HASH - 1);
	}
}

#define MAX_CLASSES 64
static const char *class_names[MAX_CLASSES];
static int class_vt[MAX_CLASSES], nclasses;

/* ---------------------------------------------------------------- app state */
static c166_t *cpu = &nai.cpu;
static int app, depth, heap = HEAP_START;
static int free_lists[0x4000 / 16 + 1];
static int timer_listener, timer_period, timer_on;
/* paused by the host (Back during a game): the timer is frozen and the
 * root menu gets a host-side "Continue" item at the top */
static int host_paused;
static uint32_t timer_due;
static hobj_t *canvas;
static int active_menu, level_item;    /* object addresses (0 = none) */
static int menu_stack[16], menu_sp;
static uint32_t rng_state = 0x12345678;
static int scratch, scratch_len;

/* NIFF */
static const uint8_t *niff_code, *niff_xhdr;
static int niff_code_len, niff_xhdr_len;
static const uint8_t *text_data, *text_idx;
static int text_data_len, ntexts;
static int *text_cache;

/* records */
#define MAX_POOLS 8
#define MAX_RECS 64
static struct { char name[32]; int n; int id[MAX_RECS], len[MAX_RECS]; uint8_t *data[MAX_RECS]; } pools[MAX_POOLS];
static int npools;
static const char *record_file;

/* ---------------------------------------------------------------- memory */
static inline int rd16(int p) { return cpu->mem[p] | cpu->mem[p + 1] << 8; }
static inline void wr16(int p, int v) { cpu->mem[p] = v; cpu->mem[p + 1] = v >> 8; }
static inline int fp(int off, int page) { return ((page & 0x3FF) << 14) | (off & 0x3FFF); }
static int rdfp(int p) { int off = rd16(p), pg = rd16(p + 2); return off == 0 && pg == 0 ? 0 : fp(off, pg); }
static int far_ret(int p) { return p == 0 ? 0 : (p & 0x3FFF) | (p >> 14) << 16; }
static inline int s16(int v) { return (int16_t)v; }

static int cstr(int p, char *out, int max) {
	int n = 0;
	while (p && n < max - 1 && n < 400) {
		int c = cpu->mem[p];
		if (!c) break;
		out[n++] = c; p++;
	}
	out[n] = 0;
	return n;
}
static int wstr(int p, uint16_t *out, int max) {
	int n = 0;
	while (p && n < max - 1) {
		int c = rd16(p);
		if (!c) break;
		out[n++] = c; p += 2;
	}
	out[n] = 0;
	return n;
}
static int ustrlen(const uint16_t *s) { int n = 0; while (s[n]) n++; return n; }

void nai_ucs2_ascii(const uint16_t *s, char *out, int outlen) {
	int n = 0;
	while (s && *s && n < outlen - 1) {
		unsigned c = *s++;
		out[n++] = c >= 0x20 && c < 0x7F ? c : c == '\n' ? '\n' : '?';
	}
	out[n] = 0;
}

/* bump allocator with size-class free lists; a 4-byte header keeps the size;
 * blocks never cross a 16K page */
static int malloc_raw(int size) {
	int need, page_end, p;
	size = ((size < 4 ? 4 : size) + 15) & ~15;
	if (size <= 0x4000 && free_lists[size >> 4]) {
		p = free_lists[size >> 4];
		free_lists[size >> 4] = cpu->mem[p] | cpu->mem[p + 1] << 8 | cpu->mem[p + 2] << 16;
		memset(cpu->mem + p, 0, size);
		return p;
	}
	need = size + 4;
	page_end = (heap | 0x3FFF) + 1;
	if (heap + need > page_end) heap = page_end;
	if ((heap & 0x3FFF) == 0) heap += 4;   /* offset 0 of a page looks like NULL to the game */
	p = heap + 4;
	heap += need;
	if (heap > HEAP_END) {
		cpu->error = 1;
		strcpy(cpu->errmsg, "host heap exhausted");
		return HEAP_START + 4;
	}
	wr16(p - 4, size);
	memset(cpu->mem + p, 0, size);
	return p;
}
static void free_raw(int p) {
	int size;
	if (p < HEAP_START || p >= heap) return;
	size = rd16(p - 4);
	if (size <= 0 || size > 0x4000) return;
	cpu->mem[p] = free_lists[size >> 4];
	cpu->mem[p + 1] = free_lists[size >> 4] >> 8;
	cpu->mem[p + 2] = free_lists[size >> 4] >> 16;
	free_lists[size >> 4] = p;
}

static void run_init_table(int p) {
	for (;;) {
		int typ = rd16(p), dst, src, ln;
		if (!typ) break;
		dst = fp(rd16(p + 2), rd16(p + 4));
		src = fp(rd16(p + 6), rd16(p + 8));
		ln = rd16(p + 10);
		if (typ == 6) memmove(cpu->mem + dst, cpu->mem + src, ln);
		p += 12;
	}
}

static int class_kind(const char *name) {
	static const struct { const char *n; int k; } tab[] = {
		{ "NaiApi", CLS_API }, { "NaiCanvas", CLS_CANVAS }, { "NaiStringIf", CLS_STRING },
		{ "NaiRecordPool", CLS_POOL }, { "NaiMenu", CLS_MENU },
		{ "NaiTextViewItemController", CLS_TEXTVIEW }, { "NaiLevelItemController", CLS_LEVEL },
		{ "NaiActionItemController", CLS_ACTION } };
	unsigned i;
	for (i = 0; i < sizeof(tab) / sizeof(*tab); i++)
		if (!strcmp(tab[i].n, name)) return tab[i].k;
	return CLS_OTHER;
}

static int define_class(const char *name, int *cid_out) {
	int i, cid, vt;
	for (i = 0; i < nclasses; i++)
		if (!strcmp(class_names[i], name)) { *cid_out = i + 1; return class_vt[i]; }
	if (nclasses >= MAX_CLASSES) { cpu->error = 1; strcpy(cpu->errmsg, "too many classes"); *cid_out = 0; return 0; }
	cid = nclasses + 1;
	{   /* no strdup: it is not part of C99 */
		char *s = malloc(strlen(name) + 1);
		strcpy(s, name);
		class_names[nclasses] = s;
	}
	vt = malloc_raw(64 * 8);
	for (i = 0; i < 64; i++) {
		int e = vt + 8 * i;
		wr16(e + 4, (cid << 8) | i);
		wr16(e + 6, C166_HOST_SEG);
	}
	class_vt[nclasses++] = vt;
	*cid_out = cid;
	return vt;
}

static hobj_t *hobj_new(int addr, int cid) {
	hobj_t *o = calloc(1, sizeof(*o));
	o->addr = addr; o->cid = cid;
	o->kind = cid ? class_kind(class_names[cid - 1]) : CLS_OTHER;
	o->fg = 0xFF000000; o->bg = 0xFFFFFFFF; o->mode = 3;
	o->clip[2] = W; o->clip[3] = H;
	o->pool = -1;
	obj_put(o);
	return o;
}

static hobj_t *new_object(const char *cls, int size) {
	int cid, vt = define_class(cls, &cid);
	int p = malloc_raw(size);
	wr16(p + 4, vt & 0x3FFF); wr16(p + 6, vt >> 14);
	return hobj_new(p, cid);
}

/* ---------------------------------------------------------------- call ABI */
#define R(i) (cpu->r[i])
static int P(int lo, int hi) { return fp(cpu->r[lo], cpu->r[hi]); }
static int st(int k) { int a = (cpu->r[0] + 2 * k) & 0xFFFF; return rd16(fp(a, cpu->dpp[a >> 14])); }
static int sts(int k) { return (int16_t)st(k); }
static int this_ptr(void) { return fp(cpu->r[12], cpu->r[13]); }

static int call(int addr, int r12, int r13, int r14, int r15, const int *stack, int nstack) {
	int saved_csp = cpu->csp, saved_ip = cpu->ip, saved_r0 = cpu->r[0], saved_sp = cpu->sp;
	int i, d, ret;
	for (i = nstack - 1; i >= 0; i--) {
		int a;
		cpu->r[0] = (cpu->r[0] - 2) & 0xFFFF;
		a = cpu->r[0];
		wr16(fp(a, cpu->dpp[a >> 14]), stack[i]);
	}
	d = ++depth;
	c166_push(cpu, RET_SEG); c166_push(cpu, d);
	cpu->r[12] = r12; cpu->r[13] = r13; cpu->r[14] = r14; cpu->r[15] = r15;
	cpu->csp = (unsigned)addr >> 16; cpu->ip = addr & 0xFFFF;
	c166_run(cpu, 200000000u, RET_SEG, d);
	depth--;
	ret = cpu->r[4] | cpu->r[5] << 16;
	cpu->r[0] = saved_r0; cpu->csp = saved_csp; cpu->ip = saved_ip;
	if (cpu->error) cpu->sp = saved_sp;
	return ret;
}

static int vcall(int obj, int vptr_off, int idx, int r14, int r15, const int *stack, int nstack) {
	int vt = rdfp(obj + vptr_off);
	int e = vt + 8 * idx;
	int delta = s16(rd16(e));
	int fn = rd16(e + 4) | rd16(e + 6) << 16;
	int self = obj + delta;
	return call(fn, self & 0x3FFF, self >> 14, r14, r15, stack, nstack);
}

static uint32_t ms(void) { return nai.get_ms(); }

/* ---------------------------------------------------------------- NaiStringIf (+8 buffer, +0xC len) */
static void str_set(int o, const uint16_t *t, int len) {
	int buf = rdfp(o + 8), i;
	int cap = buf ? rd16(buf - 4) / 2 - 1 : -1;
	if (!buf || cap < len) {
		if (buf) free_raw(buf);
		buf = malloc_raw(2 * (len > 31 ? len : 31) + 2);
	}
	for (i = 0; i < len; i++) wr16(buf + 2 * i, t[i]);
	wr16(buf + 2 * len, 0);
	wr16(o + 8, buf & 0x3FFF); wr16(o + 10, buf >> 14);
	wr16(o + 12, len); cpu->mem[o + 14] = 0;
}
static void str_set_ascii(int o, const char *s) {
	uint16_t t[MAXSTR]; int n = 0;
	t[0] = 0;
	while (s[n] && n < MAXSTR - 1) { t[n] = (uint8_t)s[n]; n++; }
	str_set(o, t, n);
}
static int str_get(int o, uint16_t *out, int max) {
	int b = o ? rdfp(o + 8) : 0;
	if (!b) { out[0] = 0; return 0; }
	return wstr(b, out, max);
}

static int arg16(int va, int k) { return rd16(va + 2 * k); }

/* printf subset: %[-0][width][l]{d,i,u,x,X,c,s,%} */
static void format(const char *fmt, int va, char *out, int max) {
	int k = 0, n = 0;
	char tmp[48];
	for (; *fmt && n < max - 1; fmt++) {
		int left = 0, zero = 0, width = 0, lng = 0, len, pad;
		char conv;
		const char *s = tmp;
		if (*fmt != '%') { out[n++] = *fmt; continue; }
		fmt++;
		for (;; fmt++) {
			if (*fmt == '-') left = 1;
			else if (*fmt == '0' && !width) zero = 1;
			else if (*fmt >= '0' && *fmt <= '9') width = width * 10 + *fmt - '0';
			else if (*fmt == 'l') lng = 1;
			else break;
		}
		conv = *fmt;
		if (!conv) break;
		if (conv == '%') { tmp[0] = '%'; tmp[1] = 0; }
		else if (conv == 's') {
			cstr(fp(arg16(va, k), arg16(va, k + 1)), tmp, sizeof(tmp));
			k += 2; zero = 0;
		} else {
			uint32_t v;
			if (lng) { v = arg16(va, k) | (uint32_t)arg16(va, k + 1) << 16; k += 2; }
			else {
				v = arg16(va, k++);
				if (conv == 'd' || conv == 'i') v = (uint32_t)(int32_t)(int16_t)v;
			}
			if (conv == 'c') { tmp[0] = v; tmp[1] = 0; zero = 0; }
			else if (conv == 'x') sprintf(tmp, "%x", (unsigned)v);
			else if (conv == 'X') sprintf(tmp, "%X", (unsigned)v);
			else if (conv == 'u') sprintf(tmp, "%u", (unsigned)v);
			else sprintf(tmp, "%d", (int)v);
		}
		len = strlen(s);
		pad = width > len ? width - len : 0;
		if (!left) {
			if (zero && s[0] == '-' && n < max - 1) { out[n++] = '-'; s++; }
			while (pad-- > 0 && n < max - 1) out[n++] = zero ? '0' : ' ';
		}
		while (*s && n < max - 1) out[n++] = *s++;
		if (left) while (pad-- > 0 && n < max - 1) out[n++] = ' ';
	}
	out[n] = 0;
}

static int string_call(int idx) {
	int self = this_ptr();
	uint16_t t[MAXSTR], t2[MAXSTR];
	char a[MAXSTR];
	int n;
	switch (idx) {
	case 1:
		if (R(14) & 1) {
			int b = rdfp(self + 8);
			if (b) free_raw(b);
			obj_remove(self); free_raw(self);
		}
		return 0;
	case 2: return 0;
	case 3: cstr(P(14, 15), a, sizeof(a)); str_set_ascii(self, a); return 0;
	case 4: n = wstr(R(14) | R(15) << 16, t, MAXSTR); str_set(self, t, n); return 0;
	case 5:
		n = str_get(self, t, MAXSTR);
		if (R(14) >= 0 && R(14) < n) { t[R(14)] = R(15); str_set(self, t, n); }
		return 0;
	case 6:
		n = str_get(self, t, MAXSTR);
		return R(14) >= 0 && R(14) < n ? t[R(14)] : 0;
	case 9: case 14: return rd16(self + 8) | rd16(self + 10) << 16;
	case 10: return str_get(self, t, MAXSTR);
	case 11: {  /* Append(StringIf** other) */
		int n2, i;
		n = str_get(self, t, MAXSTR);
		n2 = str_get(rdfp(P(14, 15)), t2, MAXSTR);
		for (i = 0; i < n2 && n < MAXSTR - 1; i++) t[n++] = t2[i];
		t[n] = 0;
		str_set(self, t, n);
		return 0;
	}
	case 13: {  /* SetNumber(long value, radix) */
		int32_t v = (int32_t)(R(14) | R(15) << 16);
		int radix = st(0), i = 0, neg = v < 0;
		uint32_t u = neg ? 0u - (uint32_t)v : (uint32_t)v;
		char b[40];
		if (radix < 2 || radix > 36) radix = 10;
		do { int d = u % radix; b[i++] = d < 10 ? '0' + d : 'A' + d - 10; u /= radix; } while (u);
		n = 0;
		if (neg) a[n++] = '-';
		while (i) a[n++] = b[--i];
		a[n] = 0;
		str_set_ascii(self, a);
		return 0;
	}
	case 15: {  /* Format(fmt, va_list*) */
		char f[MAXSTR];
		cstr(P(14, 15), f, sizeof(f));
		format(f, fp(st(0), st(1)), a, sizeof(a));
		str_set_ascii(self, a);
		return 0;
	}
	}
	return 0x7FFFFFFF;
}

/* ---------------------------------------------------------------- NaiCanvas */
static void fill(hobj_t *o, int x0, int y0, int w, int h, uint32_t color) {
	int *c = o->clip, x, y;
	int xa = x0 > c[0] ? x0 : c[0], ya = y0 > c[1] ? y0 : c[1];
	int xb = x0 + w < c[0] + c[2] ? x0 + w : c[0] + c[2];
	int yb = y0 + h < c[1] + c[3] ? y0 + h : c[1] + c[3];
	unsigned a = color >> 24, rgb = color & 0xFFFFFF;
	uint32_t *fb = nai.fb;
	if (xa < 0) xa = 0;
	if (ya < 0) ya = 0;
	if (xb > W) xb = W;
	if (yb > H) yb = H;
	if (a == 0) return;
	if (a == 0xFF) {
		for (y = ya; y < yb; y++)
			for (x = xa; x < xb; x++) fb[y * W + x] = rgb;
		return;
	} else {
		unsigned sr = rgb >> 16 & 255, sg = rgb >> 8 & 255, sb = rgb & 255, ia = 255 - a;
		for (y = ya; y < yb; y++)
			for (x = xa; x < xb; x++) {
				uint32_t d = fb[y * W + x];
				fb[y * W + x] = ((sr * a + (d >> 16 & 255) * ia) / 255) << 16 |
						((sg * a + (d >> 8 & 255) * ia) / 255) << 8 |
						((sb * a + (d & 255) * ia) / 255);
			}
	}
}

static void rect(hobj_t *o, int x, int y, int w, int h, uint32_t color) {
	if (w <= 0 || h <= 0) return;
	if (w == 1 || h == 1) { fill(o, x, y, w, h, color); return; }
	fill(o, x, y, w, 1, color); fill(o, x, y + h - 1, w, 1, color);
	fill(o, x, y + 1, 1, h - 2, color); fill(o, x + w - 1, y + 1, 1, h - 2, color);
}

static void line(hobj_t *o, int x0, int y0, int x1, int y1) {
	int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
	for (;;) {
		int e2;
		fill(o, x0, y0, 1, 1, o->fg);
		if (x0 == x1 && y0 == y1) break;
		e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; }
		if (e2 <= dx) { err += dx; y0 += sy; }
	}
}

/* anchors follow the J2ME Graphics constants
 * (HCENTER 1, VCENTER 2, LEFT 4, RIGHT 8, TOP 16, BOTTOM 32, BASELINE 64) */
static void draw_text(hobj_t *o, int x, int y, const uint16_t *s, int anchor) {
	int n = ustrlen(s), w = n * FONT_W, i, gy, gx;
	int *c = o->clip;
	uint32_t col = o->fg & 0xFFFFFF;
	if (anchor & 1) x = x + (W - x - w) / 2;
	else if (anchor & 8) x -= w;
	if (!(anchor & 64)) {
		if (anchor & 32) y -= FONT_DESC;
		else if (anchor & 2) y += (FONT_ASC - FONT_DESC) / 2;
		else y += FONT_ASC;
	}
	y -= FONT_ASC;
	for (i = 0; i < n; i++, x += FONT_W) {
		unsigned ch = s[i];
		const uint8_t *bm;
		if (ch < 0x20 || ch >= 0x80) ch = '?';
		bm = font_data + (ch - 0x20) * FONT_H;
		for (gy = 0; gy < FONT_H; gy++) {
			int yy = y + gy;
			if (yy < c[1] || yy >= c[1] + c[3] || yy < 0 || yy >= H) continue;
			for (gx = 0; gx < FONT_W; gx++) {
				int xx = x + gx;
				if (!(bm[gy] & (0x80 >> gx))) continue;
				if (xx < c[0] || xx >= c[0] + c[2] || xx < 0 || xx >= W) continue;
				nai.fb[yy * W + xx] = col;
			}
		}
	}
}

/* DrawImage(src*, sx, sy, w, h, dx, dy, ctx*): src is a game-side pixel source object
 * (vt2 seek(x,y), vt3 read(buf,n) -> ARGB32, vt4 next row). Cached on the source object's full state. */
#define IMG_OBJ 0x30
#define IMG_HASH 4096
typedef struct img_ent {
	struct img_ent *next;
	int src, sx, sy, w, h;
	uint8_t pre[IMG_OBJ], post[IMG_OBJ];
	uint32_t px[];
} img_ent_t;
static img_ent_t *img_tab[IMG_HASH];
static int img_count;
static size_t img_bytes;

static void img_clear(void) {
	int i;
	for (i = 0; i < IMG_HASH; i++) {
		img_ent_t *e = img_tab[i], *n;
		for (; e; e = n) { n = e->next; free(e); }
		img_tab[i] = NULL;
	}
	img_count = 0; img_bytes = 0;
}

static unsigned img_hash(int src, int sx, int sy, int w, int h, const uint8_t *pre) {
	uint32_t x = 2166136261u;
	int i;
	x = (x ^ src) * 16777619u; x = (x ^ sx) * 16777619u; x = (x ^ sy) * 16777619u;
	x = (x ^ w) * 16777619u; x = (x ^ h) * 16777619u;
	for (i = 0; i < IMG_OBJ; i++) x = (x ^ pre[i]) * 16777619u;
	return x & (IMG_HASH - 1);
}

static int draw_image(hobj_t *o) {
	int src = P(14, 15);
	int sx = sts(0), sy = sts(1), w = sts(2), h = sts(3), dx = sts(4), dy = sts(5);
	const uint8_t *pre = cpu->mem + src - 2;
	unsigned hs;
	img_ent_t *e;
	int *c = o->clip, x0, x1, row;
	if (w <= 0 || h <= 0) return 0;
	hs = img_hash(src, sx, sy, w, h, pre);
	for (e = img_tab[hs]; e; e = e->next)
		if (e->src == src && e->sx == sx && e->sy == sy && e->w == w && e->h == h &&
				!memcmp(e->pre, pre, IMG_OBJ)) break;
	if (e) {
		memcpy(cpu->mem + src - 2, e->post, IMG_OBJ);
	} else {
		int saved_r0 = cpu->r[0], bo, bp, col;
		size_t sz = sizeof(*e) + (size_t)w * h * 4;
		if (img_count > 4000 || img_bytes + sz > (16u << 20)) img_clear();
		e = malloc(sz);
		if (!e) { img_clear(); e = malloc(sz); if (!e) return 0; }
		e->src = src; e->sx = sx; e->sy = sy; e->w = w; e->h = h;
		memcpy(e->pre, pre, IMG_OBJ);
		if (scratch_len < w * 4) {
			scratch_len = w * 4 > 1024 ? w * 4 : 1024;
			scratch = malloc_raw(scratch_len);
		}
		bo = scratch & 0x3FFF; bp = scratch >> 14;
		vcall(src, 0, 2, sx & 0xFFFF, sy & 0xFFFF, NULL, 0);
		for (row = 0; row < h; row++) {
			static const int args[2] = { 0, 0 };
			int a2[2];
			uint32_t *out = e->px + row * w;
			a2[0] = w; a2[1] = args[1];
			vcall(src, 0, 3, bo, bp, a2, 2);
			for (col = 0; col < w; col++) {
				const uint8_t *q = cpu->mem + scratch + 4 * col;
				out[col] = q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24;
			}
			vcall(src, 0, 4, 0, 0, NULL, 0);
		}
		cpu->r[0] = saved_r0;
		memcpy(e->post, cpu->mem + src - 2, IMG_OBJ);
		e->next = img_tab[hs]; img_tab[hs] = e;
		img_count++; img_bytes += sz;
	}
	x0 = dx > c[0] ? dx : c[0]; if (x0 < 0) x0 = 0;
	x1 = dx + w < c[0] + c[2] ? dx + w : c[0] + c[2]; if (x1 > W) x1 = W;
	for (row = 0; row < h; row++) {
		int yy = dy + row, xx;
		const uint32_t *rr = e->px + row * w;
		if (yy < c[1] || yy >= c[1] + c[3] || yy < 0 || yy >= H) continue;
		for (xx = x0; xx < x1; xx++) {
			uint32_t px = rr[xx - dx];
			if (!(px >> 24)) continue;
			nai.fb[yy * W + xx] = px & 0xFFFFFF;
		}
	}
	return 1;
}

static int canvas_call(int idx, hobj_t *o) {
	uint16_t t[MAXSTR];
	if (!o) o = canvas;
	switch (idx) {
	case 1: return 0;
	case 2: return 1;
	case 3: return W;
	case 4: return H;
	case 5: fill(o, 0, 0, W, H, o->bg); return 0;
	case 6: o->fg = R(14) | (uint32_t)R(15) << 16; return 0;
	case 7: o->bg = R(14) | (uint32_t)R(15) << 16; return 0;
	case 8: return o->fg;
	case 9: return o->bg;
	case 10: o->mode = R(14) == 0 ? 0 : 3; return 0;
	case 11: fill(o, s16(R(14)), s16(R(15)), 1, 1, o->fg); return 0;
	case 12: {
		int xx = s16(R(14)), yy = s16(R(15));
		return xx >= 0 && xx < W && yy >= 0 && yy < H ? (int)(0xFF000000 | nai.fb[yy * W + xx]) : 0;
	}
	case 13: line(o, s16(R(14)), s16(R(15)), sts(0), sts(1)); return 0;
	case 14: rect(o, s16(R(14)), s16(R(15)), sts(0), sts(1), o->fg); return 0;
	case 15: fill(o, s16(R(14)), s16(R(15)), sts(0), sts(1), o->fg); return 0;
	case 18: return 0;  /* SetFont: a single built-in font */
	case 20:    /* DrawText(x, y, StringIf** ref, anchor) */
		str_get(rdfp(fp(st(0), st(1))), t, MAXSTR);
		draw_text(o, s16(R(14)), s16(R(15)), t, st(2));
		return 0;
	case 22: return draw_image(o);
	}
	return 0x7FFFFFFF;
}

/* ---------------------------------------------------------------- NaiRecordPool */
static void save_records(void) {
	FILE *f;
	int i, j;
	if (!record_file) return;
	f = fopen(record_file, "wb");
	if (!f) return;
	fwrite("NREC", 1, 4, f);
	fputc(npools, f);
	for (i = 0; i < npools; i++) {
		uint8_t hdr[4];
		int ln = strlen(pools[i].name);
		fputc(ln, f); fwrite(pools[i].name, 1, ln, f);
		fputc(pools[i].n, f);
		for (j = 0; j < pools[i].n; j++) {
			hdr[0] = pools[i].id[j]; hdr[1] = pools[i].id[j] >> 8;
			hdr[2] = pools[i].len[j]; hdr[3] = pools[i].len[j] >> 8;
			fwrite(hdr, 1, 4, f);
			fwrite(pools[i].data[j], 1, pools[i].len[j], f);
		}
	}
	fclose(f);
}

static void load_records(void) {
	FILE *f;
	uint8_t hdr[5];
	int i, j, np;
	if (!record_file) return;
	f = fopen(record_file, "rb");
	if (!f) return;
	if (fread(hdr, 1, 5, f) != 5 || memcmp(hdr, "NREC", 4)) { fclose(f); return; }
	np = hdr[4];
	for (i = 0; i < np && i < MAX_POOLS; i++) {
		int ln = fgetc(f), n;
		if (ln < 0 || ln > 31) break;
		if (fread(pools[i].name, 1, ln, f) != (size_t)ln) break;
		pools[i].name[ln] = 0;
		n = fgetc(f);
		if (n < 0 || n > MAX_RECS) break;
		for (j = 0; j < n; j++) {
			uint8_t h4[4];
			int len;
			if (fread(h4, 1, 4, f) != 4) break;
			len = h4[2] | h4[3] << 8;
			pools[i].id[j] = h4[0] | h4[1] << 8;
			pools[i].len[j] = len;
			pools[i].data[j] = malloc(len ? len : 1);
			if (fread(pools[i].data[j], 1, len, f) != (size_t)len) break;
		}
		pools[i].n = j;
		npools = i + 1;
	}
	fclose(f);
}

static int pool_find_rec(int pi, int id) {
	int j;
	for (j = 0; j < pools[pi].n; j++) if (pools[pi].id[j] == id) return j;
	return -1;
}

/* record struct: +0 id, +4 vptr(game), +8 data far ptr, +0xC size */
static int pool_call(int idx, hobj_t *o) {
	switch (idx) {
	case 1:
		if ((R(14) & 1) && o) { int a = o->addr; obj_remove(a); free_raw(a); }
		return 0;
	case 2: {
		char name[32];
		int i;
		if (!o) return 0;
		cstr(P(14, 15), name, sizeof(name));
		for (i = 0; i < npools; i++) if (!strcmp(pools[i].name, name)) break;
		if (i == npools) {
			if (npools >= MAX_POOLS) return 0;
			strcpy(pools[npools].name, name);
			pools[npools++].n = 0;
		}
		o->pool = i;
		return 1;
	}
	case 12: return !o || o->pool < 0 ? 0 : pools[o->pool].n;
	case 3: {   /* GetRecord */
		int s = P(14, 15), j, buf;
		if (!o || o->pool < 0) return 0;
		j = pool_find_rec(o->pool, rd16(s));
		if (j < 0) return 0;
		buf = malloc_raw(pools[o->pool].len[j]);
		memcpy(cpu->mem + buf, pools[o->pool].data[j], pools[o->pool].len[j]);
		wr16(s + 8, buf & 0x3FFF); wr16(s + 10, buf >> 14); wr16(s + 12, pools[o->pool].len[j]);
		return 1;
	}
	case 7: case 8: {   /* SetRecord / AddRecord */
		int s = P(14, 15), id, j, data, size, pi;
		if (!o || o->pool < 0) return 0;
		pi = o->pool;
		id = rd16(s);
		if (idx == 8) {
			int mx = 0;
			for (j = 0; j < pools[pi].n; j++) if (pools[pi].id[j] > mx) mx = pools[pi].id[j];
			id = mx + 1;
			wr16(s, id);
		}
		data = rdfp(s + 8); size = rd16(s + 12);
		j = pool_find_rec(pi, id);
		if (j < 0) {
			if (pools[pi].n >= MAX_RECS) return 0;
			j = pools[pi].n++;
			pools[pi].id[j] = id;
		} else free(pools[pi].data[j]);
		pools[pi].data[j] = malloc(size ? size : 1);
		memcpy(pools[pi].data[j], cpu->mem + data, size);
		pools[pi].len[j] = size;
		save_records();
		LOG("  RecordPool %s: %s record %d (%d bytes)\n", pools[pi].name, idx == 8 ? "add" : "set", id, size);
		return idx == 8 ? id : 1;
	}
	}
	return 0x7FFFFFFF;
}

/* ---------------------------------------------------------------- NaiMenu */
static const char *class_name_of(hobj_t *o) { return o && o->cid ? class_names[o->cid - 1] : "?"; }

static const uint16_t *label_of(int item) {
	hobj_t *io = obj_get(item);
	static uint16_t unknown[] = { '?', 0 };
	if (!io || !io->delegate) return unknown;
	if (!io->label_ok) {
		int p = vcall(io->delegate, 4, 2, 0, 0, NULL, 0), n = 0;
		io = obj_get(item);     /* the call may have changed the object table */
		if (!io) return unknown;
		if (cpu->error) { cpu->error = 0; p = 0; }  /* not a label getter */
		if ((p & 0xFF000000) == 0 && p > 0x10000)
			n = wstr(p, io->label, 48);
		if (n == 0 || n >= 40) {
			/* class name without "Nai" and "ItemController" */
			const char *cn = class_name_of(io);
			char b[64];
			int i = 0;
			if (!strncmp(cn, "Nai", 3)) cn += 3;
			while (*cn && i < 47) {
				if (!strncmp(cn, "ItemController", 14)) { cn += 14; continue; }
				b[i++] = *cn++;
			}
			for (n = 0; n < i; n++) io->label[n] = (uint8_t)b[n];
			io->label[n] = 0;
		}
		io->label_ok = 1;
	}
	return io->label;
}

static int ustreq(const uint16_t *a, const uint16_t *b) {
	while (*a && *a == *b) a++, b++;
	return *a == *b;
}

static void menu_stack_remove(int addr) {
	int i, j;
	for (i = j = 0; i < menu_sp; i++)
		if (menu_stack[i] != addr) menu_stack[j++] = menu_stack[i];
	menu_sp = j;
}

static int clamp_sel(hobj_t *m) {
	int s = m ? m->focus : 0, n = m ? m->nitems : 0;
	if (s > n - 1) s = n - 1;
	return s < 0 ? 0 : s;
}

static int menu_call(int idx, hobj_t *o) {
	uint16_t t[MAXSTR];
	LOG("  Menu@%06X.m%d(%06X)\n", o ? o->addr : 0, idx, P(14, 15));
	if (!o) return 0;
	switch (idx) {
	case 1:     /* destructor */
		if (R(14) & 1) {
			int a = o->addr;
			menu_stack_remove(a);
			if (active_menu == a) { active_menu = 0; nai.menu_shown = 0; }
			obj_remove(a); free_raw(a);
		}
		return 0;
	case 2: {   /* InsertItem(item, pos) */
		int item = P(14, 15), i, oaddr = o->addr;
		const uint16_t *label;
		for (i = 0; i < o->nitems; i++) if (o->items[i] == item) return 1;
		/* The game rebuilds its menus by re-inserting fresh item controllers; an item with
		 * the same label replaces the old one in place (keeps the menu free of duplicates). */
		label = label_of(item);
		o = obj_get(oaddr);
		if (!o) return 1;
		for (i = 0; i < o->nitems; i++)
			if (ustreq(label_of(o->items[i]), label)) { o->items[i] = item; return 1; }
		if (o->nitems >= o->cap) {
			o->cap = o->cap ? o->cap * 2 : 8;
			o->items = realloc(o->items, o->cap * sizeof(int));
		}
		o->items[o->nitems++] = item;
		return 1;
	}
	case 3: {   /* RemoveItem(item) */
		int item = P(14, 15), i, j;
		for (i = j = 0; i < o->nitems; i++) if (o->items[i] != item) o->items[j++] = o->items[i];
		o->nitems = j;
		return 1;
	}
	case 5: o->focus = R(14); return 1;    /* SetFocus(index) */
	case 6:     /* Show(): the native menu screen takes over the display */
		if (active_menu != o->addr || !nai.menu_shown) {
			int i;
			for (i = 0; i < menu_sp; i++) if (menu_stack[i] == o->addr) break;
			if (i < menu_sp) menu_sp = i;   /* returning to a parent menu */
			else if (active_menu && active_menu != o->addr && obj_get(active_menu) && menu_sp < 16)
				menu_stack[menu_sp++] = active_menu;   /* opening a submenu */
			active_menu = o->addr;
			nai.menu_shown = 1;
			nai.menu_sel = clamp_sel(o);
			host_paused = 0;
			nai.text_shown = NULL;
			level_item = 0;
		}
		return 1;
	case 7: if (active_menu == o->addr) nai.menu_shown = 0; return 0;   /* Close() */
	case 10: return 0;
	case 12: str_get(rdfp(P(14, 15)), t, MAXSTR); return 0;    /* SetTitle(StringIf**) */
	}
	return 0x7FFFFFFF;
}

static int current_level(hobj_t *io) {
	int settings = rdfp(io->delegate + 8);
	int lv = settings ? rd16(settings + 2) - 1 : 0;
	if (lv > io->lv_max) lv = io->lv_max;
	if (lv < io->lv_min) lv = io->lv_min;
	return lv;
}

int nai_level_active(void) { return level_item != 0; }
int nai_level_count(void) {
	hobj_t *io = obj_get(level_item);
	return io ? io->lv_max - io->lv_min + 1 : 0;
}

/* 1 when the host-side "Continue" item is shown at the top of the root menu */
static int cont_ofs(void) { return host_paused && menu_sp == 0 ? 1 : 0; }

int nai_menu_count(void) {
	hobj_t *m = active_menu ? obj_get(active_menu) : NULL;
	return (m ? m->nitems : 0) + cont_ofs();
}

static int get_text(int id);

void nai_menu_label(int i, char *out, int outlen) {
	hobj_t *m = obj_get(active_menu), *io;
	int item;
	out[0] = 0;
	if (cont_ofs()) {
		if (i == 0) {   /* "Continue" in the game's own language (text 3) */
			uint16_t t[64];
			wstr(get_text(3), t, 64);
			nai_ucs2_ascii(t, out, outlen);
			return;
		}
		i--;
	}
	if (!m || i < 0 || i >= m->nitems) return;
	item = m->items[i];
	nai_ucs2_ascii(label_of(item), out, outlen);
	io = obj_get(item);
	if (io && io->kind == CLS_LEVEL && io->delegate) {
		int n = strlen(out);
		snprintf(out + n, outlen - n, ": %d", current_level(io) + 1);
	}
}

static uint16_t text_buf[1024];

void nai_menu_title(char *out, int outlen);

int nai_menu_select(void) {
	hobj_t *m, *io;
	int item, sel;
	if (level_item) {   /* confirm level */
		io = obj_get(level_item);
		level_item = 0;
		if (io) vcall(io->delegate, 4, 8, io->lv_min + nai.level_sel, 0, NULL, 0);
		return 1;
	}
	m = obj_get(active_menu);
	sel = nai.menu_sel;
	if (cont_ofs()) {
		if (sel == 0) {     /* Continue: resume the frozen game */
			host_paused = 0;
			nai.menu_shown = 0;
			timer_due = ms() + timer_period;
			nai.repaint = 1;
			return 1;
		}
		sel--;
	}
	if (!m || !m->nitems) return 0;
	if (sel > m->nitems - 1) sel = m->nitems - 1;
	item = m->items[sel];
	io = obj_get(item);
	if (io && io->kind == CLS_TEXTVIEW) {
		wstr(io->arg1, text_buf, 1024);
		nai.text_shown = text_buf;
		return 0;
	}
	if (io && io->kind == CLS_LEVEL && io->delegate) {
		level_item = item;
		nai.level_sel = current_level(io) - io->lv_min;
		return 0;
	}
	if (!io || io->kind != CLS_ACTION || !io->delegate) return 0;
	nai.menu_shown = 0;
	host_paused = 0;
	vcall(io->delegate, 4, 8, 0, 0, NULL, 0);    /* delegate->OnSelect() */
	nai.repaint = 1;
	return 1;
}

void nai_menu_back(void) {
	if (nai.text_shown) { nai.text_shown = NULL; return; }
	if (level_item) { level_item = 0; return; }
	while (menu_sp > 0) {
		hobj_t *m = obj_get(menu_stack[--menu_sp]);
		if (!m) continue;
		active_menu = m->addr;
		nai.menu_shown = 1;
		nai.menu_sel = clamp_sel(m);
		return;
	}
}

/* ---------------------------------------------------------------- NaiApi */
static uint32_t rnd32(void) {
	uint32_t x = rng_state;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	return rng_state = x;
}

static int get_text(int id) {
	int p, n = 0, i;
	uint16_t t[MAXSTR];
	if (id >= 0 && id < ntexts && text_cache[id]) return text_cache[id];
	if (id >= 0 && id < ntexts) {
		int o = text_idx[2 * id] << 8 | text_idx[2 * id + 1];
		if (o != 0xFFFF)
			while (o + 1 < text_data_len && n < MAXSTR - 1) {
				int ch = text_data[o] | text_data[o + 1] << 8;
				if (!ch) break;
				t[n++] = ch; o += 2;
			}
		else id = -1;
	} else id = -1;
	if (id < 0) {
		const char *s = "Missing Text";
		for (n = 0; s[n]; n++) t[n] = s[n];
	}
	p = malloc_raw(2 * n + 2);
	for (i = 0; i < n; i++) wr16(p + 2 * i, t[i]);
	if (id >= 0) text_cache[id] = p;
	return p;   /* linear (24-bit) pointer */
}

static int create_object(void) {
	char name[64];
	int argc;
	hobj_t *o;
	cstr(P(14, 15), name, sizeof(name));
	argc = st(2);
	o = new_object(name, 0x80);
	wr16(o->addr, 1);      /* NaiObject refcount: caller owns one reference */
	if (argc >= 1) o->delegate = fp(st(3), st(4));
	if (o->kind == CLS_STRING) str_set_ascii(o->addr, "");
	LOG("  CreateObject(%s, argc=%d) -> %06X\n", name, argc, o->addr);
	if (argc >= 2) {
		o->arg1 = st(5) | st(6) << 16;     /* linear 24-bit pointer */
		o->lv_min = 0; o->lv_max = s16(st(6));
	}
	if (argc >= 3) o->arg2 = fp(st(7), st(8));
	return far_ret(o->addr);
}

static int api_call(int idx) {
	char b[MAXSTR];
	switch (idx) {
	case 2: return create_object();
	case 12: return rnd32() & 0x7FFF;
	case 13: {  /* Random(long min, long max), inclusive */
		int32_t lo = (int32_t)(R(14) | R(15) << 16), hi = (int32_t)(st(0) | st(1) << 16);
		if (lo > hi) { int32_t t = lo; lo = hi; hi = t; }
		return lo + (int32_t)(rnd32() % ((uint32_t)(hi - lo) + 1));
	}
	case 3: case 4: case 11: case 19: case 20: return 0;
	case 5: app = P(14, 15); return 0;
	case 6: LOG("  game requested exit\n"); return 0;
	case 7: nai.repaint = 1; return 0;
	case 8: return far_ret(malloc_raw(R(14)));
	case 9: free_raw(P(14, 15)); return 0;
	case 10: if (nai.verbose) { cstr(P(14, 15), b, sizeof(b)); printf("  TRACE: %s\n", b); } return 0;
	case 14:
		timer_listener = P(14, 15);
		timer_period = st(0) | st(1) << 16;
		timer_due = ms() + timer_period; timer_on = 1;
		return 0;
	case 15: timer_on = 0; return 0;
	case 16: return ms();
	case 18: return get_text(R(14));
	case 21: return 0x10000;
	}
	return 0x7FFFFFFF;
}

/* ---------------------------------------------------------------- dispatch */
#define UNIMPL 0x7FFFFFFF

static void dispatch(c166_t *c, int seg, int ip) {
	int cid = ip >> 8, idx = ip & 0xFF, self, ret;
	hobj_t *o;
	const char *cls;
	(void)c;
	if (seg == RET_SEG) {
		cpu->error = 1; strcpy(cpu->errmsg, "unexpected return sentinel");
		return;
	}
	cls = cid >= 1 && cid <= nclasses ? class_names[cid - 1] : "?";
	self = this_ptr();
	o = obj_get(self);
	if (!o) o = obj_get(self - 4);
	switch (cid >= 1 && cid <= nclasses ? class_kind(cls) : CLS_OTHER) {
	case CLS_API: ret = api_call(idx); break;
	case CLS_CANVAS: ret = canvas_call(idx, o); break;
	case CLS_STRING: ret = string_call(idx); break;
	case CLS_POOL: ret = pool_call(idx, o); break;
	case CLS_MENU: ret = menu_call(idx, o); break;
	default:
		if (idx == 1 && (R(14) & 1) && o) {   /* item destructor also unlinks it from its menu */
			int a = o->addr, i, j, k;
			for (i = 0; i < OBJ_HASH; i++) {
				hobj_t *m = otab[i];
				if (!m || m == TOMB || !m->nitems) continue;
				for (j = k = 0; j < m->nitems; j++) if (m->items[j] != a) m->items[k++] = m->items[j];
				m->nitems = k;
			}
			obj_remove(a); free_raw(a);
			ret = 0;
		} else ret = UNIMPL;
	}
	if (ret == UNIMPL) {
		LOG("  [unimpl] %s.m%d\n", cls, idx);
		ret = 0;
	}
	cpu->r[4] = ret & 0xFFFF; cpu->r[5] = ((uint32_t)ret >> 16) & 0xFFFF;
	cpu->ip = c166_pop(cpu); cpu->csp = c166_pop(cpu) & 0xFF;
}

/* ---------------------------------------------------------------- NIFF */
static uint32_t be32(const uint8_t *d) { return (uint32_t)d[0] << 24 | d[1] << 16 | d[2] << 8 | d[3]; }
static int id_char(int c) { return (c >= 48 && c < 91) || c == 0; }

static const uint8_t *last_idx;
static int last_idx_len, have_en;

static void niff_parse(const uint8_t *d, int len, int o, int end, char path[][5], int depth) {
	while (o + 8 <= end) {
		char id[5];
		int ln, i, in_ucs2 = 0, in_info = 0;
		const uint8_t *body;
		if (!(d[o] >= 65 && d[o] < 91 && id_char(d[o + 1]) && id_char(d[o + 2]) && id_char(d[o + 3]))) { o++; continue; }
		memcpy(id, d + o, 4); id[4] = 0;
		ln = be32(d + o + 4);
		body = d + o + 8;
		if (o + 8 + ln > len) ln = len - o - 8;
		for (i = 0; i < depth; i++) {
			if (!strcmp(path[i], "UCS2")) in_ucs2 = 1;
			if (!strcmp(path[i], "INFO")) in_info = 1;
		}
		if (!strcmp(id, "LIST")) {
			if (depth < 15) {
				int j, k = 0;
				for (j = 0; j < 4; j++) if (d[o + 8 + j]) path[depth][k++] = d[o + 8 + j];
				path[depth][k] = 0;
				niff_parse(d, len, o + 12, o + 8 + ln, path, depth + 1);
			}
		} else if (!strcmp(id, "CODE")) { niff_code = body; niff_code_len = ln; }
		else if (!strcmp(id, "XHDR")) { niff_xhdr = body; niff_xhdr_len = ln; }
		else if (!strcmp(id, "IDX2")) { last_idx = body; last_idx_len = ln; }
		else if (!strcmp(id, "DATA") && in_ucs2 && last_idx && depth >= 2) {
			int en = !strcmp(path[depth - 2], "EN00");
			if (!text_data || (en && !have_en)) {
				text_data = body; text_data_len = ln;
				text_idx = last_idx; ntexts = last_idx_len / 2;
				have_en = en;
			}
		}
		(void)in_info;
		o += 8 + ln;
	}
}

static int niff_load(const uint8_t *d, int len) {
	int i;
	char path[16][5];
	for (i = 0; i + 12 < len; i++)
		if (!memcmp(d + i, "NIFF", 4) && !memcmp(d + i + 8, "NAI", 3)) {
			int ln = be32(d + i + 4);
			if (i + 8 + ln > len) ln = len - i - 8;
			niff_parse(d, len, i + 12, i + 8 + ln, path, 0);
			return niff_code && niff_xhdr ? 0 : -1;
		}
	return -1;
}

/* XHDR: flags, "TASKING\0LITTLE\0EEGVoice\0", then init_table, init, data_size, unk, fini. */
static void xhdr_fields(int *v) {
	int p = 4, i;
	for (i = 0; i < 3; i++) { while (p < niff_xhdr_len && niff_xhdr[p]) p++; p++; }
	p = (p + 1) & ~1;
	for (i = 0; i < 5; i++) {
		const uint8_t *q = niff_xhdr + p + 4 * i;
		v[i] = q[0] | q[1] << 8 | q[2] << 16 | q[3] << 24;
	}
}

/* ---------------------------------------------------------------- driving the app */
static int app_call(int idx, int r14, int r15, const int *stack, int n) {
	return vcall(app, 4, idx, r14, r15, stack, n);
}

int nai_init(const uint8_t *data, int len, const char *recfile, char *err, int errlen) {
	int x[5], code_base, api_vt, api, cid;
	hobj_t *o;
	if (niff_load(data, len)) { snprintf(err, errlen, "no NIFF module found"); return -1; }
	if (c166_init(cpu)) { snprintf(err, errlen, "out of memory"); return -1; }
	cpu->host = dispatch;
	text_cache = calloc(ntexts + 1, sizeof(int));
	record_file = recfile;
	load_records();
	rng_state ^= nai.get_ms() * 2654435761u;
	if (!rng_state) rng_state = 1;
	xhdr_fields(x);
	code_base = x[0] - 8;
	if (code_base < 0 || code_base + niff_code_len > C166_MEM_SIZE) { snprintf(err, errlen, "bad code address"); return -1; }
	memcpy(cpu->mem + code_base, niff_code, niff_code_len);
	cpu->dpp[0] = 0; cpu->dpp[1] = STACK_PAGE; cpu->dpp[2] = 2; cpu->dpp[3] = 3;
	cpu->r[0] = 0x7FF0; cpu->sp = 0xFBFE;
	run_init_table(x[0]);
	api_vt = define_class("NaiApi", &cid);
	api = malloc_raw(0x80);
	wr16(api, api_vt & 0x3FFF); wr16(api + 2, api_vt >> 14);
	o = hobj_new(api, cid);
	(void)o;
	canvas = new_object("NaiCanvas", 0x40);
	call(x[1], api & 0x3FFF, api >> 14, 0, 0, NULL, 0);
	if (cpu->error) { snprintf(err, errlen, "init: %s", cpu->errmsg); return -1; }
	if (!app) { snprintf(err, errlen, "game did not register an application"); return -1; }
	canvas = obj_get(canvas->addr);
	nai.repaint = 1;
	return 0;
}

void nai_start(void) { app_call(3, 0, 0, NULL, 0); }

void nai_paint(void) {
	static const int one[1] = { 1 };
	hobj_t *c;
	if (nai.menu_shown) return;  /* the native menu is a separate screen */
	c = canvas;
	c->fg = 0xFF000000; c->bg = 0xFFFFFFFF; c->mode = 3;
	c->clip[0] = 0; c->clip[1] = 0; c->clip[2] = W; c->clip[3] = H;
	nai.repaint = 0;
	app_call(6, c->addr & 0x3FFF, c->addr >> 14, one, 1);
}

void nai_key(int code, int down) { app_call(down ? 9 : 10, code, 0, NULL, 0); }

void nai_tick(void) {
	uint32_t now = ms();
	if (host_paused) return;
	if (timer_on && (int32_t)(now - timer_due) >= 0) {
		timer_due = now + (timer_period > 1 ? timer_period : 1);
		vcall(timer_listener, 0, 1, 0, 0, NULL, 0);
	}
}

void nai_menu_title(char *out, int outlen) {
	int p;
	uint16_t t[64];
	out[0] = 0;
	if (ntexts <= 2) return;
	p = get_text(2);
	wstr(p, t, 64);
	nai_ucs2_ascii(t, out, outlen);
}

void nai_pause(void) {
	/* The game's own Pause (app vt4) only matters when the app is closed: its "Continue"
	 * restores a game saved in an earlier session. Here the host freezes the game timer
	 * and shows the root menu with a "Continue" item that resumes the running game. */
	if (nai.menu_shown || !obj_get(active_menu)) return;
	while (menu_sp > 0) {   /* back to the root menu */
		hobj_t *m = obj_get(menu_stack[--menu_sp]);
		if (m) active_menu = m->addr;
	}
	host_paused = 1;
	nai.menu_shown = 1;
	nai.menu_sel = 0;
	nai.text_shown = NULL;
	level_item = 0;
}

int nai_menu_at_root(void) {
	return nai.menu_shown && !nai.text_shown && !level_item && menu_sp == 0;
}
