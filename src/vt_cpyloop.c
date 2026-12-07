/* vt_cpyloop.c -- copy loops run natively (guide s.105)
 *
 * Math Genius 256K copies ~900 bytes a NES frame from cart ROM to RAM with
 *
 *     P:   LDA ($zs),Y
 *          STA ($zd),Y
 *          INY
 *          [CPY #n]
 *          BNE P  or  BCC P
 *
 * and the interpreter spent ~145 GBA cycles a byte on it, a third of the
 * cart's time.  On a VT cart op_table's STA ($nn),Y is vt_sta_iiy
 * (6502_vt.s, installed by vt_patch_optable).  When the next opcode is INY it
 * calls vt_cpy_c, which checks the rest of the loop and runs it here: the
 * rest of this turn (STA, INY, CPY, branch) and then whole turns, each one
 * only if it ends with `cycles` still >= 0, as the interpreter's checks after
 * every instruction would.  Where a turn does not fit, the interpreter takes
 * over at the LDA, so the timeslice ends where it always did, with the same
 * registers, flags and cycle count.  Turns charge exactly what the handlers
 * charge (page crossings of the LDA and of the branch, the latter on the ARM
 * pointers as _D0/_90 compute it; CPU x3 through vt_cpu_x3).
 *
 * Only a plain loop is taken: the LDA reads cart ROM through one of the
 * rom_Rx0 handlers (no side effects), the STA writes CPU RAM through ram_W
 * above the zero page (so the two pointers cannot change under it), without
 * a mirror wrap, and the code is not in the RAM it writes.  Y must not wrap
 * before the exit, and an idle-loop hack on the branch (slot A or B) leaves
 * the loop to the interpreter.  Anything else returns 0: vt_sta_iiy runs _91.
 *
 * No machine state lives here (vt_cpy_r is the stub's scratch), so nothing
 * goes into the savestate.  -DVT_NO_CPYLOOP leaves op_table's $91 alone.
 */
#include "includes.h"

extern void _B1(void), _91(void), _C0(void), _C8(void);
extern void _D0(void), _D0y(void), _90(void), _90y(void);
extern void rom_R80(void), rom_RA0(void), rom_RC0(void), rom_RE0(void);
extern void ram_W(void);
extern const u32 ram_W_mask[], ram_mask_4k[];
extern const u8 *_speedhack_pc, *_speedhack_pc2, *_speedhack_pcb, *_speedhack_pcb2;
extern u8 vt_cpu_x3;

/* vt_sta_iiy's register block: m6502_nz, A, Y (value << 24), cycles,
 * m6502_pc (the STA's operand on entry; the next opcode on return 1) */
EWRAM_BSS u32 vt_cpy_r[5];

/* k bytes, by the word where s and d agree mod 4 (newlib's memcpy went a
 * byte at a time: ~19 cycles a byte) */
__attribute__((optimize("O2", "no-tree-loop-distribute-patterns")))
static void vt_cpy_bytes(u8 *d, const u8 *s, u32 k)
{
	if (k >= 8 && !(((u32)d ^ (u32)s) & 3)) {
		while ((u32)d & 3) { *d++ = *s++; k--; }
		u32 *dw = (u32 *)d;
		const u32 *sw = (const u32 *)s;
		for (; k >= 16; k -= 16, dw += 4, sw += 4) {
			const u32 a = sw[0], b = sw[1], c = sw[2], e = sw[3];
			dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
		}
		for (; k >= 4; k -= 4) *dw++ = *sw++;
		d = (u8 *)dw;
		s = (const u8 *)sw;
	}
	while (k--) *d++ = *s++;
}

__attribute__((optimize("O2")))
int vt_cpy_c(void *const *mmap, void *const *optbl, u8 *zp, u32 *r)
{
	const u8 *pc = (const u8 *)r[4];	/* P + 3 */
	const void *h = optbl[pc[2]];
	u32 len, n = 0, form;			/* 0 BNE, 1 CPY/BNE, 2 CPY/BCC */
	if (h == (void *)_D0 || h == (void *)_D0y) {
		form = 0;
		len = 7;
	} else if (h == (void *)_C0) {
		n = pc[3];
		h = optbl[pc[4]];
		if (h == (void *)_D0 || h == (void *)_D0y) form = 1;
		else if (h == (void *)_90 || h == (void *)_90y) form = 2;
		else return 0;
		len = 9;
	} else
		return 0;
	const u8 *const P = pc - 3;
	if ((s8)P[len - 1] != -(s32)len) return 0;
	if (optbl[P[0]] != (void *)_B1) return 0;
	const u8 *const after = P + len, *const bop = after - 2;
	if (_speedhack_pc == after || _speedhack_pcb == after ||
	    _speedhack_pc2 == bop || _speedhack_pcb2 == bop ||
	    _speedhack_pc == bop || _speedhack_pcb == bop ||
	    _speedhack_pc2 == after || _speedhack_pcb2 == after)
		return 0;

	const u32 zs = P[1], zd = pc[0];
	const u32 bs = zp[zs] | zp[(zs + 1) & 0xFF] << 8;
	const u32 bd = zp[zd] | zp[(zd + 1) & 0xFF] << 8;
	const u32 y0 = r[2] >> 24, y1 = (y0 + 1) & 0xFF;

	/* this turn's branch, and the Y of the last turn (its branch not taken) */
	u32 t0, ex;
	if (form == 0) { t0 = y1 != 0; ex = 255; }
	else if (form == 1) { t0 = y1 != n; ex = (n - 1) & 0xFF; }
	else { t0 = y1 < n; ex = n - 1; }
	u32 yf = y0;
	if (t0) {
		if (y0 >= ex) return 0;		/* Y would wrap first */
		yf = ex;
	}

	/* the STA's bytes: bd + y0 .. bd + yf, plain RAM above the zero page */
	if (bd + yf > 0x1FFF || mmap[-1] != (void *)ram_W) return 0;
	const u32 m = ram_W_mask[0] == ram_mask_4k[0] ? 0xFFF : 0x7FF;
	const u32 dlo = (bd + y0) & m, dhi = (bd + yf) & m;
	if (dlo > dhi || dlo < 0x100) return 0;
	u8 *const d = zp + dlo - y0;		/* d[y] */
	if (P + len > zp + dlo && P <= zp + dhi) return 0;

	/* the LDA's bytes: bs + y0 + 1 .. bs + yf, from one 8K of cart ROM */
	const u8 *s = 0;
	if (t0) {
		const u32 lo = bs + y0 + 1, hi = bs + yf, b = lo >> 13;
		if (hi > 0xFFFF || hi >> 13 != b) return 0;
		const void *rh = optbl[-1 - (s32)b];
		if (rh != (void *)rom_R80 && rh != (void *)rom_RA0 &&
		    rh != (void *)rom_RC0 && rh != (void *)rom_RE0)
			return 0;
		s = (const u8 *)mmap[b] + bs;	/* s[y] = byte at bs + y */
	}

	const s32 u = vt_cpu_x3 ? 256 : 3 * 256;	/* one 6502 cycle */
	const u32 cpy = form ? 2 : 0;
	const u32 bpc = ((u32)after ^ (u32)P) & 0xFF00 ? 1 : 0;
	const s32 tk = (s32)(3 + bpc) * u, nt = 2 * u;	/* branch taken / not */
	s32 cyc = (s32)r[3];

	/* the rest of this turn: STA, INY, [CPY], branch */
	s32 c = (s32)(6 + 2 + cpy) * u + (t0 ? tk : nt);
	if (cyc - c < 0) return 0;
	cyc -= c;
	u32 a = r[1] >> 24;
	d[y0] = (u8)a;
	u32 y = y1;
	const u8 *npc = after;
	if (t0) {
		/* whole turns from y1: LDA, STA, INY, [CPY], branch.  Those with
		 * the branch taken (y < yf) cost c0, or c0 + u once the LDA
		 * crosses a page (y >= pcy); as many as fit run, in at most two
		 * runs of one cost each, then the last turn (y == yf) if it fits.
		 * A turn that does not fit is left to the interpreter, at the LDA. */
		const s32 c0 = (s32)(5 + 6 + 2 + cpy) * u + tk;
		const u32 pcy = 256 - (bs & 0xFF);
		u32 e = yf < pcy ? yf : pcy, cnt = 0;
		npc = P;
		for (s32 cc = c0;; cc += u) {
			if (y < e) {
				u32 k = e - y;
				if ((s32)(k * (u32)cc) > cyc) k = (u32)cyc / (u32)cc;
				cyc -= (s32)(k * (u32)cc);
				vt_cpy_bytes(d + y, s + y, k);
				y += k;
				cnt += k;
				if (y < e) break;
			}
			if (e == yf) break;
			e = yf;
		}
		if (y == yf) {			/* the branch falls through */
			c = c0 - tk + nt + (yf >= pcy ? u : 0);
			if (cyc - c >= 0) {
				cyc -= c;
				d[yf] = s[yf];
				y = (yf + 1) & 0xFF;
				npc = after;
				cnt++;
			}
		}
		if (cnt) a = d[(y - 1) & 0xFF];
	}

	/* registers as the last INY / CPY left them */
	r[0] = (u32)((s32)((y - n) << 24) >> 24);
	if (form) {
		if (y >= n) cyc |= 1;		/* CYC_C */
		else cyc &= ~1;
	}
	r[1] = a << 24;
	r[2] = y << 24;
	r[3] = (u32)cyc;
	r[4] = (u32)npc;
	return 1;
}
