@ vt_ovl.s -- the VT IWRAM overlay (guide s.96)
@
@ IWRAM is full, but the IWRAM code of konami.o, map023771.o, map1.o, map4.o
@ and map9.o (1372 bytes, gathered at the end of .iwram by gba_cart_my.ld)
@ is dead while a VT cart runs.  loadcart.c (iwram_ovl_select) copies this
@ blob over it for a VT cart and puts the mapper code back for any other.
@ The hot loops below ran as ARM or Thumb from cart ROM at 3-6 cycles an
@ instruction; here they run at 1.
@
@ Everything is position-independent: branches and adr only, and the blob
@ keeps its own literal pool.  C calls the routines through pointers set by
@ iwram_ovl_select (NULL while the blob is not installed: C does the work);
@ vto_jmp and vto_sta are opcode handlers, put in op_table by
@ vt_patch_optable.  The linker script asserts vto_end - vto_blob fits.
@ s.106: the window held a linker veneer (__vt_bk_slot_get_veneer, now gone
@ through long_call) 4-8 bytes past the old blob's end; check_globals.py
@ refuses a veneer in it.  The blob fills the build_pvt window exactly
@ (1372 bytes) and leaves 4 on the devkitARM link.

#include "equates.h"

	.section .text.vt_ovl, "ax", %progbits
	.arm
	.align 2
	.global vto_blob, vto_swap, vto_dec48, vto_fend, vto_sta, vto_jmp, vto_step, vto_mix, vto_end

VT_CPY_MIN = 16		@ s.106: fewer turns left than this run in the interpreter (6502_vt.s too)

vto_blob:

@ ----------------------------------------------------------------------------
@ vto_swap(void **t, const u16 *pairs, u32 n): exchanges t[a] and t[b] for
@ each pair (a | b << 8).  vt_regs.c vt_optable_toggle: a $4169 toggle.
@ ----------------------------------------------------------------------------
vto_swap:
	cmp r2,#0
	bxeq lr
	stmfd sp!,{r4,r5}
1:	ldrh r3,[r1],#2
	and r12,r3,#0xFF
	mov r3,r3,lsr#8
	ldr r4,[r0,r12,lsl#2]
	ldr r5,[r0,r3,lsl#2]
	str r5,[r0,r12,lsl#2]
	str r4,[r0,r3,lsl#2]
	subs r2,r2,#1
	bne 1b
	ldmfd sp!,{r4,r5}
	bx lr

@ ----------------------------------------------------------------------------
@ vto_dec48(vt369_d48 *s, u32 k), k >= 1: k ticks of a playing 48-nibble
@ channel inside one half-frame (vt369_snd.c vt369_play48; vt369_dec48_c is
@ the same in C).  s: p, mix, frame, pos, last, out, vol, row (0-15), mode
@ (lead >> 4 & 3), as words; p, mix, frame, pos, last and out are written
@ back.  An even pos takes the next byte, an odd one its high nibble.
@ ----------------------------------------------------------------------------
vto_dec48:
	stmfd sp!,{r4-r9,r11,lr}
	mov r11,r0
	ldmia r0,{r0,r2,r3,r4,r5,r6,r7,r8,r9}
	adr r12,vto_step
	add r8,r12,r8,lsl#4		@ the row
	add pc,pc,r9,lsl#2		@ by prediction mode
	nop
	b d48_m0
	b d48_m1
	b d48_m2
	b d48_m3

	.macro D48 m
d48_m\m:
1:	tst r4,#1
	ldreqb r3,[r0],#1		@ even: next byte, low nibble
	andeq r12,r3,#15
	movne r12,r3,lsr#4		@ odd: high nibble
	ldrsb r12,[r8,r12]		@ step
	.if \m == 1
	add r12,r12,r6			@ + out
	.endif
	.if \m == 2
	add r12,r12,r6,lsl#1		@ + 2 out - last
	sub r12,r12,r5
	.endif
	.if \m == 3
	add r12,r12,r6			@ + out - (last >> 1)
	sub r12,r12,r5,asr#1
	.endif
	mov r5,r6			@ last = out
	mov r12,r12,lsl#24
	mov r6,r12,asr#24		@ out = (s8)o
	ldr lr,[r2]
	mla lr,r6,r7,lr			@ *mix++ += out * vol
	str lr,[r2],#4
	add r4,r4,#1
	subs r1,r1,#1
	bne 1b
	b d48_done
	.endm

	D48 0
	D48 1
	D48 2
	D48 3

d48_done:
	stmia r11,{r0,r2,r3,r4,r5,r6}
	ldmfd sp!,{r4-r9,r11,lr}
	bx lr

@ ----------------------------------------------------------------------------
@ vto_fend(u16 *b, u32 set2): the 240 BG0CNT line values (b word-aligned):
@ bits 2, 3 and 7 cleared, then set ORed in (ppu_vt369.c vt369_frame_end).
@ ----------------------------------------------------------------------------
@ s.106: a word a turn (was four: ~600 cycles a NES frame slower) and set2
@ = set in both halves, which made room for vto_sta.
vto_fend:
	mov r12,#120
1:	ldr r2,[r0]
	bic r2,r2,#0x8C
	bic r2,r2,#0x8C0000
	orr r2,r2,r1
	str r2,[r0],#4
	subs r12,r12,#1
	bne 1b
	bx lr

@ ----------------------------------------------------------------------------
@ s.106: vto_sta: STA ($nn),Y on a VT cart (op_table, the byte that decodes
@ to $91; vt_patch_optable), the IWRAM front of vt_sta_iiy (6502_vt.s).  Not
@ followed by INY, or followed by INY and an operand byte within VT_CPY_MIN
@ above Y (a CPY #n loop with few turns left, or the end of a BNE loop),
@ the interpreter's _91 runs; anything else goes to vt_sta_iiy_go in ROM,
@ which runs a copy loop natively (vt_cpyloop.c) or falls back to _91.
@ ----------------------------------------------------------------------------
vto_sta:
	ldrb r1,[m6502_pc,#1]
	ldr r1,[m6502_optbl,r1,lsl#2]
	ldr r2,vto_l_c8
	cmp r1,r2
	ldrne pc,vto_l_91
	ldrb r1,[m6502_pc,#3]
	rsb r1,m6502_y,r1,lsl#24
	cmp r1,#(VT_CPY_MIN + 1) << 24
	ldrlo pc,vto_l_91
	ldr pc,vto_l_go
vto_l_c8: .word _C8
vto_l_91: .word _91
vto_l_go: .word vt_sta_iiy_go

@ ----------------------------------------------------------------------------
@ vto_jmp: JMP abs on a VT cart (op_table[$4C], or the raw byte that decodes
@ to it), installed by vt_patch_optable (6502_vt.s) while the blob is in.
@ It is op_vt_JMP_abs there, the VT09 encryption commit and the "jmp *"
@ skip, run from IWRAM: from cart ROM the wrapper cost Hex City X, ~1000
@ JMPs a NES frame, 42K cycles of its 280K, and 78K with the skip (s.97).
@ _4C (IWRAM) still makes the jump and charges it, so the cost immediate
@ vt_cpu_x3_set patches stays there (it never patches the blob's copy).
@ ----------------------------------------------------------------------------
vto_jmp:
	ldr r2,=vt
	ldrb r0,[r2,#0x21]		@ encryption_pending
	cmp r0,#0
	bne 2f
1:
#ifdef VT_NO_JMPSKIP
	ldr pc,=_4C			@ s.106: the skip below is compiled out, so the blob still fits
#else
	ldrb r0,[m6502_pc]
	ldrb r1,[m6502_pc,#1]
	ldr_ r2,lastbank
	orr r0,r0,r1,lsl#8		@ target
	sub r2,m6502_pc,r2
	sub r2,r2,#1			@ this JMP's own address
	cmp r0,r2
	ldrne pc,=_4C
	ldr r1,=vt_cpu_x3
	ldrb r1,[r1]
	cmp r1,#0
	movne r1,#3			@ dots a turn
	moveq r1,#9
	ldrne r2,=0x55555556		@ 2^32/3, rounded up
	ldreq r2,=0x1C71C71D		@ 2^32/9, rounded up
	mov r0,cycles,asr#CYC_SHIFT
	cmp r0,r1
	ldrlt pc,=_4C
	umull addy,r2,r0,r2		@ r2 = turns
	mul r0,r2,r1
	sub cycles,cycles,r0,lsl#CYC_SHIFT
	ldr pc,=_4C
#endif
2:	ldrb r0,[r2,#0x22]		@ encryption_next
	strb r0,[r2,#0x20]		@ -> encryption_active
	mov r0,#0
	strb r0,[r2,#0x21]
	b 1b

	.ltorg
	.align 2
@ vt369_step (vt369_snd.c), copied in by iwram_ovl_select
vto_step:
	.space 256
@ s.96: the sound fill's 128 mix words (vt369_snd.c vt369_mixp)
vto_mix:
	.space 512
vto_end:
