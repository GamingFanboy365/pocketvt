#include "equates.h"

 .align
 .pool
 .text
 .align
 .pool

@	.include "equates.h"
@	.include "mem.h"
@	.include "6502mac.h"
@	.include "6502.h"
@	.include "cart.h"
@	.include "memory.h"
@	.include "io.h"
@	.include "ppu.h"
@	.include "sound.h"

	@IMPORT speedhack_manager
	
	global_func call_quickhackfinder
	global_func set_cpu_hack
	
	.global SPEEDHACK_TEMP_BUF
	.global SPEEDHACK_INCS
	.global speedhacks
	global_func cpuhack_reset

	global_func dobnehack
	global_func dobranchhackjmp
	global_func dobranchhack2
	
	@imports from 6502.s
	@IMPORT branchhack_back
	
	@IMPORT _10
	@IMPORT _30
	@IMPORT _50
	@IMPORT _70
	@IMPORT _90
	@IMPORT _B0
	@IMPORT _D0
	@IMPORT _F0
	@IMPORT _4C

	@IMPORT _10y
	@IMPORT _30y
	@IMPORT _50y
	@IMPORT _70y
	@IMPORT _90y
	@IMPORT _B0y
	@IMPORT _D0y
	@IMPORT _F0y
	@IMPORT _4Cy

normalops:
	.word _10,_30,_50,_70,_90,_B0,_D0,_F0,_4C
	.global speedhackops	@ s.88: vt_regs.c re-installs a hack after a $4169 toggle
speedhackops:
#if VT09_ENCRYPTION
	@ s.86: JMP keeps the VT09 encryption commit (op_vt_JMP_abs)
	.word _10y,_30y,_50y,_70y,_90y,_B0y,_D0y,_F0y,op_vt_JMP_absy
#else
	.word _10y,_30y,_50y,_70y,_90y,_B0y,_D0y,_F0y,_4Cy
#endif

cpuhack_reset:
	stmfd sp!,{r3,lr}
	@erase all speedhacks
	mov r1,#0
	str_ r1,speedhack_pc
	str_ r1,speedhack_pc2
	str_ r1,speedhack_pcb
	str_ r1,speedhack_pcb2
	ldr r0,=speedhacks
	mov r2,#64
	bl memset32_
	
	adr r2,normalops
	mov r0,#0x10
	ldr r1,=op_table
	mov r12,#8
0:
	ldr r3,[r2],#4
	str r3,[r1,r0,lsl#2]
	add r0,r0,#0x20
	subs r12,r12,#1
	bne 0b	
	ldr r3,[r2],#4
	mov r0,#0x4C
	str r3,[r1,r0,lsl#2]

#if VT_MODE
	@ ------------------------------------------------------------------
	@ The block above just stomped op_table[0x10/0x30/0x50/0x70/0x90/
	@ 0xB0/0xD0/0xF0/0x4C] with the *stock* (canonical) branch handlers.
	@ For VT carts that boot with opcode encryption enabled (Lonely
	@ Island et al. -- submapper >= 12), this destroys the permutation
	@ vt_rebuild_optable() installed at vt_reset time, sending fetched
	@ branch bytes to the wrong handler (e.g. encrypted 0xB0 from PRG
	@ should dispatch as _D0=BNE under sub-mapper-15, but cpuhack_reset
	@ above just wrote _B0=BCS there).  Re-run the permutation now so
	@ those nine slots get their encrypted-form handlers reinstalled.
	@
	@ Cheap: vt_rebuild_optable is O(256) IWRAM writes and runs only on
	@ cart reset.  Safe for non-VT carts: vt_active is 0, so we skip.
	@ Safe for VT carts with encryption disabled (sub < 12): the rebuild
	@ does an identity copy, leaving the stock handlers in place.
	@ ------------------------------------------------------------------
	ldr r0,=_D0y
	mov r1,#0xFF
	strb r1,[r0,#16]	@ s.103: no slot B BNE length (new_speed_hack.c)
	ldr r0,=vt_active
	ldrb r0,[r0]
	cmp r0,#0
	beq 1f
	bl_long vt_rebuild_optable
1:
#endif
	
	ldmfd sp!,{r3,lr}
	bx lr

 .align
 .pool
 .section .vram1, "ax", %progbits
 .subsection 3
 .align
 .pool

call_quickhackfinder:
	@r0 = hack number
	@new code was added, TESTME
	@was hack used?
	ldr addy,=speedhacks
	add addy,addy,r0,lsl#4
	ldr   r1,[addy,#4]
	tst   r1,#0x0000FF00 @test hack was used
	beq 0f
	
	bic r1,r1,#0x00FF0000 @clear frames_hack_not_used
	bic r1,r1,#0x0000FF00 @clear hack was used
	str r1,[addy,#4]
	@check if we're installing the PPU hack
	ldr r0,=ppustat_
	ldrb r0,[r0]
	and r0,r0,#0x40
	mov r0,r0,lsr#6
	@maybe include code to make it not pick itself again
	b_long set_cpu_hack
0:
	stmfd sp!,{r3,lr}
	mov r2,r0
	mov r0,m6502_pc
	ldr_ r1,lastbank
	
	blx_long speedhack_manager_regs	@ s.92: via the ROM stub below (A/X/Y for find_idle_loop)
	
	ldmfd sp!,{r3,pc}

@typedef struct
@{
@	const u8 *hack_pc;
@	u8 num_incs;
@	u8 hack_was_used;
@	u8 frames_hack_not_used;
@	u8 __;
@	u32 cycles_per_iteration;
@	u32 divider;
@} speedhack_T;

	@ s.86: get_instruction_number and set_cpu_hack run at most once per
	@ frame; they live in ROM so .vram1 has room for the hot paths.
 .text
 .align

@ s.98: dobranchhack (6502.s) for the second hack, slot 2: as dobranchhack2,
@ in ROM because .vram1 is full (it runs once per timeslice at most).
	.global dobranchhack2b
dobranchhack2b:
	tst cycles,#BRANCH
	orr cycles,cycles,#BRANCH
	beq 5f
	mov r2,#2
	bl_long usespeedhack_r2
5:
	ldrsb r0,[m6502_pc,#-1]
	b_long branchhack_back

@ s.102: a taken branch with the hack handlers' patched length that neither
@ slot holds (dobranchhack, dobranchhackbne in 6502.s).  When it is Bxx *-4
@ over a 2-byte zero-page read (LDA/LDX/LDY/CMP/CPX/CPY/BIT zp), every turn
@ reads the same byte and branches the same way until an interrupt changes
@ RAM, so whole turns are skipped up to the end of the timeslice, as a slot's
@ hack does (second chance included).  It only sees branches of the length
@ a slot patched, so it works while a slot holds a *-4 branch of the same
@ opcode.  Math Genius waits in LDA $04 / BNE and CMP $0A / BNE besides its
@ main loop: three loops for two slots, and the one left out spun unhacked
@ for ~8 NES frames of each idle phase (three GBA frames each at CPU x3).
@ In: r0 = the branch offset, m6502_pc past it.  Out: branchhack_back, r0 kept.
	.global vt_branch4_generic
vt_branch4_generic:
#ifdef VT_NO_B4
	b_long branchhack_back		@ DIAGNOSTIC: no skip for unheld *-4 loops
#endif
	cmn r0,#4
	bne_long branchhack_back
	ldrb r1,[m6502_pc,#-4]
	ldr r2,=vt_active
	ldrb r2,[r2]
	cmp r2,#0
	ldrne r2,=vt_op_dec_p		@ the opcode the byte runs (VT encryption)
	ldrne r2,[r2]
	ldrneb r1,[r2,r1]
	cmp r1,#0xA5			@ LDA zp
	cmpne r1,#0xA6			@ LDX zp
	cmpne r1,#0xA4			@ LDY zp
	cmpne r1,#0xC5			@ CMP zp
	cmpne r1,#0xE4			@ CPX zp
	cmpne r1,#0xC4			@ CPY zp
	cmpne r1,#0x24			@ BIT zp
	bne_long branchhack_back
	tst cycles,#BRANCH		@ second chance, as dobranchhack2
	orr cycles,cycles,#BRANCH
	beq_long branchhack_back
	sub r1,m6502_pc,#4		@ a turn: zp read 3 + taken branch 3, +1 across a page
	eor r1,r1,m6502_pc
	ands r1,r1,#0xFF00
	movne r1,#1
	ldr r2,=vt_cpu_x3		@ dots a cycle: 1 at VT369 CPU x3, else 3
	ldrb r2,[r2]
	cmp r2,#0
	orreq r1,r1,#2
	adr r2,vt_b4_tab
	add r2,r2,r1,lsl#3
	ldmia r2,{r1,r2}		@ r1 = dots a turn, r2 = 2^32 / r1 rounded up
	mov r12,cycles,asr#CYC_SHIFT
	umull r0,r12,r2,r12		@ r12 = whole turns left in the timeslice
	mul r2,r12,r1
	sub cycles,cycles,r2,lsl#CYC_SHIFT
	mvn r0,#3			@ r0 = -4 again
	b_long branchhack_back
vt_b4_tab:
	.word 6, 0x2AAAAAAB, 7, 0x24924925, 18, 0x0E38E38F, 21, 0x0C30C30D
	.ltorg

@ s.92: call_quickhackfinder (.vram1) calls speedhack_manager through here.
@ The 6502's A, X and Y are still in r5-r7 (value << 24); find_idle_loop
@ (new_speed_hack.c) starts its simulation from them.  In ROM, so .vram1 only
@ had a literal changed.  s.98: also its flags, m6502_nz (r3: N = bit 31,
@ Z = low byte zero) and cycles (r8: C and V in the low bits): the 6502 often
@ stops just before a branch, and with the flags unknown the simulation gave
@ up there (Funny Coins at 16 fps).
	.global speedhack_manager_regs
speedhack_manager_regs:
	ldr r12,=vt_isim_regs
	stmia r12!,{r5-r7}
	stmia r12,{r3,r8}
	ldr r12,=speedhack_manager
	bx r12
	.ltorg

get_instruction_number:
	@addy = speedhack pc
	@output: r0=number of instruction (0-8), r1=instruction byte (the
	@ op_table index), r2 = the opcode it runs
	@returns eq if invalid
	movs addy,addy
	bxeq lr
	ldrb r1,[addy]
	mov r2,r1
#if VT_MODE
	@ s.86: under VT opcode encryption the byte in PRG is not the opcode
	@ it runs; classify the decoded opcode, index op_table by the raw byte.
	ldr r0,=vt_active
	ldrb r0,[r0]
	cmp r0,#0
	ldrne r2,=vt_op_dec_p
	ldrne r2,[r2]
	ldrneb r2,[r2,r1]
#endif
	cmp r2,#0x4C
	moveq r0,#8
	beq 1f
	and r0,r2,#0x1F
	cmp r0,#0x10
	bne 0f
	sub r0,r2,#0x10
	mov r0,r0,lsr#5
1:
	movs addy,addy
	bx lr
0:
	movs r0,#0
	bx lr

set_cpu_hack:
	@r0 = speedhack number
	@ ------------------------------------------------------------------
	@ Encryption-aware (s.86, replacing the session-11 scheme that knew
	@ only submapper 15's bit5<->6 swap and refused every other row).
	@ op_table[raw] holds the handler for the opcode raw DECODES to, so a
	@ hack goes in at the raw byte found in PRG and its type comes from
	@ the decoded opcode (vt_op_dec_p, set by vt_rebuild_optable).  The
	@ handler a removed hack gives back is vt_sh_norm[n] (the canonical
	@ table's, so op_vt_JMP_abs survives), and the default BNE hack goes
	@ to vt_sh_raw[6], the raw byte that decodes to $D0.
	@ ------------------------------------------------------------------
#if VT_MODE
	@ s.98: on a VT cart an empty sprite-0 slot (1) leaves slot 0's hack in.
	@ The frame end installs slot 1 whenever the frame had a sprite-0 hit,
	@ and with nothing in it every hack came out: Funny Coins' board loop
	@ (JMP $C21A) spun unhacked through its music start (10-40 fps).
	cmp r0,#1
	bne 1f
	ldr r1,=speedhacks+16
	ldr r1,[r1]
	cmp r1,#0
	bne 1f
	ldr r1,=vt_active
	ldrb r1,[r1]
	cmp r1,#0
	movne r0,#0
1:
#endif
	strb_ r0,speedhacknumber

	@if it matches target's speedhack_pc, abort early.  (TESTME)
	ldr addy,=speedhacks
	add addy,addy,r0,lsl#4
	ldr r1,[r12]
	ldr_ addy,speedhack_pc2
	cmp r1,addy
	bxeq lr
	
	@remove old hack (r12 = speedhack_pc2)
	stmfd sp!,{lr}
	bl get_instruction_number
	beq 0f
	ldr r2,=normalops
#if VT_MODE
	ldr r12,=vt_active
	ldrb r12,[r12]
	cmp r12,#0
	ldrne r2,=vt_sh_norm
#endif
	ldr r0,[r2,r0,lsl#2]
	ldr r2,=op_table
	str r0,[r2,r1,lsl#2]
0:
	@add the default BNE hack
	ldr r0,=_D0y
	ldr r2,=op_table+0xD0*4
#if VT_MODE
	ldr r1,=vt_active
	ldrb r1,[r1]
	cmp r1,#0
	ldrne r1,=vt_sh_raw
	ldrneb r1,[r1,#6]
	ldrne r2,=op_table
	addne r2,r2,r1,lsl#2
#endif
	str r0,[r2]
	@set branch length
	mov r2,#3
	strb r2,[r0,#12]
	
	ldrb_ r0,speedhacknumber
	ldr addy,=speedhacks
	add addy,addy,r0,lsl#4
	mov r1,#0
	strb r1,[addy,#5]
	
	ldr addy,[addy]
	movs r0,addy
	streq_ r0,speedhack_pc
	str_ r0,speedhack_pc2
	
	bl get_instruction_number
	beq 0f
	cmp r0,#8
	ldr r2,=speedhackops
	ldr r0,[r2,r0,lsl#2]
	ldr r2,=op_table
	str r0,[r2,r1,lsl#2]

	addne r1,addy,#2
	addeq r1,addy,#1
	str_ r1,speedhack_pc
	
	beq 0f	@if jmp, don't set branch length
	
	@set branch length
	ldrb r1,[r12,#1]
	rsb r1,r1,#0x100
	strb r1,[r0,#12]
	
0:
#if VT_MODE
	@ s.98: the second hack keeps its handler only while it differs from
	@ this one in opcode (new_speed_hack.c); r3 is m6502_nz
	stmfd sp!,{r3}
	bl_long vt_hack_b_check
	ldmfd sp!,{r3}
#endif
	ldmfd sp!,{lr}
	bx lr

 .align
 .pool
 .section .vram1, "ax", %progbits
 .subsection 3
 .align

dobnehack:
	@cycles per iteration = (2+3)*3 or (2+4)*3 if branch crosses page
	sub r0,m6502_pc,#3
	and r0,r0,#0xFF00
	and r1,m6502_pc,#0xFF00
	cmp r0,r1
	mov r2,#5*3
	movne r2,#6*3
	
	@get number of possible iterations
	mov r0,cycles,asr#CYC_SHIFT
	ldreq r1,=0x11111112	@1/15
	ldrne r1,=0x0E38E38F	@1/18
	umull addy,r1,r0,r1
	
	@r1 = iterations possible, r2 = cost per iteration
	
	@get instruction
	ldrb r0,[m6502_pc,#-3]
#if VT_MODE
	@ s.86: the opcode it runs (VT opcode encryption)
	ldr r12,=vt_active
	ldrb r12,[r12]
	cmp r12,#0
	ldrne r12,=vt_op_dec_p
	ldrne r12,[r12]
	ldrneb r0,[r12,r0]
#endif
	@is it a DEX CA \ DEY 88 \ INX E8 \ INY C8?
	cmp r0,#0xCA
	beq bnehack_dex
	cmp r0,#0x88
	beq bnehack_dey
	cmp r0,#0xE8
	beq bnehack_inx
	cmp r0,#0xE8
	bne 5f
bnehack_iny:  @TESTME
	@negate iterations and subtract 1
	rsbs r0,m6502_y,#0xFF000000
	beq 5f
	mov r0,r0,lsr#24
	cmp r1,r0
	@possible >= requested, run all requested
	addge m6502_y,m6502_y,r0,lsl#24
	@possible < requested, run all possible
	addlt m6502_y,m6502_y,r1,lsl#24
	b 0f
bnehack_inx:  @TESTME
	@negate iterations and subtract 1
	rsbs r0,m6502_x,#0xFF000000
	beq 5f
	mov r0,r0,lsr#24
	cmp r1,r0
	@possible >= requested, run all requested
	addge m6502_x,m6502_x,r0,lsl#24
	@possible < requested, run all possible
	addlt m6502_x,m6502_x,r1,lsl#24
	b 0f
bnehack_dey:	@TESTME
	@take away one iteration (let the last iteration happen naturally)
	subs r0,m6502_y,#0x01000000
	beq 5f
	mov r0,r0,lsr#24
	cmp r1,r0
	@possible >= requested, run all requested
	subge m6502_y,m6502_y,r0,lsl#24
	@possible < requested, run all possible
	sublt m6502_y,m6502_y,r1,lsl#24
	b 0f
bnehack_dex:	@TESTME
	@take away one iteration (let the last iteration happen naturally)
	subs r0,m6502_x,#0x01000000
	beq 5f
	mov r0,r0,lsr#24
	cmp r1,r0
	@possible >= requested, run all requested
	subge m6502_x,m6502_x,r0,lsl#24
	@possible < requested, run all possible
	sublt m6502_x,m6502_x,r1,lsl#24
0:
	mulge r0,r2,r0
	mullt r0,r2,r1
	
	@eat cycles
	sub cycles,cycles,r0,lsl#CYC_SHIFT
	b 5f

dobranchhackjmp:
	@second chance
	tst cycles,#BRANCH
	orr cycles,cycles,#BRANCH
	beq 6f
	
	bl usespeedhack
6:
#if VT09_ENCRYPTION
	b_long op_vt_JMP_abs
#else
	b_long _4C
#endif

dobranchhack2:
	@second chance
	tst cycles,#BRANCH
	orr cycles,cycles,#BRANCH
	beq 5f
	
	bl usespeedhack
5:
	ldrsb r0,[m6502_pc,#-1]
	b_long branchhack_back
	
usespeedhack:
	ldrb_ r2,speedhacknumber
	.global usespeedhack_r2		@ s.98: dobranchhack2b and op_vt_JMP_absy (6502_vt.s)
usespeedhack_r2:			@ come in here for slot 2, r2 = 2
	ldr r12,=speedhacks
	add r12,r12,r2,lsl#4
	stmfd sp!,{r2,r12,lr}
	
	ldr r1,[r12,#8]  @cycles_per_iteration
	
	mov r0,cycles,asr#CYC_SHIFT
	cmp r0,r1
	ldmltfd sp!,{r2,r12,pc}
	ldr r12,[r12,#12] @divider
	umull r2,r0,r12,r0
	mul r1,r0,r1	@multiply again
	sub cycles,cycles,r1,lsl#CYC_SHIFT
	
	ldmfd sp!,{r2,r12,lr}
	
	mov r1,#1
	strb r1,[r12,#5] @was used
	ldrsb r1,[r12,#4] @num incs
	movs r1,r1
	bxeq lr
	bmi 1f
	
	stmfd sp!,{r3}
	mov r3,r0
	
	ldr r12,=SPEEDHACK_INCS
	add r12,r12,r2,lsl#5
	@do the incs
0:
	ldrh r2,[r12],#2
	and r0,r2,#0xE000
	ldr r0,[m6502_mmap,r0,lsr#11]
	add r0,r0,r2
	ldrb r2,[r0]
	add r2,r2,r3
	strb r2,[r0]
	subs r1,r1,#1
	bne 0b
	ldmfd sp!,{r3}
	bx lr

1:
	@konami hack
	and r1,r1,#0x7F
	cmp r1,#8
	bxgt lr
	
	cmp r1,#5
	
	adr r2,konamihacklist
	ldr r1,[r2,r1,lsl#2]
	
	@copy 16 words
	stmfd sp!,{r4,r6,r7,lr}
	sub sp,sp,#0x40

	blt 1f  @skip copy to stack if it's a hack bypassable by multiplication

	mov r2,sp
	
	ldmia r1!,{r4,r6,r7,lr}
	stmia r2!,{r4,r6,r7,lr}
	ldmia r1!,{r4,r6,r7,lr}
	stmia r2!,{r4,r6,r7,lr}
	ldmia r1!,{r4,r6,r7,lr}
	stmia r2!,{r4,r6,r7,lr}
	ldmia r1!,{r4,r6,r7,lr}
	stmia r2!,{r4,r6,r7,lr}
	
	mov r1,sp
1:
	@get carry flag
	movs r2,cycles,lsr#1

	ldrb r6,[m6502_pc,#-2]
	ldrb r7,[m6502_pc,#-4]
	ldrb r2,[cpu_zpage,r6]
	ldrb r12,[cpu_zpage,r7]
	
	mov r2,r2,lsl#24
	mov r12,r12,lsl#24
	
	adr lr,afterkonamihack
	bx r1

konamihacklist:
	.word konamihack0,konamihack1,konamihack2,konamihack3,konamihack4,konamihack5,konamihack6,konamihack7,konamihack8
afterkonamihack:
	@out: register A = var A
	@     write var A back to memory
	@     zero,sign flags based on var A
	@     carry,overflow flags based on PSR
	mov m6502_nz,r2,asr#24
	mov m6502_a,r2
	strb m6502_nz,[cpu_zpage,r6]
	b 0f
afterkonamihack2:
	@for Double Dribble
	@out: register A = r2-1
	@     write r2-1 back to memory
	@     zero,sign flags based on r2
	@     carry,overflow flags based on PSR
	sub m6502_a,r2,#0x01000000
	mov m6502_nz,r2,asr#24
	strb m6502_nz,[cpu_zpage,r6]
0:
	bic cycles,cycles,#CYC_C | CYC_V
	orrcs cycles,cycles,#CYC_C
	orrvs cycles,cycles,#CYC_V
	
	add sp,sp,#64
	
	ldmfd sp!,{r4,r6,r7,pc}

	
	@r0 = number of iterations
	@r6 = guessed address of A @(PC-2)
	@r7 = guessed address of B @(PC-4)
	@r2 = value of guessed A
	@r12 = value of guessed B
	@carry in as current carry flag
konamihack0:   @mostgames
	@inc A
	@clc
	@lda A
	@adc B
	@sta A
	sub r0,r0,#1
	
	add r1,r12,#0x01000000
	mla r2,r0,r1,r2
	add r2,r2,#0x01000000
	adds r2,r2,r12
	bx lr

@const u8 konami_speedhack_0[]={ 0xE6,_XXX,0x18,0xA5,_XXX,0x65,_YYY,0x85,_XXX };  //A+=N*(B+1)   mostgames
@const u8 konami_speedhack_1[]={ 0xA5,_XXX,0x18,0x65,_YYY,0x85,_YYY }; //B+=A*N                  lifeforce

konamihack1:   @lifeforce
	ldrb r7,[m6502_pc,#-7]
	ldrb r12,[cpu_zpage,r7]
	mov r12,r12,lsl#24
	@lda B
	@clc
	@adc A
	@sta A
konamihack2:   @cv2
	@lda A
	@clc
	@adc B
	@sta A
	sub r0,r0,#1
	mla r2,r0,r12,r2
	adds r2,r2,r12
	bx lr

@const u8 konami_speedhack_2[]={ 0xA5,_XXX,0x18,0x65,_YYY,0x85,_XXX }; //A+=B*N                   cv2

@const u8 konami_speedhack_3[]={ 0xA5,_XXX,0x38,0x65,_YYY,0x85,_XXX }; //A+=(B+1)*N              jarin ko chie

konamihack4:   @goonies2
	@lda B
	@sec
	@adc A
	@sta A
	ldrb r7,[m6502_pc,#-7]
	ldrb r12,[cpu_zpage,r7]
	mov r12,r12,lsl#24
konamihack3:   @jarin ko chie
	@lda A
	@sec
	@adc B
	@sta A
	sub r0,r0,#1
	add r1,r12,#0x01000000
	mla r2,r0,r1,r2
	cmp r0,r0
	mov r1,r12,lsr#24
	subcs r1,r1,#0x00000100
	adcs r2,r2,r1,ror#8
	bx lr

@const u8 konami_speedhack_4[]={ 0xA5,_XXX,0x38,0x65,_YYY,0x85,_YYY }; //B+=(A+1)*N              goonies2

@const u8 konami_speedhack_5[]={ 0xA5,_XXX,0x65,_YYY,0x85,_XXX,0xE6,_XXX }; //A+=B+carry , A++   ddribble

konamihack5:   @ddribble
	ldrb r7,[m6502_pc,#-6]
	ldrb r12,[cpu_zpage,r7]
	mov r12,r12,lsl#24
	@lda A
	@adc B
	@sta A
	@inc A
0:
	mov r1,r12,lsr#24
	subcs r1,r1,#0x00000100
	adcs r2,r2,r1,ror#8
	add r2,r2,#0x01000000
	sub r0,r0,#1
	movs r0,r0  @test if r0==0 without touching carry or overflow flags
	bne 0b
	add pc,lr,#afterkonamihack2-afterkonamihack

@const u8 konami_speedhack_6[]={ 0xE6,_XXX,0xA5,_XXX,0x65,_YYY,0x85,_XXX }; //A++ , A+=B+carry   superc

konamihack6:   @superc
	@inc A
	@lda A
	@adc B
	@sta A
0:
	add r2,r2,#0x01000000
	mov r1,r12,lsr#24
	subcs r1,r1,#0x00000100
	adcs r2,r2,r1,ror#8
	sub r0,r0,#1
	movs r0,r0  @test if r0==0 without touching carry or overflow flags
	bne 0b
	@out: register A = var A
	@     write var A back to memory
	@     zero,sign flags based on var A
	@     carry,overflow flags based on PSR
	bx lr

@const u8 konami_speedhack_7[]={ 0xA5,_XXX,0x65,_YYY,0x85,_YYY }; //B+=A+carry                   contra

konamihack7:   @contra
	ldrb r7,[m6502_pc,#-6]
	ldrb r12,[cpu_zpage,r7]
	mov r12,r12,lsl#24
	@lda B
	@adc A
	@sta A
konamihack8:  @gradius2
	@lda A
	@adc B
	@sta A
0:	
	mov r1,r12,lsr#24
	subcs r1,r1,#0x00000100
	adcs r2,r2,r1,ror#8
	sub r0,r0,#1
	movs r0,r0  @test if r0==0 without touching carry or overflow flags
	bne 0b
	@out: register A = var A
	@     write var A back to memory
	@     zero,sign flags based on var A
	@     carry,overflow flags based on PSR
	bx lr

 .section .data.107, "w", %progbits

	.global _speedhack_pc, _speedhack_pc2	@ ppu_vt.c vt_prg_evict relocates them (guide s.77)
_speedhack_pc: .word 0
_speedhack_pc2: .word 0
	@ s21b6b: the storage label MUST follow the block's _name convention.
	@ Plain 'sh_encrypted' is ALSO the equates.h offset symbol (0x82C), and
	@ the equate wins, so ldr rX,=sh_encrypted loaded 0x82C and every write
	@ to this flag went to a dead address (mGBA: Bad memory Store8 0x82C).
	.global _sh_encrypted
_sh_encrypted: .byte 0
	.align
_speedhacknumber: .byte 0
 .byte 0
 .byte 0
 .byte 0
	.global _speedhack_pcb, _speedhack_pcb2	@ s.98: the second hack (slot 2)
_speedhack_pcb: .word 0
_speedhack_pcb2: .word 0
 	.global _deadbeef
_deadbeef: .word 0xDEADBEEF
 
