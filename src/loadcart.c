#include "includes.h"
#include "vt_regs.h"
#include "ppu_vt.h"

extern u64 simpleswap32(u32 *A, u32 *B, u32 sizeInBytes);

EWRAM_BSS char rom_is_compressed=0;	//The loaded rom is compressed
EWRAM_BSS char ewram_owner_is_sram=0;	//After reading SRAM to the buffer, rom needs to be re-decompressed
//char sprite_vram_in_use=0;	//this forbids using the cheat finder
EWRAM_BSS char do_not_decompress=0;	//while loading state, do not decompress rom, just build tables
EWRAM_BSS char do_not_reset_all=0;	//when loading an old savestate, do not call "reset all"

EWRAM_BSS u32 my_checksum=0;	//set by init_cache, called by loadcart
/* s.95: the top of the EWRAM heap the cart leaves to the ROM cache: init_cache
 * carves the bank tables (and on a UM6578 cart its RAM block, on a four-screen
 * cart the scanline buffers) off the top.  The savestate and SRAM buffers
 * (sram.c) borrow the heap below it and must not cross it. */
EWRAM_BSS u8 *ewram_heap_end;
/* s.95: the PRG copies init_cache makes for speed: into the EWRAM heap (the
 * whole PRG of a cart up to 128K, the 32K twin the raster-split slots move the
 * 6502 onto) and into VRAM (char blocks 2/3, OBJ 0x06010000).  The SRAM and
 * savestate menus overwrite the heap; on a VT or UM6578 cart redecompress
 * repeats only the EWRAM copies, because a full init_cache would also copy PRG
 * back over VRAM that the VT tile, sprite and split-slot caches have taken
 * (with the 6502 moved onto the twins).  The VRAM copies are repeated only
 * when init_cache skipped them: a state being loaded (do_not_decompress). */
#define HEAP_COPIES 6
EWRAM_BSS u8 *heap_copy_dst[HEAP_COPIES];
EWRAM_BSS const u8 *heap_copy_src[HEAP_COPIES];
EWRAM_BSS u32 heap_copy_len[HEAP_COPIES];
EWRAM_BSS u8 heap_copy_n;
EWRAM_BSS u8 heap_copy_vram_pending;

static void rec_copy(u8 *dst, const u8 *src, u32 len)
{
	if (heap_copy_n < HEAP_COPIES)
	{
		heap_copy_dst[heap_copy_n]=dst;
		heap_copy_src[heap_copy_n]=src;
		heap_copy_len[heap_copy_n]=len;
		heap_copy_n++;
	}
	if (do_not_decompress)
	{
		heap_copy_vram_pending=1;
		return;
	}
	memcpy32(dst,src,len);
}

void redecompress()
{
	u8 *nesheader=rombase-16;
	if (cartflags&TRAINER) nesheader-=512;
	
	ewram_owner_is_sram=0;
#if VT_MODE
	if ((mapper==253 || mapper==UM6578_MAPPER) && !rom_is_compressed)	//s.95
	{
		int i;
		for (i=0;i<heap_copy_n;i++)
		{
			if ((u32)heap_copy_dst[i] < 0x03000000 || heap_copy_vram_pending)
				memcpy32(heap_copy_dst[i],heap_copy_src[i],heap_copy_len[i]);
		}
		heap_copy_vram_pending=0;
		return;
	}
#endif
	init_cache(nesheader,0);
}


/* ------------------------------------------------------------------ *
 * s21b41: CPU RAM size by NES 2.0 extended console type.
 *
 * The stock NES has 2 KiB of CPU RAM mirrored 4x across $0000-$1FFF.
 * VT09, VT32 and VT369 have 4 KiB, mirrored 2x.  NintendulatorNRS
 * encodes this as CPU_VT09 : CPU_OneBus(0, 4096, RAM) -- for VT09 it is
 * the ONLY difference from VT03.
 *
 * We cannot simply grow NES_RAM: IWRAM has 508 free bytes above .bss and
 * below the usr stack, so a 2 KiB bump would land in the stacks (the fault
 * MAINTAINERS_GUIDE section 4 already records once).  Instead the upper
 * 2 KiB overlays the first 2 KiB of NES_SRAM, which is safe because these
 * carts declare no PRG-RAM (Lucky Lawn Mower's header byte 10 is 0) -- see
 * MAINTAINERS_GUIDE section 46 for the caveat if one ever does.
 *
 * The mask lives in two BIC instructions in memory.s and is patched by
 * copying a pre-assembled template word, so the hot RAM path costs nothing
 * extra.  ARM7TDMI has no instruction cache, so self-modification is safe.
 * ------------------------------------------------------------------ */
extern u32 ram_R_mask, ram_W_mask, ram_mask_2k, ram_mask_4k;

/* s21b56: the CPU-RAM address mask, read by BOTH VT video-DMA paths
 * (vt_pal_dma_fast in ppu.s and the generic loop in Mappers/mapVT.s).
 * Those paths fetch their SOURCE bytes straight out of NES_RAM and had
 * 0x7FF hardcoded -- so on a 4 KiB cart (VT09/VT32/VT369, guide section 46)
 * any DMA staged in $0800-$0FFF read the wrong bytes.  That is the same
 * 11-bit-vs-12-bit fault as section 46 itself, in a path section 46 never
 * touched, and it is what scrambled Lucky Lawn Mower's opening palette
 * (guide section 67). */
EWRAM_BSS u32 vt_nes_ram_mask;

static void set_nes_ram_4k(int on)
{
	u32 w = on ? ram_mask_4k : ram_mask_2k;
	ram_R_mask = w;
	ram_W_mask = w;
	vt_nes_ram_mask = on ? 0x0FFFu : 0x07FFu;
}

/* NES 2.0 byte 7 bits 0-1 == 3 selects the Extended Console Type in byte 13.
 * 0x07 = VT03, 0x08 = VT09, 0x09 = VT32, 0x0A = VT369 (NintendulatorNRS
 * MapperInterface.h).  Only the last three carry 4 KiB of CPU RAM. */
static int header_wants_4k_ram(const u8 *nesheader, bool is_nes20)
{
	u8 ct;
	if (!is_nes20) return 0;
	if ((nesheader[7] & 0x03) != 0x03) return 0;
	ct = nesheader[13] & 0x0F;
	return (ct >= 0x08 && ct <= 0x0A);
}

static void read_rom_header(u8 *nesheader)
{
	int romsize;
	int vromsize;
	bool is_nes20 = false;

	//Get mapper_number and cartflags
	{
		u8 flags1,flags2;
		flags1=nesheader[6];
		flags2=nesheader[7];
		
		// Check for NES 2.0 signature
		if ((flags2 & 0x0C) == 0x08) {
			is_nes20 = true;
		} else {
			// Old iNES 1.0: clear byte 7 if it has junk (DiskDude! etc)
			if (flags2 & 0x0E) flags2=0;
		}

		int full_mapper = (flags1 >> 4) + (flags2 & 0xF0);
		if (is_nes20) {
			full_mapper |= (nesheader[8] & 0x0F) << 8;
		}

		// PocketVT: translate NES 2.0 extended mapper numbers to internal codes
		// Mapper 256 (NES 2.0) = VT03/VT369 OneBus -- mapped to internal 253
		// Mapper 405 (NES 2.0) = UMC UM6578 -- internal 251 (guide s.94; it
		// was taken for a VT variant and run as OneBus until then)
		if (full_mapper == 405) {
			mapper = UM6578_MAPPER;
			vt.submapper = 0;
		} else if (full_mapper == 256 || full_mapper == 419) {
			mapper = 253;  // Internal VT OneBus code
			// Capture the NES 2.0 submapper (high nibble of byte 8).
			// Submapper 13/14/15 of mapper 256 (Cube Tech / Karaoto /
			// Jungletac) enable runtime opcode encryption; mapVTinit
			// reads vt.submapper after vt_reset() to decide whether
			// to seed encryption_active.  Set on non-NES-2.0 falls
			// back to 0.
			vt.submapper = is_nes20 ? ((nesheader[8] >> 4) & 0x0F) : 0;
			// Mapper 419 (Taikee TK-8007 MCU, Table Soccer) is OneBus with the same
			// PPU/MMC3 mangle tables as 256 but no $4107/$4108 cpuMangle, plus a
			// 3-bit ADPCM voice channel that is not emulated (reference/nrs/
			// mapper419.cpp).  Before this it fell through to "mapper & 0xFF" = 163.
			if (full_mapper == 419) {
				vt.submapper |= 0x40;
			}
		} else {
			// PocketNES only supports mappers up to 254, so cap at 8-bits
			mapper = full_mapper & 0xFF;
			// s.94: internal 251 is the UM6578; a real mapper 251 image
			// keeps what it always got, the mapper 0 default
			if (mapper == UM6578_MAPPER) mapper = 0;
			vt.submapper = 0;
		}
		cartflags = (flags1 & 0x0F) + ((flags2 & 0x0F)<<4);
		
		//disable SRAM if running multiboot
		if (!using_flashcart())
		{
			cartflags&=~SRAM_;
		}
		fourscreen=(cartflags & 0x18)!=0;
		if (mapper==5) fourscreen=true;
		if (mapper==9) fourscreen=false;
		if (mapper==99) cartflags|=VS;
	}

	//Get rom and vrom bases, sizes, and masks
	rombase = nesheader+16;
	if (cartflags&TRAINER)
	{
		rombase+=512;
	}
	
	int prg_pages = nesheader[4];
	int chr_pages = nesheader[5];

	if (is_nes20) {
		// NES 2.0 allows massive ROMs by using Byte 9 for extra size bits
		prg_pages |= (nesheader[9] & 0x0F) << 8;
		chr_pages |= (nesheader[9] & 0xF0) << 4;

		// NES 2.0 specifies NTSC/PAL/Dendy timing in Byte 12
		u8 timing = nesheader[12] & 0x03;
		if (timing == 1) {
			emuflags |= EMUFLAGS_PALTIMING; // PAL
		} else if (timing == 3) {
			emuflags |= EMUFLAGS_DENDY;     // Dendy
		} else {
			emuflags &= ~(EMUFLAGS_PALTIMING | EMUFLAGS_DENDY); // NTSC
		}
	}

	/* s21b48: NES 2.0 byte 13 bits 4-7 are RESERVED when byte 7 bits 0-1 == 3
	 * (they carry the Vs. Hardware type only when the console type is Vs.).
	 * PocketVT uses that reserved nibble to name the console's colour DAC.
	 * 0 = auto, so every image already wrapped keeps its current colours.
	 * See MAINTAINERS_GUIDE section 57 and tools/rewrap_onebus.py. */
	{	/* guide s.80: the console type picks VT32/VT369-only hardware */
		extern u8 vt_alu_on, vt_console;
		u8 ct = (is_nes20 && (nesheader[7] & 0x03) == 0x03) ? (nesheader[13] & 0x0F) : 0;
		vt_console = ct;
		vt_alu_on = (ct == 0x09 || ct == 0x0A);
		/* s.93: $4119's TV-system bits from the header's region (byte 12:
		 * 0 NTSC, 1 PAL, 2 both, 3 Dendy), as Furbtendulator reports them.
		 * A header without a console type keeps the old answer, PAL ($18),
		 * which shows those carts' palettes right without the NTSC DMA
		 * quirk below.  See vt_regs.c. */
		extern u8 vt_4119, vt_pal_dma_shift;
		const u8 tv = nesheader[12] & 0x03;
		if (ct == 0x09 || ct == 0x0A) vt_4119 = 0x00;
		else if (ct == 0)             vt_4119 = 0x18;
		else                          vt_4119 = (tv == 1 || tv == 3) ? 0x18 : 0x00;
		vt_pal_dma_shift = (ct == 0x07 && vt_4119 == 0);
	}
	vt_dac_variant = VT_DAC_AUTO;
	if (is_nes20 && (nesheader[7] & 0x03) == 0x03)
		vt_dac_variant = (u8)((nesheader[13] >> 4) & 0x0F);

	set_nes_ram_4k(header_wants_4k_ram(nesheader, is_nes20));

	// PocketNES uses 8-bit variables for page counts internally. 
	// Cap them at 255 to prevent memory overflow bugs (255 pages = ~4MB, plenty for GBA)
	// SESSION 21b13: rompages is 16-bit now, so a true 4 MB image (256 pages)
	// no longer has to be truncated -- 255 pages is 16 KB short and masks off
	// the reset/NMI vectors that live in the top bank (VG Pocket 50-in-1).
	// CHR page count is still an 8-bit variable, so that cap stays.
	if (prg_pages > 2048) prg_pages = 2048;   // 32 MB, the GBA cart ceiling
	if (chr_pages > 255) chr_pages = 255;

	rompages = prg_pages;
	romsize = 16*1024*rompages;
	rommask = romsize-1;

	vrompages = chr_pages;
	{	/* guide s.84: a VT369's 4K embedded ROM (the NES 2.0 misc ROM, after
		 * PRG and CHR in the file) appears at CPU $1000-$1FFF.  The carts copy
		 * their sound CPU's vectors from there. */
		extern const u8 *vt369_misc;
		extern u8 vt_console;
		vt369_misc = 0;
		if (vt_console == 0x0A && is_nes20 && (nesheader[14] & 0x03))
			vt369_misc = rombase + prg_pages * 16384 + chr_pages * 8192;
	}
		
	//round vrom pages up to next power of 2
	if (vrompages>0)
	{
		int new_vrom_pages=1;
		while (vrompages>new_vrom_pages)
		{
			new_vrom_pages*=2;
		}
		vrombase=rombase+romsize;
		vrompages=new_vrom_pages;
	}
	else
	{
		vrombase=NES_VRAM;
	}
	
	vromsize=8*1024*(vrompages>0?vrompages:1);

	if (vrompages>0)
	{
		bankable_vrom=1;
		has_vram=0;
	}
	else
	{
		bankable_vrom=0;
		has_vram=1;
		
		vram_page_mask=0xFF;
		vram_page_base=0;
	}
#if MIXED_VRAM_VROM
	//double memory map size for TQROM, which has mirrored VRAM past first 64k of VROM
	if (mapper==TQROM)
	{
		vromsize*=2;
	}
	switch (mapper)
	{
		case 74:
		case TQROM:
			has_vram=1;
	}
	if (mapper == VRC7 || mapper == 163)
	{
		bankable_vrom=1;
	}
#endif

	/* s21b59: VT OneBus carts (internal mapper 253).  The VT PPU code fetches
	 * tiles through vt_chr_src/vt_chr_mask: the CHR ROM when the image has one
	 * (rounded up to a power of two, exactly as NintendulatorNRS does), else
	 * PRG-ROM as before -- byte-identical for every CHR-in-PRG cart.  PocketNES's
	 * own path is then given the same CHR-RAM-style setup every other VT cart
	 * already runs with, so nothing there tries to bank the CHR ROM itself. */
	vt_chr_src = NULL; vt_chr_mask = 0;
	if (mapper == 253) {
		if (vrompages > 0) { vt_chr_src = vrombase; vt_chr_mask = vromsize - 1; }
		else               { vt_chr_src = rombase;  vt_chr_mask = rommask; }
		vrompages = 0; vrombase = NES_VRAM; vromsize = 8*1024;
		bankable_vrom = 0; has_vram = 1; vram_page_mask = 0xFF; vram_page_base = 0;
	}
	vrommask=vromsize-1;
}


static int get_prg_bank_size(int mapper)
{
	int page_size;
	switch (mapper)
	{
		case 4:
//		case 5:
		case 64:
		case 69:
			page_size=8; break;
		case 7:
		case 11:
		case 15:
		case 25: //?
		case 34:
		case 40:
		case 42:
		case 77:
		case 79:
		case 86:
		case 66:
		case 105:
		case 163:
		case 228:
			page_size=32; break;
		default:
			page_size=16; break;
	}
	if (rompages==2)  //was (mapper == 0 && rompages==2)
	{
		page_size=32;
	}
	if (mapper==1 && rompages>16)
	{
		page_size=32;
	}
	if (mapper==1 && vrompages == 1)
	{
		page_size=32;
	}
	return page_size;
}





#if VT_MODE
/* s.96: the VT IWRAM overlay.  gba_cart_my.ld gathers the IWRAM code of
 * konami.o, map023771.o, map1.o, map4.o and map9.o at the end of .iwram
 * (__iwram_ovl_start-__iwram_ovl_end); none of it runs on a VT cart (mapper
 * 253, which includes 419).  For one, vt_ovl.s's blob goes over it, with
 * vt369_step in its table space and its mix words zero, and the pointers
 * below send the hot loops there; for any other cart the mapper code is
 * copied back from its load address.  With the pointers NULL (another cart,
 * or a multiboot build, whose range is empty) the C versions run.  IME is
 * off meanwhile: the sound fill and the vblank work use them. */
extern u8 __iwram_ovl_start[], __iwram_ovl_end[], __iwram_start__[], __iwram_lma[];
extern const u8 vto_blob[], vto_swap[], vto_dec48[], vto_fend[], vto_sta[], vto_jmp[], vto_step[], vto_mix[], vto_end[];
extern const s8 vt369_step[16][16];
EWRAM_BSS void (*vt_ovl_swap)(void **t, const u16 *pairs, u32 n);	/* vt_regs.c */
extern void (*vt_ovl_dec48)(void *s, u32 k);				/* vt369_snd.c */
extern void (*vt_ovl_fend)(u16 *b, u32 set);				/* ppu_vt369.c */
extern s32 *vt369_mixp;							/* vt369_snd.c */
EWRAM_BSS void *vt_ovl_jmp;	/* s.97: vto_jmp's IWRAM copy, for vt_patch_optable (6502_vt.s) */
EWRAM_BSS void *vt_ovl_sta;	/* s.106: vto_sta's IWRAM copy, for vt_patch_optable */

static void iwram_ovl_select(int vt)
{
	u8 *const o = __iwram_ovl_start;
	const u32 room = (u32)(__iwram_ovl_end - __iwram_ovl_start);
	const u32 size = (u32)(vto_end - vto_blob);
	const u16 ime = REG_IME;
	REG_IME = 0;
	vt_ovl_swap = 0;
	vt_ovl_dec48 = 0;
	vt_ovl_fend = 0;
	vt369_mixp = 0;
	vt_ovl_jmp = 0;
	vt_ovl_sta = 0;
	if (vt && size <= room)
	{
		memcpy(o, vto_blob, size);
		memcpy(o + (vto_step - vto_blob), vt369_step, sizeof(s8) * 256);
		vt_ovl_swap = (void (*)(void **, const u16 *, u32))(o + (vto_swap - vto_blob));
		vt_ovl_dec48 = (void (*)(void *, u32))(o + (vto_dec48 - vto_blob));
		vt_ovl_fend = (void (*)(u16 *, u32))(o + (vto_fend - vto_blob));
		vt369_mixp = (s32 *)(o + (vto_mix - vto_blob));
		vt_ovl_jmp = o + (vto_jmp - vto_blob);
		vt_ovl_sta = o + (vto_sta - vto_blob);
	}
	else if (room)
	{
		memcpy(o, __iwram_lma + (o - __iwram_start__), room);
	}
	REG_IME = ime;
}

/* s.96: op_table as linked (6502.s, .data.100), for every cart.  A VT cart
 * permutes it for its opcode encryption, and $4169 acts at once (Jumper
 * turns it on around its OAM copy in the NMI): a cart loaded from the menu
 * while a VT cart had stopped there ran with the permuted table (a mapper-0
 * test ROM's INC zp ran as an illegal NOP).  cpuhack_reset redoes only the
 * nine branch and JMP slots, and mapVTinit patches in the VT opcodes after
 * this. */
extern u8 __data_lma[], __data_start__[];
/* s.97: the JMP abs handler the cart runs with no hack (_4C, or the VT one
 * vt_patch_optable puts in); op_vt_JMP_absy, a JMP speed hack, sends every
 * JMP but the hacked one there.  It went to the VT wrapper in cart ROM on
 * every cart. */
EWRAM_BSS void *vt_jmp_norm;
static void op_table_reset(void)
{
	memcpy(op_table, __data_lma + ((u8 *)op_table - __data_start__), sizeof(void *) * 256);
	vt_jmp_norm = op_table[0x4C];
}
#endif

void loadcart(int rom_number, int emu_flags, int called_from)
{
	//called_from: 0 if called from loadstate, 1 if called from rom menu
//	u8 *p;
	u8 *romname_p;
	u8 *nesheader;
	
	if (emu_flags & EMUFLAGS_PALTIMING)
	{
		emu_flags |= EMUFLAGS_FPS50;
	}
	
//	int i;
	
#if SAVE
	if (called_from==1)
	{
		if(autostate&1)
		{
			romnumber=rom_number;
			emuflags=emu_flags;
			quickload();	//this calls loadcart, then loads a savestate
			return;
		}
	}
#endif

	Sound_hardware_reset();
	
	if (!do_not_reset_all)
	{
		reset_all();
	}
	
	romnumber=rom_number;
	emuflags=emu_flags;
	
	frameready=0;
	firstframeready=0;
	
	/*
	ASM pre-tasks:
	reset_all
	mark frame and firstframe as not ready
	
	
	New tasks:
	Take care of loading SRAM and finding out whether an initial savestate exists before decompressing
	
	
	
	C tasks:
	clear memory blocks (nes ram, nes sram, mapperstate, 'low g man fix')
	Read NES header
	Set up VRAM/VROM decision
	do all the init_cache stuff?
	set up initial banks
	hackflags?
	
	init sprite cache
	
	
	ASM tasks:
	set 'bg maps'
	set scanline hooks and stuff
	
	
	*/
	
	//?
	bank6[0]=0xFF;
	
	romname_p=findrom(romnumber);
	nesheader=romname_p+48;
	
	//?
//	hackflags=0;
//	hackflags3=!(emuflags&2);
//	//force PPU hack on
//	emuflags|=1;
	
	read_rom_header(nesheader);	//sets rombase
#if VT_MODE
	iwram_ovl_select(mapper == 253);	//s.96
	op_table_reset();			//s.96
#endif

	//Reset RAM, SRAM, etc...
	memset32(NES_RAM,0,2048);
	memset32(NES_SRAM,0,8192);
	memset32(mapperstate,0,32);
	
	if (cartflags&TRAINER)
	{
		//FIXME: broken for compressed roms
		memcpy32(NES_SRAM+0x1000,rombase-512,512);
	}
	if (!(cartflags&SRAM_))
	{
		//low G man fix...shouldn't we do this by checksum instead?
		NES_SRAM[0x1C7D]=0x7C;
		NES_SRAM[0x1D7D]=0x7D;
	}
#if SAVE
	if (called_from==1)
	{
		get_saved_sram();
	}
#endif

	#if CHEATFINDER
	setup_cheatfinder(NULL,0);
	if (called_from==1)
	{
		#if SAVE
		cheatload();
		#endif
	}
	#endif
	
	init_cache(nesheader,1);
	init_sprite_cache();
	loadcart_asm();
}
	
u8 *get_end_of_cache()
{
	int chr_table_size;
	int prg_table_size;
	
	u8 *end_of_cache=end_of_exram;
	if (!fourscreen)
	{
		end_of_cache+=2048;
	}
#if VT_MODE
	if (mapper==UM6578_MAPPER)
	{
		extern const u32 um_mem_size;	/* as init_cache reserves it */
		end_of_cache=(u8*)(((u32)end_of_cache-um_mem_size)&~3u);
	}
#endif
	if (vrompages>0)
	{
		chr_table_size=vrompages*8*4;
		if (mapper==TQROM)
		{
			chr_table_size*=2;
		}
		if (has_vram==0)
		{
			if (!fourscreen)
			{
				end_of_cache+=8192;
			}
		}
	}
	else
	{
		chr_table_size=8*4;
	}
	end_of_cache-=chr_table_size;
	prg_table_size=rompages*PRG_16*4;
	end_of_cache-=prg_table_size;
	
	return end_of_cache;
}
	


void init_cache(u8* nes_header, int called_from)
{
	//called_from:
	// 0 = called from redecompress and we don't want to reset any memory
	// 1 = called from Loadcart and we want to reset everything
	
	u32 comp_sig;
	u32 prg_pos;
	int comptype;  //0 = uncompressed, 1 = one chunk up to 192k, 2 = two 128k chunks, first chr
	int doNotDecompress = do_not_decompress;
	
	//Declare the possible holes in VRAM to stick memory into
	u8 *const VRAM=(u8*)0x06000000; //VRAM macro is defined in Libgba, so we #undef-ed it to use it here
	u8 *const vrom_bank_0=VRAM+0x0A000; //8k size
	u8 *const vrom_bank_1=VRAM+0x0E000; //8k size  (really 24k)
	u8 *const vrom_bank_2=VRAM+0x10000; //16k size
//	u8 *const vrom_bank_3=VRAM+0x12000; //continued from previous
	u8 *const novrom_bank=VRAM+0x08000; //48k size
	
	u8 *const extra_nametables=VRAM+0x07000; //4-screen gets this
	
	u8* dest;
	u8* cachebase;
	u8* cache_end_of_rom;
	
	int i;
	
	u8 *end_of_cache=end_of_exram;
	
	int page_size;
	
	/* s.94: a UM6578 cart keeps its PRG where it is.  The EWRAM copy of a
	 * 128K image would run into the block reserved below, and char blocks
	 * 2/3 (the VRAM copy) hold its background tile cache and maps. */
	bool dont_use_turbo=(mapper==UM6578_MAPPER);
	
//	sprite_vram_in_use=0;
	
	dest=ewram_start;
	u32 destValue = (u32)dest;
	if ((u32)nes_header < 0x08000000)
	{
		destValue += 64;
	}
	destValue += 255;
	destValue &= 0xFFFFFF00;
	dest = (void*)destValue;
	
	page_size=get_prg_bank_size(mapper);
	
	comp_sig=*(u32*)(&nes_header[12]);
	prg_pos=*(u32*)(&nes_header[8]);
	prg_pos>>=8;
	comptype=0;
	if (comp_sig==0x33335041) comptype=1;
	if (comptype==1 && prg_pos!=0) comptype=2;
	
	if (nes_header<(u8*)0x08000000 && comptype != 0)
	{
		//Do not try to decompress twice if this was run from Multiboot
		static int hasrun=0;
		if (hasrun) doNotDecompress = 1;
		hasrun=1;
	}

	if (called_from!=0)
	{
		stop_dma_interrupts();
		
		//clear VRAM
		memset32((void*)0x06000000,0,0x2000);	//tiles 1
		memset32((void*)0x06004000,0,0x2000);	//tiles 2
		//memset32((void*)0x06006000,0,0x1000);	//tilemap (not 4-screen)  //disabled because it's now where scanline effect buffers go
		if (!doNotDecompress)
		{
			memset32((void*)0x06008000,0,0x8000);	//rest of VRAM
			memset32((void*)0x06010000,0,0x8000);	//sprite VRAM and extra bank vram
		}
	}
	
	
	//reset VRAM, VRAM4 if needed
	if (called_from!=0)
	{
		if (has_vram)
		{
			memset32(NES_VRAM,0,8192);
		}
		if (fourscreen==true)
		{
			memset32(NES_VRAM4,0,2048);
		}
	}
	
	cachebase = dest;
	cache_end_of_rom=cachebase+192*1024;
	if (called_from!=0)
	{
		heap_copy_n=0;		//s.95: rec_copy records them below
		heap_copy_vram_pending=0;
	}
	
	if (!fourscreen)
	{
		end_of_cache+=2048;
	}
#if VT_MODE
	if (mapper==UM6578_MAPPER)
	{
		/* s.94: the UM6578's RAM, CHR-RAM and BG cache tables (um6578.c),
		 * reserved like the bank tables below so the ROM cache and the
		 * cheat finder stay clear of them */
		extern const u32 um_mem_size;
		extern void um_set_mem(void *p);
		end_of_cache=(u8*)(((u32)end_of_cache-um_mem_size)&~3u);
		um_set_mem(end_of_cache);
	}
#endif
	
	if (vrompages>0)
	{
		int chr_table_size=vrompages*8*4;
		int prg_table_size=rompages*PRG_16*4;
		
		if (mapper==TQROM)
		{
			chr_table_size*=2;
		}
		
		if (has_vram==0)
		{
			//go 8192 ahead since there's no VRAM
			if (!fourscreen)
			{
				end_of_cache+=8192;
			}
		}
		
		//vrom banks, each takes up 4 bytes, 8 of them per 8k
		instant_chr_banks=(u8**)((u8*)end_of_cache-(chr_table_size));
		//rombanks, each takes up 4 bytes, 2 of them per 16k
		instant_prg_banks=(u8**)((u8*)instant_chr_banks-(prg_table_size));
		//don't overlap
		end_of_cache=(u8*)instant_prg_banks;
	}
	else
	{
		int chr_table_size=8*4;
		int prg_table_size=rompages*PRG_16*4;
		//no vrom banks, just use VRAM
		instant_chr_banks=(u8**)((u8*)end_of_cache-chr_table_size);
		//rombanks, each takes up 4 bytes, 2 of them per 16k
		instant_prg_banks=(u8**)((u8*)instant_chr_banks-prg_table_size);
		//don't overlap
		end_of_cache=(u8*)instant_prg_banks;
	}
	
	//do we have enough memory to store the ROM?
	if (comptype != 0)
	{
		int totalSize = rompages * 16384 + vrompages * 8192;
		int extraSize = 32768;
		if (vrompages == 0 && !bankable_vrom)
		{
			extraSize = 49152;
		}
		extern u8 __eheap_start[];
		int maxSize = (end_of_cache - __eheap_start) + extraSize;
		if (totalSize > maxSize)
		{
			//refuse to decompress the ROM
			doNotDecompress = 1;
		}
	}
	
	
	//setup buffers
	if (called_from==1)
	{
		if (!fourscreen)
		{
			//place scanline buffers into ram otherwise occupied by other 2 nametables
			u8 * p= extra_nametables + 0x1000;
			p -= 164*4;
			_dma0buff = (u32*)p;
			p -= 164*2;
			_dma1buff = (u16*)p;
			p -= 164*2;
			_dma3buff = (u16*)p;

			p -= 240*4;
			_scrollbuff = (u32*)p;
			p -= 240*4;
			_dmascrollbuff = (u32*)p;
			
			p -= 240*2;
			_dispcntbuff = (u16*)p;
			_dmadispcntbuff = DISPCNTBUFF2;

			reset_buffers();
			//880 bytes free in that vram block
		}
		else
		{
			//place scanline buffers into EWRAM, or if there is VRAM available, put them there?
			u8 * p = end_of_cache;
			p -= 164*4;
			_dma0buff = (u32*)p;
			p -= 164*2;
			_dma1buff = (u16*)p;
			p -= 164*2;
			_dma3buff = (u16*)p;

			p -= 240*4;
			_scrollbuff = (u32*)p;
			p -= 240*4;
			_dmascrollbuff = (u32*)p;
			
			p -= 240*2;
			_dispcntbuff = (u16*)p;
			_dmadispcntbuff = DISPCNTBUFF2;

			reset_buffers();
			
			end_of_cache = p;
		}
	}
	if (called_from==1)
	{
		ewram_heap_end = end_of_cache;	//s.95
	}
	
	// Session 18: the per-scanline effect tables come in double-buffered
	// pairs that flip every vblank (ppu.s), but only ONE side of two of the
	// pairs was ever pointed at real memory.  _dmadispcntbuff came from the
	// stale DISPCNTBUFF2 equate and _bg0cntbuff/_dmabg0cntbuff were never
	// initialized at all, so after the first flip the $2001/mirroring
	// mid-frame writers (ctrl1finish in ppu.s, ubg2 in cart.s) memset16'd
	// through garbage pointers -- observed as a continuous zero-spray over
	// the tilemap at 0x06006000 the moment a game does raster splits (Star
	// Ally's HUD).  Lonely Island never writes those registers mid-frame,
	// which is why it survived.  Give the orphaned sides real EWRAM storage;
	// DMA can read EWRAM, and the writers just need somewhere harmless and
	// coherent to land.
	{
		static EWRAM_BSS u16 vt_dispcntbuff2[240];
		static EWRAM_BSS u16 vt_bg0cntbuff_pair[2][240] __attribute__((aligned(4)));	/* s.99: word passes in band map mode */
		_dmadispcntbuff = vt_dispcntbuff2;
		_bg0cntbuff     = vt_bg0cntbuff_pair[0];
		_dmabg0cntbuff  = vt_bg0cntbuff_pair[1];
		// Session 19: reset_buffers() already ran above -- against the OLD
		// pointers -- so these arrays still held BSS zeros.  A zeroed
		// per-scanline DISPCNT table shows the UI text layer (0x0440's BG2)
		// on alternate frames: the "dashes everywhere" regression on Lonely
		// Island's map.  Re-run it so the replacement sides get the proper
		// idle fill (0x0440 per line for DISPCNT, 0 for BG0CNT).
		reset_buffers();
	}

	if (vrompages==0)
	{
		assign_chr_pages(NES_VRAM,0,8);
	}
	
#if VT_MODE
	{
		/* a new cart: PRG page 0 is back in OBJ VRAM (guide s.79) */
		extern const u8 *vt_prg_page0;
		extern void vt_prg_obj_reset(void);
		vt_prg_page0 = NULL;
		vt_prg_obj_reset();
	}
#endif
#if VT_SPLIT_SLOTS
	{
		/* a new cart: its PRG copy is back in VRAM blocks 2/3 */
		extern u8 *vt_prg_shadow;
		extern void vt_split_reset(void);
		vt_prg_shadow = NULL;
		vt_split_reset();
	}
#endif
	//assign pages!
	{
		u8 *_rombase, *_vrombase;
		int prg_entries,chr_entries;
		
		if (comptype==0)
		{
			_rombase=nes_header+16;
		}
		else
		{
			rom_is_compressed=1;
//			ewram_owner_is_sram=1;
			_rombase=cachebase;
		}
		if (cartflags&TRAINER)
		{
			_rombase+=512;
		}

		prg_entries=rompages*PRG_16;
		assign_prg_pages(_rombase,0,prg_entries);

		_vrombase=_rombase+rompages*16384;
		chr_entries=vrompages*8;
		if (vrompages==0)
		{
			_vrombase=NES_VRAM;
			chr_entries=8;
		}
		assign_chr_pages(_vrombase,0,chr_entries);
		
		if (comptype==2)
		{
			if (vrompages==0)
			{
				if (page_size != 32)
				{
					//assign page 3
					assign_prg_pages2(vrom_bank_2, 3*PRG_16,PRG_16);
					//assign page D
					assign_prg_pages2(_rombase+16384*3,13*PRG_16,PRG_16);
					//assign page EF
					assign_prg_pages2(novrom_bank,14*PRG_16,2*PRG_16);
				}
				else
				{
					//assign page 3
					assign_prg_pages2(vrom_bank_2,3*PRG_16,PRG_16);
					//assign page D
					assign_prg_pages2(_rombase+16384*3,13*PRG_16,PRG_16);
					//assign page EF
					assign_prg_pages2(cachebase,14*PRG_16,2*PRG_16);
					//assign page 01
					assign_prg_pages2(novrom_bank,0,2*PRG_16);
				}
				
			}
			else
			{
				//assign page E (8k)
				assign_chr_pages2(vrom_bank_0,96,8);
				//assign page EF (24k)
				assign_chr_pages2(vrom_bank_1,104,24);
			}
		}

		if (comptype!=0 && !doNotDecompress)
		{
			u8* compsrc=nes_header+20;
			u8* compdest=cachebase;
			u8* mem_end=(u8*)0x02040000;

			u32 filesize= *(u32*)(&nes_header[-16]);
			filesize=((filesize-1)|3)+1;
			filesize-=16;

			rom_is_compressed=1;
			ewram_owner_is_sram=0;

			if (compsrc<(u8*)0x08000000)
			{
				u8* compcopy;
				stop_dma_interrupts();
				//needresume=true;
				
				compcopy = mem_end - filesize;
				//compcopy = end_of_cache - filesize;
				memmove32(compcopy,compsrc,filesize);
				compsrc=compcopy;
			}

			if (comptype==1)
			{
				//one chunk, 192k or smaller
				depack(compsrc,compdest);
				cache_end_of_rom=192*1024+cachebase;

//				Two_Words temp;
//				u8 *next_src, *next_dest;
//				
//				//one chunk, 192k or smaller
//				temp=depack_2(compsrc,compdest);
//				next_src=(u8*)(temp.word1);
//				next_dest=(u8*)(temp.word2);
//				
//				
//				cache_end_of_rom=next_dest;
			}
			if (comptype==2)
			{
//				sprite_vram_in_use=1;
				//256k size!

				//Do Last 128k
				depack(compsrc,compdest);

				compdest+=128*1024;
				if (vrompages==0)
				{
					//first, after calling depack on last 128k, we have this:
					//89ABCDEF
					//89ABC EF D			- copy banks EF and D into VRAM
					//then:
					//89ABC01234567 EF D	- decompress banks 01234567 into 5th slot
					//then:
					//0123456789ABC EF D	- call "swapmem" to rearrange the banks
					//finally:
					//012D456789ABC EF 3	- swap bank 3 with D?  (why did we do this again?  I forgot?  Did it fix a game?)
					
					//for 32k bankswitching games: (01 bank in VRAM for speed)
					//EF2D456789ABC 01 3	- move banks 01 into VRAM for speed!
					
					compdest-=32*1024;
					//last 32k goes to VRAM
					memcpy32(novrom_bank,compdest,32*1024);
					compdest-=16*1024;
					//now last 16k goes to VRAM, but that will change, we'll be putting C000-10000 into vram eventually
					memcpy32(vrom_bank_2,compdest,16*1024);

					compsrc+=prg_pos;
					depack(compsrc,compdest);

					//now rearrange first 5 with last 8
					swapmem(cachebase+16384*5,cachebase, 8*16384);

					//finaly swap page 3 and page D  (forgot why we did this)
					simpleswap32(cachebase+3*16384,vrom_bank_2, 16384);
					
					cache_end_of_rom = 13*16384+cachebase;	//okay to do because 208K > 192K
					
					//is this a 32k switching game?  Swap page 0,1 with pages E,F
					if (page_size==32)
					{
						simpleswap32(novrom_bank, cachebase, 32768);
					}
				}
				else
				{
					//first, after calling depack on last 128k, we have this:
					//89ABCDEF
					//89ABCD E F			- copy banks E and F into VRAM
					//then:
					//89ABCD01234567 E F	- extract banks 01234567 into 6th slot
					//finally:
					//0123456789ABCD E F	- call "swapmem" to rearrange the banks

					compdest-=24*1024;
					memcpy32(vrom_bank_1,compdest,24*1024);
					compdest-=8*1024;
					memcpy32(vrom_bank_0,compdest,8*1024);

					compsrc+=prg_pos;
					depack(compsrc,compdest);

					//now rearrange first 6 with last 8
					swapmem( cachebase+16384*6, cachebase, 8*16384);

					cache_end_of_rom = 14*16384+cachebase;	//okay because 224K > 192K
				}
			}
			if (compsrc<(u8*)0x08000000)
			{
				//cleanup
				reset_buffers();
				cls(4);
				init_cache(nes_header, 0);
				return;
			}
		}

		#if USE_ACCELERATION

		//Increase performance by storing the most used ROM page in VRAM!
		if (!dont_use_turbo)
		{
			//for the hell of it... copy first 128k to EWRAM
			if (comptype==0)
			{
				int pages_to_copy=rompages;
				if (rompages > 8 && rompages<=16 && page_size==32)
				{
					pages_to_copy=8;
				}
				if (pages_to_copy<=8)
				{
					int firstpage=0;
					
					rec_copy(cachebase,_rombase+firstpage*16384,pages_to_copy*16384);
					assign_prg_pages2(cachebase,firstpage*PRG_16,pages_to_copy*PRG_16);
					
//					cachebase+=128*1024;
				}
				if (!doNotDecompress)
				{
					ewram_owner_is_sram=0;
				}
				
			}
			
			if (comptype==0 || comptype==1)
			{
				int pages_to_copy=2;
				int firstpage=rompages-2;
				
				if (rompages==1)
				{
					pages_to_copy=1;
					firstpage=0;
				}
				
				if (bankable_vrom==0 || vrompages==1)
				{
					if (page_size==32)
					{
						firstpage=0;
						pages_to_copy=2;
					}
					
					
					rec_copy(novrom_bank,_rombase+firstpage*16384,pages_to_copy*16384);
					assign_prg_pages2(novrom_bank,firstpage*PRG_16,pages_to_copy*PRG_16);
#if VT_SPLIT_SLOTS
					/* guide s.77: the VT raster-split slots need BG char
					 * blocks 2/3, which this VRAM copy occupies.  Keep an
					 * identical EWRAM twin; the first time a slot is needed,
					 * ppu_vt.c vt_prg_evict moves the 6502 onto it. */
					if (mapper == 253)
					{
						extern u8 *vt_prg_shadow;
						/* s.95: a state being loaded (do_not_decompress) gets
						 * its twin too: rec_copy leaves the copy to
						 * redecompress, which runs before the 6502 does */
						if (_rombase < (u8*)0x08000000)	/* decompressed into EWRAM */
							vt_prg_shadow = do_not_decompress ? NULL : _rombase + firstpage*16384;
						else if (rompages <= 8)		/* whole PRG copied above */
							vt_prg_shadow = cachebase + firstpage*16384;
						else
						{
							rec_copy(cachebase, _rombase + firstpage*16384, pages_to_copy*16384);
							vt_prg_shadow = cachebase;
						}
					}
#endif
					//sprite_vram_in_use=1;
					if (page_size!=32)
					{
						//one more page!  first page for some reason
						pages_to_copy=1;
						firstpage=0;
						rec_copy(vrom_bank_2,_rombase+firstpage*16384,pages_to_copy*16384);
						assign_prg_pages2(vrom_bank_2,firstpage*PRG_16,pages_to_copy*PRG_16);
#if VT_MODE
						/* guide s.79: PRG page 0 now lives in OBJ VRAM
						 * 0x06010000-0x06013FFF, where the VT extended sprite
						 * slots are written.  Remember an identical copy;
						 * vt_prg_evict_obj moves the 6502 onto it before the
						 * first slot is written. */
						if (mapper == 253)
						{
							extern const u8 *vt_prg_page0;
							/* s.95: not NULL while a state loads: vt_prg_evict_obj
							 * takes NULL as "nothing in OBJ VRAM", and the copy
							 * there is made again before the 6502 runs */
							if (do_not_decompress && _rombase < (u8*)0x08000000)
								vt_prg_page0 = NULL;
							else if (rompages <= 8)		/* whole PRG copied to cachebase above */
								vt_prg_page0 = cachebase;
							else
								vt_prg_page0 = _rombase;	/* EWRAM if decompressed, else cart ROM */
						}
#endif
					}
				}
				else
				{
					pages_to_copy=1;
					firstpage=rompages-pages_to_copy;
					rec_copy(vrom_bank_2,_rombase+firstpage*16384,pages_to_copy*16384);
					assign_prg_pages2(vrom_bank_2,firstpage*PRG_16,pages_to_copy*PRG_16);
					//sprite_vram_in_use=1;
					
					//If page size is 32k, nothing is in GBA VRAM,
					//and NES VROM/VRAM is bankable, then copy 256 bytes before the page
					//so that back branches from C0xx to BFxx work.  Fixes Arkista's Ring
					if (page_size == 32)
					{
						rec_copy(vrom_bank_2-256,_rombase+firstpage*16384-256,256);
					}
				}
			}
			else if (comptype==2)
			{
				if (vrompages!=0)
				{
					u8 *b, *a;
					//we got this
					//0123456789ABCD E F
					//we swap and get
					//0123456F89ABCD E 7

					int firstpage=rompages-1;
					int pages_to_copy=1;
					u8* rom_page_addr=_rombase+firstpage*16384;
					//swap ROM page 7 with vram data
					simpleswap_if_okay(rom_page_addr,vrom_bank_2,16384);
					assign_prg_pages2(vrom_bank_2,firstpage*PRG_16,pages_to_copy*PRG_16);
					
					//new stuff: give 256 bytes to bank 6
					b = rom_page_addr;
					a = b + 256;
					if (!doNotDecompress)
					{
						memmove32(a, b, 7 * 16 * 1024);
						memcpy32(b, vrom_bank_2, 256);
					}
					//reassign 89ABCD
					assign_chr_pages2(a+16384,0,6*16);
					//assign F
					assign_chr_pages2(a,128-16,16);
				}
//				sprite_vram_in_use=1;
			}
		}
		#endif

	}
	
/*
	if (vrompages>0)
	{
		bankable_vrom=1;
		has_vram=0;
	}
	else
	{
		bankable_vrom=0;
		has_vram=1;
		vram_page_mask=0xFF;
		vram_page_base=0;
	}
*/	
	
	#if MIXED_VRAM_VROM
	if (mapper==74)
	{
		if (rompages==32)
		{
			instant_chr_banks[8]=NES_VRAM;
			instant_chr_banks[9]=NES_VRAM+1024;
			vram_page_base=8;
		}
		else
		{
			instant_chr_banks[0]=NES_VRAM;
			instant_chr_banks[1]=NES_VRAM+1024;
			vram_page_base=0;
		}
		bankable_vrom=1;
		has_vram=1;
		vram_page_mask=0xFF;
	}
	if (mapper==TQROM) //tqrom
	{
		for (i=64;i<128;i++)
		{
			instant_chr_banks[i]=NES_VRAM+(i&7)*1024;
		}
		bankable_vrom=1;
		has_vram=1;
		vram_page_mask=0xFF;
		vram_page_base=64;
	}
	if (mapper==VRC7) //VRC7
	{
		bankable_vrom=1;
	}
	#endif
	
	//finally get checksum
	my_checksum=checksum(nes_header+16);

#if USE_GAME_SPECIFIC_HACKS
	//GAME SPECIFIC HACKS!
	{
		switch (my_checksum)
		{
			case 0x612279F7: //Magic of Scheherazade
			{
				make_contiguous(cachebase, 3, 7);
			}
			break;
		}
	}
#endif
	
	
//	flushcache();
//	preloadcache();
//	usingcache=1;
//	usingcompcache=0;
	//finally: the cheat finder...
	
#if CHEATFINDER
	if (called_from!=0)
	{
		setup_cheatfinder(cache_end_of_rom,1);	//remove cheatfinder if it doesn't fit
	}
#endif
	
	//fix VS games
	paletteinit();

	//make sure DIPSCNT buffers aren't zeroed
	if (called_from == 0)
	{
		reset_buffers();
	}
	
	//resume interrupt system
	resume_interrupts();

}

#if CHEATFINDER
void setup_cheatfinder(u8 *cache_end_of_rom, int mode)
{
	//mode 0 - make it exist
	//mode 1 - delete it if it shouldn't exist
	u8 *end_of_cache=get_end_of_cache();

	const int cheatfinder_vars_size=8192+2048+(8192+2048)/8+900;	//12420
	u8 *cheatfinder_location=end_of_cache-cheatfinder_vars_size;
	
	if (mode==0)
	{
		u8* next=cheatfinder_location;
		cheatfinder_bits=(u32*)next;
			next+=1280;
		cheatfinder_values=next; //size 10240
			next+=10240;
		cheatfinder_cheats=next; //size 900?
			next+=900;
	}
	if (mode==1)
	{
		if (cheatfinder_location<cache_end_of_rom)
		{
			cheatfinder_bits=NULL;
			cheatfinder_values=NULL;
			cheatfinder_cheats=NULL;
		}
	}
}
#endif
	

void stop_dma_interrupts()
{
	okay_to_run_hdma = 0;
	//stop all DMAs
	REG_DM0CNT_H=0;
	REG_DM1CNT_H=0;
	REG_DM3CNT_H=0;
	//REG_IME=0;
	
	REG_DISPCNT&=~0x0100; //disable BG 0
	REG_DISPCNT&=~(7 | FORCE_BLANK); //force mode 0, and turn off force blank
	REG_DISPCNT|=BG2_EN; //text on BG2

}
void resume_interrupts()
{
	okay_to_run_hdma = 1;
	//REG_IME=1;
}

typedef union
{
	u64 doubleword;
	struct
	{
		u32 a;
		u32 b;
	} words;
} doubleword;

static __inline u32 mod(int a, int b)
{
	if (b < 2) return 0;
	while (a > b)
	{
		a-=b;
	}
	return a;
}

void swapmem (u32* A, u32 *B, u32 Asize) //for overlapping memory regions, size in bytes
//B is a base
{
	u32 Bsize;
	do
	{
		doubleword dw;
		dw.doubleword = simpleswap32(A,B,Asize);
		A = (u32*)dw.words.a;
		B = (u32*)dw.words.b;
		
		//replaces this code:
		//for (i=0;i<Asize;i++)
		//{
		//	t=*A;
		//	*A=*B;
		//	*B=t;
		//	A++;
		//	B++;
		//}
		Bsize=(u8*)A-(u8*)B;
		Asize=mod(Asize, Bsize);
		A=(u32*)((u8*)B+Bsize-Asize);
	} while (Asize!=0);
}

/*
//Replaced with simpleswap32()
void simpleswap (void* a_in, void* b_in, u32 size) //size in bytes, must be aligned
{
	u32 *a=(u32*)a_in, *b=(u32*)b_in;
	u32 i,t;
	size/=4;
	for (i=0;i<size;i++)
	{
		t=a[i];
		a[i]=b[i];
		b[i]=t;
	}
}
*/
