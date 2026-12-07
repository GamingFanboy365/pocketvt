/*
 * vt_regs.c -- VT03/VT09 extended register emulation for PocketVT
 *
 * Handles the $4100-$41FF extended register bank that exists on VT-series
 * "NES-on-a-chip" hardware.  This file contains:
 *
 *   - vt_reset()          power-on/reset initialisation
 *   - vt_reg_write()      dispatcher for all $4100-$41FF writes
 *   - vt_reg_read()       dispatcher for all $4100-$41FF reads
 *   - vt09_decode_opcode  optional XOR decryption for VT09 CPU fetch
 *   - vt_adpcm_tick()     IMA-ADPCM sample mixer (two channels)
 *   - vt_adpcm_mix_gba()  ADPCM mixing into the GBA DirectSound buffer
 *
 * Architecture notes
 * ------------------
 * The write hook (writemem_4) is installed by mapVT_init (in mapVT.s).
 * It calls vt_reg_write(addr & 0xFF, val) for any bus write in $4100-$41FF.
 * Reads below $4120 are handled inline by vt_reg_read(); the palette RAM
 * ($4140-$417F) and hi-res OAM ($4180-$41FF) are forwarded to ppu_vt.c.
 */

#include "includes.h"
#include "vt_regs.h"
#include "ppu_vt.h"
#include <stddef.h>     // offsetof

// Forward declaration -- definition is in the MMC3 forwarding section
// further down.  vt_reset() calls it to clear the saved $8000 cmd byte
// on every cartridge reload.
static void vt_mmc3_reset(void);

// ---------------------------------------------------------------------------
// Static assertions: 6502_vt.s hardcodes the byte offset of the encryption
// fields inside VTState.  If the struct layout changes, the assembly is
// silently wrong, so lock the offsets down at compile time.
// ---------------------------------------------------------------------------
#if VT09_ENCRYPTION
_Static_assert(offsetof(VTState, encryption_active)  == 0x20,
               "VTState.encryption_active offset must be 0x20 (see 6502_vt.s)");
_Static_assert(offsetof(VTState, encryption_pending) == 0x21,
               "VTState.encryption_pending offset must be 0x21 (see 6502_vt.s)");
_Static_assert(offsetof(VTState, encryption_next)    == 0x22,
               "VTState.encryption_next offset must be 0x22 (see 6502_vt.s)");
#endif

// ---------------------------------------------------------------------------
// IMA-ADPCM step-size table (standard 89-entry table -- placeholder)
// TODO: replace with the VT369 16x16 step table from ADPCM_VT369.cpp.
// ---------------------------------------------------------------------------
static const s16 ima_step_table[89] = {
     7,    8,    9,   10,   11,   12,   13,   14,
    16,   17,   19,   21,   23,   25,   28,   31,
    34,   37,   41,   45,   50,   55,   60,   66,
    73,   80,   88,   97,  107,  118,  130,  143,
   157,  173,  190,  209,  230,  253,  279,  307,
   337,  371,  408,  449,  494,  544,  598,  658,
   724,  796,  876,  963, 1060, 1166, 1282, 1411,
  1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
  3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
  7132, 7845, 8630, 9493,10442,11487,12635,13899,
  15289,16818,18500,20350,22385,24623,27086,29794,
    32767
};

static const s8 ima_index_table[16] = {
    -1, -1, -1, -1,  2,  4,  6,  8,
    -1, -1, -1, -1,  2,  4,  6,  8
};

// ---------------------------------------------------------------------------
// Global VT state (EWRAM)
// ---------------------------------------------------------------------------
EWRAM_BSS VTState vt;

// Runtime flag.  Set by mapVTinit so the PPU $2008+ divert in ppu.s only
// fires for VT cartridges, leaving the standard NES register-mirror path
// intact for non-VT mappers.
EWRAM_BSS u8 vt_active = 0;

// CHR bank shadow registers ($2012-$2017 in PPU space, plus $2016/$2017).
EWRAM_BSS u8 vt_chr_reg[6];      

// Extra CHR/PPU bank registers -- see vt_regs.h for layout.
EWRAM_BSS u8 vt_chr_reg_2018;
EWRAM_BSS u8 vt_chr_reg_201A;
EWRAM_BSS u8 vt_chr_outer_4100;

// Array tracking target PRG assignments to be handled safely in ASM
// SESSION 21b26: 16-bit, NOT u8.  The PRG bank number is inner|middle|
// (outer<<8), so any cart using a non-zero OUTER bank produces a bank >= 256.
// Truncating to 8 bits silently dropped the outer bank and mapped the game to
// the wrong 2 MB half -- VG Pocket titles in outer bank 1 crashed instantly
// (bank 0x11C became 0x1C).  map89_/mapAB_/mapCD_/mapEF_ already accept 9-bit
// banks: they mask with rommask>>13, which is 511 for a 4 MB image.
u16 vt_prg_banks[4];
u8 vt_prg_dirty = 0;       /* s.87: mask of changed PRG windows */
static void vt_prg_invalidate(void);
// Set when the nametable arrangement changed; consumed by write_vt4xxx, which
// calls vt_set_mirroring() (cart.s) from ARM context with a valid stack.
EWRAM_BSS u8 vt_mirror_dirty;
EWRAM_BSS u8 vt_mirror_value;

// ---------------------------------------------------------------------------
// VT03 enhanced DMA control ($4034)
// ---------------------------------------------------------------------------
// VT03 datasheet, p.37:
//   $4014 W -- High byte of source address. ($XX[X]0)
//   $4034 W -- Settings:
//     bit 0     SEL47  0 = sprite DMA -> $2004, 1 = video DMA -> $2007
//     bits 1-3  length (000=256, 100=16, 101=32, 110=64, 111=128)
//     bits 4-7  source address mid nibble ($XX[X]0)
//
// Writing $4014 starts the DMA.  Real silicon copies (length) bytes from
// CPU source ($4014<<8 | $4034&0xF0) to either $2004 (sprite OAM) or $2007
// (PPU memory -- typically palette uploads at $3F00).
//
// PocketNES's stock _4014w in ppu.s ignores $4034 and always does the
// 256-byte sprite DMA.  We track $4034 here and the modified $4014 path
// in mapVT.s (write_vt4xxx) dispatches video-DMA via vmdata_W when bit 0
// is set.  Default 0 = sprite DMA (matches power-on behavior).
//
// Lonely Island writes $4034=$0F then $4014=$04 at $E0D0 to push palette
// data from CPU $0400-$047F to PPU $3F00 (128-byte video DMA).  Without
// this fix the palette never gets initialized off the all-$3F boot value,
// producing a black screen even though the rest of the game runs fine.
u8 vt_dma_settings = 0;
/* s.86: DMA source address, low byte.  $4034 bits 4-7 on VT03 (and on VT369
 * while $201D bit 0 is clear); $4024 on VT369 in enhanced mode, as
 * Furbtendulator's APU_VT369::IntWrite.  Used by both $4014 paths. */
EWRAM_BSS u8 vt_dma_lo;

// Index helper for vt_chr_reg[] from the raw $20xx low byte.
static inline int vt_chr_reg_index(u8 addr_lo)
{
    if (addr_lo >= 0x12 && addr_lo <= 0x17) return addr_lo - 0x12;
    return -1;
}

// ---------------------------------------------------------------------------
// Power-on / reset
// ---------------------------------------------------------------------------
#include <stddef.h>
EWRAM_BSS u8 vt_timer_render_seen = 0;
EWRAM_BSS u8 vt_timer_armed = 0;
#ifdef VT_TIMER_LOG
EWRAM_BSS u32 vt_tlog[256];   /* diagnostic: (dot offset in frame, tag<<28|frametotal) pairs */
EWRAM_BSS u8  vt_tlog_idx;
#endif
EWRAM_BSS u32 vt_timer_last_fire;  /* s.87: timestamp of the last VT timer expiry (sound.s) */
EWRAM_BSS u32 vt_w41_now;          /* s.87: exact time of the current $41xx write (mapVT.s) */
EWRAM_BSS u8 vt_bank_nomangle;   /* s.87: $4107/$4108 not swapped */
EWRAM_BSS u8 vt_w41_fast;        /* s.87: write_vt4xxx_v fast paths (mapVT.s) */
EWRAM_BSS void *vt_w4_next;      /* s.87: the ROM writemem_4 behind it */
EWRAM_BSS void *vt_w4_slow;      /* s.89: behind vt_w4_bank (mapVT.s) */
/* s.89: for vt_w4_bank: PRG mask, OR, and the window $4107/$4108 map */
EWRAM_BSS struct { u32 msk, orr; u8 win[2]; } vt_q __attribute__((aligned(4)));
_Static_assert(offsetof(VTState, timer_period)  == 0x68, "sound.s vt_timer asm uses +0x68");
_Static_assert(offsetof(VTState, timer_ctrl)    == 0x6C, "sound.s vt_timer asm uses +0x6C");
_Static_assert(offsetof(VTState, want_timer_irq)== 0x6D, "sound.s vt_timer asm uses +0x6D");
/* ppuctrl1 shadow, derived from a linked symbol so it survives globalptr
   layout drift between tree generations (a hardcoded base already burned
   us twice).  Offsets within the globalptr block: wantirq=+0x420,
   ppuctrl1=+0x45A (stable, defined by the _m_ list in equates.h). */
extern u8 _wantirq;
#define VT_PPUCTRL1_SHADOW (*((volatile u8 *)&_wantirq - 0x420 + 0x45A))

/* s.87: frame pacing.  The frame end used to wait with IntrWait(0, VBlank),
 * which remembers only ONE pending vblank: a frame that ran past two vblanks
 * left the next cheap frames each waiting a whole GBA frame, and Fire Fighter
 * VT369 (frames of very uneven cost) ran at 44 NES fps while it emulates 67
 * with no wait at all.  Now every GBA vblank adds a credit (vt_gba_vbl, counted
 * in vt_timer_tick_frame from the vblank IRQ) and every NES frame spends one;
 * the frame end waits only while it has no credit.  A backlog of more than 3
 * (after the menu, or a stall) is dropped rather than raced through. */
EWRAM_BSS u32 vt_gba_vbl;
EWRAM_BSS u32 vt_nes_paced;
EWRAM_BSS u8  vt_pace_waits;

__attribute__((target("arm")))
int vt_vsync_ahead(void)
{
    s32 credit = (s32)(vt_gba_vbl - vt_nes_paced);
    if (credit > 3) vt_nes_paced = vt_gba_vbl - 1;
    else if (credit < 0) vt_nes_paced = vt_gba_vbl;
    /* Two waits and still no credit: the vblank IRQ is not counting (it
     * bails when nested).  Go on, as the old single wait would have. */
    if ((s32)(vt_gba_vbl - vt_nes_paced) > 0 || vt_pace_waits >= 2) {
        vt_nes_paced++;
        vt_pace_waits = 0;
        return 0;                   // this frame had its vblank: go on
    }
    vt_pace_waits++;
    return 1;                       // ahead of the GBA: wait for a vblank
}

__attribute__((target("arm")))
void vt_timer_tick_frame(void)
{
    /* Per-frame supervisor, called from the vblank handler in ppu.s: ONLY
       maintains the boot-safety latch.  The actual VT timer lives on the
       cycle-accurate timeout system (vt_timer_handler in sound.s) so its
       IRQ has correct MID-FRAME phase -- LI's handler is its raster engine,
       and a vblank-phased IRQ forced stale $2000/$2001 shadows every
       frame, blanking the picture. */

    // Keep the registered wait-loop speed hack armed.  cpuhack_reset (and any
    // encryption-mode op-table rebuild) restores stock handlers, wiping the
    // hack; set_cpu_hack early-outs when the hack is already current, so
    // re-arming every frame is idempotent and effectively free.
    //
    // Session-20b3 NOTE: this block used to also carry an SA-specific
    // "mode-adaptive y-variant" installer that hand-seeded a cycle-drain hack
    // for Star Ally's CMP $6816 / BNE *-5 wait loop.  It was removed.  Two
    // findings killed it:
    //   1. The "~58% of guest time in the wait loop" figure that motivated it
    //      was measured at BOOT.  At steady-state GAMEPLAY the loop is only
    //      ~8% of execution (PC-histogram, f300+); the game spends its time
    //      in real per-frame logic (~0x0600F8xx), which no loop-skip touches.
    //   2. The cycle-drain (usespeedhack) fires on a SMALL remaining budget
    //      each visit -- events are frequent -- so each drain skips few
    //      iterations while paying fixed per-call overhead.  Net result:
    //      the armed build measured 33-41% vs 67% unarmed, i.e. the hack made
    //      SA SLOWER.  SA is now left to the general finder, which installs
    //      the semantically-correct _D0y (BNE) handler benignly (67%, stable
    //      through an f2400 soak).  The finder must therefore NOT be gated off
    //      for VT carts (see new_speed_hack.c) -- doing so also removed the
    //      hack Lonely Island genuinely relies on and dropped LI 100% -> ~22%.
    /* s.88: only the hand-installed Lonely Island hack below (hack_pc
     * 0x0600E098).  Re-arming whatever the finder put in slot 1 fired at a
     * random point of the NES frame: in Jumper slot 1 is the sprite-0 wait,
     * so the main loop's idle JMP ran unhacked until the next sprite-0 hit
     * (90K cycles a frame). */
    if (vt_active && speedhacks[1].hack_pc == (const u8 *)0x0600E098u) {
        set_cpu_hack(1);
    }

    vt_gba_vbl++;               // s.87: frame pacing (vt_vsync_ahead)

    if (!vt_timer_render_seen) {
        if (VT_PPUCTRL1_SHADOW & 0x18) vt_timer_render_seen = 1;
    }
}

// ---------------------------------------------------------------------------
// Mapper 419 (Taikee TK-8007 MCU, Table Soccer VT03): the 3-bit ADPCM chip's
// handshake.  NintendulatorNRS mapper419.cpp / Hardware/Sound/s_ADPCM3Bit.cpp:
// $4016 bit 2 is the data clock (rising edge latches the high nibble, falling
// edge the low one), $410F bits 0-3 the data nibble, and $4017 reads return
// bit 4 = READY (frame buffer not full) and bit 3 = NOT clock.  The game
// spins on AND #$18 of $4017 before every byte (F5FC-F606), so without these
// bits it never leaves its first command: black screen.  Only the protocol and
// the 12-frame buffer are modelled; the decoded samples are NOT played.
// ---------------------------------------------------------------------------
EWRAM_BSS u8 vt_tk8007;        // 1 = mapper 419 (read by mapVT.s hook install)
EWRAM_BSS u8 vt_tk_4017;       // bits 3-4 ORed into $4017 reads (mapVT.s)
EWRAM_BSS u8 vt_tk_data;       // $410F data nibble, stored by mapVT.s write_tk4xxx
EWRAM_BSS static struct {
    u8  clock, latch, command, bytes_left, ready, frames, nin;
    u8  in[2];
    u16 period;
    u32 ft, acc;
} tk;

static inline __attribute__((always_inline)) void tk_status(void)   /* s.105: inline */
{
    vt_tk_4017 = (u8)((tk.ready ? 0x10 : 0) | (tk.clock ? 0 : 0x08));
}

static void tk_reset(void)
{
    memset(&tk, 0, sizeof tk);
    tk.command = 0xFF;
    tk.period  = 512;
    tk.ready   = 1;
    tk.ft      = frametotal;
    vt_tk_data = 0;
    tk_status();
}

/* Frames play out at period*21 chip clocks each; the chip runs at 4.09 MHz,
 * about 68057 clocks per NES frame.  Drained lazily from frametotal: nothing
 * reads the buffer depth except the next 0x06 command. */
static void tk_drain(void)
{
    u32 now = frametotal, n = now - tk.ft;
    tk.ft = now;
    if (!tk.frames) { tk.acc = 0; return; }
    if (n > 8) n = 8;
    tk.acc += n * 68057u;
    u32 per = (u32)(tk.period ? tk.period : 1) * 21u;
    while (tk.frames && tk.acc >= per) { tk.acc -= per; tk.frames--; }
    if (!tk.frames) tk.acc = 0;
}


void vt_tk_write4016(u8 val)
{
    u8 clk = (val >> 2) & 1;
    if (!tk.clock && clk) {
        tk.latch = (u8)(vt_tk_data << 4);
    } else if (tk.clock && !clk) {
        tk.latch |= vt_tk_data;
        if (tk.command == 0x55 && tk.latch == 0xAA) {
            tk_reset();
        } else {
            if (tk.bytes_left) {
                if (tk.nin < 2) tk.in[tk.nin] = tk.latch;
                tk.nin++;
                tk.bytes_left--;
            } else {
                tk_drain();
                switch (tk.latch) {
                case 0x03: tk.bytes_left = 2; break;
                case 0x04: tk.frames = 0; tk.bytes_left = 96; break;
                case 0x06: if (tk.frames < 12) { tk.ready = 1; tk.bytes_left = 8; } break;
                case 0x07: tk.frames = 0; break;
                default:   break;
                }
                tk.command = tk.latch;
            }
            if (!tk.bytes_left) {
                if (tk.command == 0x03 && tk.nin >= 2) {
                    tk.period = (u16)(tk.in[0] | (tk.in[1] << 8));
                } else if (tk.command == 0x06 && tk.nin) {
                    tk_drain();
                    tk.frames++;
                    if (tk.frames >= 12) tk.ready = 0;
                    else tk.bytes_left = 8;
                }
                tk.nin = 0;
            }
        }
    }
    tk.clock = clk;
    tk_status();
}

void vt_reset(void)
{
    { extern void vt369_reset(void); vt369_reset(); }   /* guide s.82 */
    { extern void vt369_snd_reset(void); vt369_snd_reset(); }   /* guide s.84 */
    vt_dma_lo = 0;
    // Preserve submapper across reset -- loadcart.c sets it from the iNES
    // header before mapVTinit runs.
    u8 saved_submapper = vt.submapper;

    memset(&vt, 0, sizeof(VTState));
    vt.submapper = saved_submapper;

    vt_tk8007 = (vt.submapper & 0x40) ? 1 : 0;
    tk_reset();

    vt_timer_render_seen = 0;
    vt_timer_armed       = 0;
    vt_timer_last_fire   = 0x80000000u;   /* no expiry yet */
    vt_w41_fast          = 0;

    /* Clear any IRQ lines pended before this cart took over (the ROM menu
       runs the APU frame sequencer with vt_active=0, so a 2A03 frame IRQ
       asserted there sticks -- observed _wantirq==0x40 at cart runtime.
       A VT game cannot ack it ($4015 is never read), so the first CLI
       would storm.  Fresh cart = no pending interrupts. */
    {   extern u8 _wantirq;
        _wantirq = 0;
    }

    // ADPCM channels default period = 0x006F (matches Furbtendulator APU_VT32)
    vt.adpcm[0].period       = 0x006F;
    vt.adpcm[1].period       = 0x006F;
    vt.adpcm[0].rate_counter = 0x006F;
    vt.adpcm[1].rate_counter = 0x006F;
    vt.adpcm[0].step_size = (u8)ima_step_table[0];
    vt.adpcm[1].step_size = (u8)ima_step_table[0];

    // Default clock control: normal speed (no *3 CPU, no half-speed PPU)
    vt.reg[VT_REG_CLKCTRL]  = 0x00;
    vt.reg[VT_REG_SYSCTRL2] = 0x00;
    vt.reg[VT_REG_SYSCTRL3] = 0x00;

    // --- Hard-reset register defaults from Furbtendulator h_OneBus.cpp::reset()
    //
    // Skipping these causes the visible "flat gray screen then reset loop"
    // because all the initial PRG banks map wrong.
    vt.reg[0x00] = 0x00;          // PA21 high-bit overlay
    vt.reg[0x05] = 0x00;          // COMR6 / COMR7
    vt.reg[0x07] = 0x00;          // PQ0  -> $8000-$9FFF
    vt.reg[0x08] = 0x01;          // PQ1  -> $A000-$BFFF
    vt.reg[0x09] = 0xFE;          // PQ2  -> $C000-$DFFF when PQ2EN, else fixed 0xFE
    vt.reg[0x0A] = 0x00;          // PA8 / PQ3
    vt.reg[0x0B] = 0x00;          // PS / PQ2EN -- PS=0 means prgAND=0x3F
    vt.reg[0x0F] = 0xFF;          // Security register reset value

    // CHR bank shadow defaults (mirror reg2000[0x12..0x17] in Furb).
    vt_chr_reg[0] = 0x04;         // $2012
    vt_chr_reg[1] = 0x05;         // $2013
    vt_chr_reg[2] = 0x06;         // $2014
    vt_chr_reg[3] = 0x07;         // $2015
    vt_chr_reg[4] = 0x00;         // $2016
    vt_chr_reg[5] = 0x02;         // $2017

    vt_chr_reg_2018   = 0x00;
    vt_chr_reg_201A   = 0x00;
    vt_chr_outer_4100 = 0x00;

    // OneBus mapper-256 opcode encryption.
    /* low nibble only: bits 6/7 tag mappers 419/405 (loadcart.c).  The 405 tag
     * used to make every mapper-405 cart run with opcode encryption on. */
    vt.encryption_mode    = vt.submapper & 0x0F;   // 0 if pre-NES2.0
    vt.encryption_active  = (vt.encryption_mode >= 12);
    vt.encryption_pending = false;
    vt.encryption_next    = false;

    // Permute op_table per current encryption state so the 6502 fetch
    // path dispatches encrypted bytes to the right handlers without any
    // changes to the asm-side fetch macro.  See vt_rebuild_optable below.
    vt_rebuild_optable();

    vt_mmc3_reset();

    // Recompute PRG banks internally (all windows: s.87)
    vt_bank_nomangle = (vt.submapper & 0x4F) != 2;
    vt_prg_invalidate();
    vt_recompute_prg_banks();

    // After the CHR bank defaults are set, do the initial 8KB CHR-from-PRG
    // sync so the first frame the game tries to render has something to
    // pull tile data from.
    vt_chr_sync_from_prg();

    // ------------------------------------------------------------------
    // Session-11 perf: hand-seed the speed hack for the game's vblank
    // wait loop.  Profiling showed ~60% of host time in the canonical
    // _C5/_F0 handlers -- the guest spinning in LDA $26/CMP $26/BEQ at
    // $E094 (fixed bank, hosted in VRAM at 0x0600E094).  The general
    // quickhackfinder pattern-matches raw bytes and can't be trusted
    // under opcode encryption, but THIS loop is provably safe: its
    // branch byte $F0 is invariant under the bit5<->6 swap and the loop
    // has no side effects.  Verify the exact raw signature and install
    // via set_cpu_hack (encryption-aware: s.86 decodes the opcode through
    // vt_op_dec_p and patches the raw byte, for every submapper).
    // Loop cost ~9 cycles/iteration; num_incs=0 (pure wait).
    {
        static const u8 sig[6] = {0xC5,0x26,0xA5,0x26,0xF0,0xFC};
        const volatile u8 *fb = (const volatile u8 *)0x0600E094u;
        int match = 1;
        for (int i = 0; i < 6; i++) if (fb[i] != sig[i]) { match = 0; break; }
        if (match) {
            speedhacks[1].hack_pc = (const u8 *)0x0600E098u;  // the BEQ
            speedhacks[1].num_incs = 0;
            speedhacks[1].hack_was_used = 0;
            speedhacks[1].frames_hack_not_used = 0;
            speedhacks[1].cycles_per_iteration = 9;
            speedhacks[1].divider = 1;
            set_cpu_hack(1);
        }
    }

}

// ---------------------------------------------------------------------------
// OneBus dynamic PRG bank mapping
// ---------------------------------------------------------------------------
// Real VT chips don't have fixed bank routing -- the four 8KB windows at
// $8000/$A000/$C000/$E000 are recomputed every time the page-size register
// ($410B), the COMR6 control ($4105 bit 6), the high-bit overlay ($4100,
// $410A), or any of the bank-select registers ($4107-$4109) changes.
//
// This decoupled design sets up the banking map within C array vt_prg_banks
// and alerts ASM by setting vt_prg_dirty. This safely avoids AAPCS calling
// convention issues corrupting m6502_pc (`r9`) and m6502_mmap (`r4`) across
// the bridge.

EWRAM_BSS u16 vt_prg_bank6;    /* s.81: VT369 $6000-$7FFF ROM bank ... */
EWRAM_BSS u8  vt_prg6_rom;     /* ... and whether it is mapped ($411C bit 6) */
EWRAM_BSS u8  vt_prg_apply_mask;  /* s.87: scratch for vt_apply_prg_dirty */
extern u8 vt_console;

// ---------------------------------------------------------------------------
// PRG window resync (matches h_OneBus.cpp::syncPRG).
//
// Real OneBus silicon arranges the four 8KB windows under three controls:
//   - PQ2EN ($410B bit 6): if 0, $C000 fixes to 0xFE; if 1, $C000 reads PQ2
//   - COMR6 ($4105 bit 6): if 1, slot 8 and slot C swap destinations
//                          (the windows literally trade addresses)
//   - prgAND / prgOR:      driven by PS ($410B bits 0-2), PQ3 ($410A) and
//                          PA21-PA24 ($4100 bits 4-7)
//
// s.87: vt_prg_dirty is a mask of the windows that changed (bits 0-3 =
// $8000/$A000/$C000/$E000, bit 4 = the VT369 $6000 window), and
// vt_apply_prg_dirty (mapVT.s) re-maps only those.  Fire Fighter VT369 writes
// $4107/$4108 about 65 times a frame, mostly with the value already there,
// and every write used to re-map all four windows.  vt_reset forces a full
// apply by invalidating the shadow first (vt_prg_invalidate).
//
void vt_recompute_prg_banks(void)
{
    u32 ps  = vt.reg[0x0B] & 0x07;
    u32 msk = (ps == 7) ? 0xFF : (0x3Fu >> ps);
    u32 orr = ((u32)vt.reg[0x0A] | ((u32)(vt.reg[0x00] >> 4) << 8)) & ~msk;
#define VT_PHYS(bnk) (((u32)(bnk) & msk) | orr)
    u32 b[4];
    b[0] = VT_PHYS(vt.reg[0x07]);
    b[1] = VT_PHYS(vt.reg[0x08]);
    b[2] = VT_PHYS((vt.reg[0x0B] & 0x40) ? vt.reg[0x09] : 0xFE);
    b[3] = VT_PHYS(0xFF);
    if (vt.reg[0x05] & 0x40) {          // COMR6: slots 8 and C trade places
        u32 t = b[0]; b[0] = b[2]; b[2] = t;
    }
    vt_q.msk = msk; vt_q.orr = orr;
    vt_q.win[0] = (vt.reg[0x05] & 0x40) ? 2 : 0; vt_q.win[1] = 1;
    u32 dirty = 0;
    for (int i = 0; i < 4; ++i)
        if (vt_prg_banks[i] != b[i]) { vt_prg_banks[i] = (u16)b[i]; dirty |= 1u << i; }

    /* s.81: VT369 maps PRG ROM at $6000-$7FFF when $411C bit 6 is set, bank
     * $4112 (h_OneBus.cpp syncPRG).  Table Soccer VT369 runs its boot code
     * there; with SRAM in its place the 6502 ran zeros and never set up the
     * palette.  vt_apply_prg_banks (mapVT.s) applies it on VT369 only. */
    u8  p6 = (vt_console == 0x0A) && (vt.reg[0x1C] & 0x40);
    u16 k6 = (u16)VT_PHYS(vt.reg[0x12]);
#undef VT_PHYS
    if (p6 != vt_prg6_rom || (p6 && k6 != vt_prg_bank6)) dirty |= 0x10;
    vt_prg6_rom  = p6;
    vt_prg_bank6 = k6;

    vt_prg_dirty |= (u8)dirty;
}

/* The next vt_recompute_prg_banks marks every window changed. */
static void vt_prg_invalidate(void)
{
    for (int i = 0; i < 4; ++i) vt_prg_banks[i] = 0xFFFF;
    vt_prg6_rom = 0xFF;
}

// ---------------------------------------------------------------------------
// MMC3 compatibility forwarder
// ---------------------------------------------------------------------------
// Per the NESdev wiki article "VT02+ MMC3 Compatibility Registers":
//
//     "Backwards compatibility is realized by way of forwarding CPU writes
//      to $8000-$FFFF to the appropriate VT02+ register."
//
// Without forwarding these writes, games that expect MMC3 bank routing
// hang immediately after boot jumping into unmapped ROM locations.

// Last byte written to $8000 -- selects which entry $8001 modifies.
// s.93: global, mapVT.s write_vt_rom reads it for its command 6/7 fast path.
EWRAM_BSS u8 vt_mmc3_cmd;
// A CHR bank changed through $8001: mapVT.s write_vt_rom then records a raster
// band at the current scanline, as ppu.s does for $2012-$2017 (guide s.79;
// ppu_vt.c's s.73 comment claimed this call existed -- it did not, so MMC3-
// style mid-frame CHR switches, e.g. a VG Pocket racer's dashboard, were lost).
EWRAM_BSS u8 vt_mmc3_chr_touched;
EWRAM_BSS u8 vt369_gpio_mask[4], vt369_gpio_latch[4];   /* VT369 $4140-$415F (s.84) */

// VT32/VT369 multiply/divide unit ($4130-$4137, guide s.80).
EWRAM_BSS u8  vt_alu_on;        /* console type VT32/VT369 (loadcart.c) */
EWRAM_BSS u8  vt_console;       /* NES 2.0 extended console type, 0 if none */
/* s.93: what a $4119 read returns, set by loadcart.c from the NES 2.0 header.
 * Bits 3-4 (XPORN, XF5OR6) are the console's TV system: $18 PAL or Dendy, $00
 * NTSC (Furbtendulator APU_OneBus::IntRead; VT32/VT369 always read $00).
 * vt_pal_dma_shift: a VT03 in the NTSC region writes a video DMA's palette
 * bytes one entry early (datasheet: "if NTSC, shift palette data one byte";
 * Furbtendulator PPU_OneBus::IntWrite), so games read $4119 and DMA to
 * $3F01 instead of $3F00. */
EWRAM_BSS u8  vt_4119;
EWRAM_BSS u8  vt_pal_dma_shift;
EWRAM_BSS u8  vt_alu_rd[16] __attribute__((aligned(4)));  /* read-back for $4130-$413D (mapVT.s; s.87: word stores) */
EWRAM_BSS u32 vt_alu14;
EWRAM_BSS u16 vt_alu56, vt_alu67;

static void vt_mmc3_reset(void)
{
    vt_mmc3_cmd = 0;
}

void vt_mmc3_forward(u16 addr, u8 val)
{
    // FWEN: if $410B bit 3 is set, the silicon stops forwarding.  This is
    // how multicarts like "Classic Max Lite 120-in-1" stop e.g. Bolt Fighter
    // from clobbering bank registers with garbage during gameplay.
    if (vt.reg[0x0B] & 0x08) return;

    switch (addr & 0xE001) {
        case 0x8000: {
            // s21b59: mapper 256 submappers 1/2 remap the MMC3 bank-select
            // index (NintendulatorNRS mapper256.cpp write8, mmc3Mangle[][]),
            // applied BEFORE the value is used anywhere, as NRS does.
            static const u8 mmc3_mangle[16][8] = {
                {0,1,2,3,4,5,6,7},{5,4,3,2,1,0,6,7},{0,1,2,3,4,5,7,6},{0,1,2,3,4,5,6,7},
                {0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},
                {0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},
                {0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7}};
            val = (u8)((val & 0xF8) | mmc3_mangle[vt.submapper & 0x0F][val & 0x07]);
            // MMC3 cmd register.  Save the byte; the high bits also feed
            // into VT's $4105 (which holds COMR6 etc.).
            vt_mmc3_cmd = val;
            {
                const u8 old5 = vt.reg[0x05];
                vt.reg[0x05] = (old5 & 0x20) | (val & 0xDF);
                // COMR6 (bit 6) flip is a PRG bank rearrangement -> recompute.
                // s.93: only then.  The command bits pick the register the
                // next $8001 writes; Soccer 2009 writes $8000 ~30 times a frame
                // and each recompute cost ~1K cycles.
                if ((old5 ^ vt.reg[0x05]) & 0xC0) vt_recompute_prg_banks();
            }
            break;
        }

        case 0x8001:
            // MMC3 data register.  We currently only act on the two PRG
            // bank cases (cmd 6 and 7).
            switch (vt_mmc3_cmd & 0x07) {
                case 0:
                    if (vt_chr_reg[4] != val) { vt_chr_reg[4] = val; vt_chr_sync_from_prg(); vt_mmc3_chr_touched = 1; }
                    break;
                case 1:
                    if (vt_chr_reg[5] != val) { vt_chr_reg[5] = val; vt_chr_sync_from_prg(); vt_mmc3_chr_touched = 1; }
                    break;
                case 2:
                    if (vt_chr_reg[0] != val) { vt_chr_reg[0] = val; vt_chr_sync_from_prg(); vt_mmc3_chr_touched = 1; }
                    break;
                case 3:
                    if (vt_chr_reg[1] != val) { vt_chr_reg[1] = val; vt_chr_sync_from_prg(); vt_mmc3_chr_touched = 1; }
                    break;
                case 4:
                    if (vt_chr_reg[2] != val) { vt_chr_reg[2] = val; vt_chr_sync_from_prg(); vt_mmc3_chr_touched = 1; }
                    break;
                case 5:
                    if (vt_chr_reg[3] != val) { vt_chr_reg[3] = val; vt_chr_sync_from_prg(); vt_mmc3_chr_touched = 1; }
                    break;
                case 6:
                    vt.reg[0x07] = val;
                    vt_recompute_prg_banks();
                    break;
                case 7:
                    vt.reg[0x08] = val;
                    vt_recompute_prg_banks();
                    break;
            }
            break;

        case 0xA000:
            // Mirroring, via the MMC3 compatibility register.  Same bit-0
            // encoding as $4106 above.  (Lonely Island drives $4106 directly
            // and never touches $A000, but other VT carts do.)
            if ((vt.reg[0x06] ^ val) & 0x01) {
                vt_mirror_value = val & 0x01;
                vt_mirror_dirty = 1;
            }
            vt.reg[0x06] = (vt.reg[0x06] & ~0x01) | (val & 0x01);
            break;

        case 0xA001:
            // WRAM enable / write-protect. VT has no $6000 WRAM by default.
            break;

        // MMC3 IRQ Registers. They map exactly to the underlying VT Timer Registers.
        case 0xC000: vt_reg_write(VT_REG_TIMER_LO, val); break;
        case 0xC001: vt_reg_write(VT_REG_TIMER_HI, val); break;
        case 0xE000: vt_reg_write(VT_REG_TIMER_CTRL, val); break;
        case 0xE001: vt_reg_write(0x04, val); break;
    }
}

// ---------------------------------------------------------------------------
// VT09 opcode decryption
// ---------------------------------------------------------------------------
// The VT09 CPU fetches opcodes through a byte-wide XOR gate wired to 0xA1.
// The gate is enabled/disabled by a flip-flop that is set by writes to
// $410F and actually committed on the next JMP/JMPI instruction.
// See Furbtendulator CPU_VT32::GetOpcode / IN_JMP for the reference impl.

void vt09_set_encryption(bool enable)
{
#if VT09_ENCRYPTION
    vt.encryption_pending = true;
    vt.encryption_next    = enable;
#endif
}

// Bit-permutation per Furb CPU_OneBus::Unscramble (OneBus.cpp:47-73).
// Only the OPCODE byte goes through this; operand bytes are NOT permuted.
u8 vt09_decode_opcode(u8 raw)
{
#if VT09_ENCRYPTION
    if (!vt.encryption_active) return raw;
    switch (vt.encryption_mode) {
        case 12: {
            // bit-swap 6<->7 and 1<->2, mask out 0xC6
            u8 r = raw & (u8)~0xC6;
            if (raw & 0x40) r |= 0x80;
            if (raw & 0x80) r |= 0x40;
            if (raw & 0x02) r |= 0x04;
            if (raw & 0x04) r |= 0x02;
            return r;
        }
        case 13: {
            // bit-swap 1<->4
            u8 r = raw & (u8)~0x12;
            if (raw & 0x10) r |= 0x02;
            if (raw & 0x02) r |= 0x10;
            return r;
        }
        case 14: {
            // bit-swap 6<->7
            u8 r = raw & (u8)~0xC0;
            if (raw & 0x80) r |= 0x40;
            if (raw & 0x40) r |= 0x80;
            return r;
        }
        default: { 
            // sub-mapper 15 (and any other >=12 not enumerated above):
            // bit-swap 5<->6
            u8 r = raw & (u8)~0x60;
            if (raw & 0x40) r |= 0x20;
            if (raw & 0x20) r |= 0x40;
            return r;
        }
    }
#else
    return raw;
#endif
}

// ---------------------------------------------------------------------------
// vt_rebuild_optable()
//
// To implement VT369 opcode encryption *without* touching the (very hot,
// flag-sensitive) `fetch` macro in 6502mac.h, we permute the table itself
// whenever encryption state changes.
//
// __attribute__((target("arm"))) is required because this function is now
// called from ARM-mode assembly in speedhack_asm.s::cpuhack_reset via
// `bl_long`, which expands to `mov lr,pc; ldr pc,=label`.
// Note: op_table is declared in asmcalls.h as extern void* op_table[256]
// EWRAM_BSS: this 1KiB snapshot is read only during table rebuilds (reset +
// encryption-mode commits), far too cold to justify IWRAM.  Evicting it
// gives the user stack the headroom it lost when the mem.s end-block was
// pulled back inside the 32KiB boundary (deep menu call chains reach ~0x140
// below the stack top and were popping IWRAM_CANARY_2 as a return address).
EWRAM_BSS static void *vt_optable_canonical[256];
static u8    vt_optable_saved = 0;
static void vt_sh_tables(void);
static void vt_optable_load(void);
extern const u8 *_speedhack_pc, *_speedhack_pc2, *_speedhack_pcb, *_speedhack_pcb2;

__attribute__((target("arm")))
void vt_rebuild_optable(void)
{
    // Snapshot the pristine table on first call.
    if (!vt_optable_saved) {
        for (int i = 0; i < 256; ++i) vt_optable_canonical[i] = op_table[i];
        vt_optable_saved = 1;
    }
    vt_optable_load();
    _speedhack_pc = 0;
    _speedhack_pc2 = 0;
    _speedhack_pcb = 0;             /* s.98: the second hack's slot went too */
    _speedhack_pcb2 = 0;
    speedhacks[2].hack_pc = 0;
}

/* s.88: the encrypted table, its decode and the speed-hack bytes are built
 * once per encryption mode and copied in on each $4169 toggle.  Jumper
 * toggles four times per NES frame; rebuilding (256 decodes, the raw-byte
 * searches) cost about 300K cycles a frame, and dropping the idle-loop hack
 * each time let the main loop spin: 12 NES fps. */
EWRAM_BSS static void *vt_optable_enc[256];
EWRAM_BSS static u8 vt_op_dec_enc[256];
EWRAM_BSS static u8 vt_sh_raw_c[2][9];
EWRAM_BSS static u8 vt_enc_cache_mode;       /* encryption_mode + 1, 0 = none */
/* s.96: the raw bytes the encryption exchanges, i | dec(i) << 8 with
 * i < dec(i).  Every decode so far is a set of bit swaps, an involution, so
 * a $4169 toggle exchanges these entries of op_table in place instead of
 * copying 1K (64 exchanges for modes 13 and 15, 96 for 12); a decode that
 * is not one (vt_enc_inv 0) reloads the table as before. */
EWRAM_BSS static u16 vt_enc_pairs[128];
EWRAM_BSS static u8 vt_enc_npairs;
EWRAM_BSS static u8 vt_enc_inv;
extern const u8 *vt_op_dec_p;
extern const u8 vt_op_ident[256];
extern u8 vt_sh_raw[9];
extern void *vt_sh_norm[9];

__attribute__((target("arm")))
static void vt_optable_load(void)
{
    const int on = vt.encryption_active != 0;
    if (on && vt_enc_cache_mode != (u8)(vt.encryption_mode + 1)) {
        for (int i = 0; i < 256; ++i) {
            const u8 d = vt09_decode_opcode((u8)i);
            vt_op_dec_enc[i] = d;
            vt_optable_enc[i] = vt_optable_canonical[d];
        }
        u32 np = 0, inv = 1;
        for (u32 i = 0; i < 256; ++i) {
            const u32 d = vt_op_dec_enc[i];
            if (vt_op_dec_enc[d] != i) inv = 0;
            else if (d > i) vt_enc_pairs[np++] = (u16)(i | d << 8);
        }
        vt_enc_npairs = (u8)np;
        vt_enc_inv = (u8)inv;
        vt_enc_cache_mode = (u8)(vt.encryption_mode + 1);
        vt_sh_tables();
    } else if (!vt_sh_norm[0]) {
        vt_sh_tables();
    }
    void *const *src = on ? (void *const *)vt_optable_enc : (void *const *)vt_optable_canonical;
    /* DMA3, 256 words: the loop became a libc memcpy call at ~3.5K cycles */
    {   /* ldm/stm, 8 words at a time (a plain loop became a libc memcpy call) */
        const u32 *sp = (const u32 *)src;
        u32 *dp = (u32 *)op_table;
        for (int i = 0; i < 32; ++i, sp += 8, dp += 8)
            __asm__ volatile ("ldmia %0, {r2-r9}\n\tstmia %1, {r2-r9}"
                              : : "r"(sp), "r"(dp) : "r2","r3","r4","r5","r6","r7","r8","r9","memory");
    }
    vt_op_dec_p = on ? vt_op_dec_enc : vt_op_ident;    /* s.96: a pointer, not a 256-byte copy */
    for (int n = 0; n < 9; ++n) vt_sh_raw[n] = vt_sh_raw_c[on][n];
}

/* $4169: swap tables and keep an installed idle-loop hack.  The raw byte at
 * the hack's address gets the hack handler again if it decodes to a branch
 * or JMP in the new state (set_cpu_hack's rule); the default BNE hack goes
 * back on the byte that now decodes to $D0. */
extern void *speedhackops[9];
extern void _D0y(void);
extern void (*vt_ovl_swap)(void **t, const u16 *pairs, u32 n);   /* loadcart.c: IWRAM copy, or NULL */
__attribute__((target("arm")))
static void vt_optable_toggle(void)
{
    const int on = vt.encryption_active != 0;
    const u8 *p = _speedhack_pc2, *pb = _speedhack_pcb2;
    /* s.98: the second hack is not carried over (Jumper toggles four times a
     * NES frame); its slot gets the old state's handler back before the
     * exchanges, like the first's */
    _speedhack_pcb = 0;
    _speedhack_pcb2 = 0;
    speedhacks[2].hack_pc = 0;
    if (vt_enc_cache_mode != (u8)(vt.encryption_mode + 1) || !vt_enc_inv || !vt_sh_norm[0]) {
        vt_optable_load();
    } else {
        /* s.96: in place.  The two slots the speed hacks changed get the
         * old state's own handlers back first, so the exchanges leave
         * exactly the new state's table (which a full load would copy:
         * Jumper toggles four times a NES frame, ~3.6K cycles each). */
        void *const *old = on ? (void *const *)vt_optable_canonical : (void *const *)vt_optable_enc;
        void **t = op_table;
        const u32 r6 = vt_sh_raw[6];
        t[r6] = old[r6];
        if (p) t[*p] = old[*p];
        if (pb) t[*pb] = old[*pb];
        if (vt_ovl_swap) vt_ovl_swap(t, vt_enc_pairs, vt_enc_npairs);
        else {
            const u16 *pp = vt_enc_pairs;
            for (u32 k = vt_enc_npairs; k; k--) {
                const u32 v = *pp++, a = v & 0xFF, b = v >> 8;
                void *const x = t[a]; t[a] = t[b]; t[b] = x;
            }
        }
        vt_op_dec_p = on ? vt_op_dec_enc : vt_op_ident;
        for (int n = 0; n < 9; ++n) vt_sh_raw[n] = vt_sh_raw_c[on][n];
    }
    if (!p) return;
    op_table[vt_sh_raw[6]] = (void *)_D0y;
    const u8 raw = *p, dec = vt_op_dec_p[raw];
    const int n = dec == 0x4C ? 8 : (dec & 0x1F) == 0x10 ? (dec - 0x10) >> 5 : -1;
    if (n >= 0) op_table[raw] = speedhackops[n];
}

/* s.86: the speed-hack finder and set_cpu_hack read opcode bytes from PRG,
 * which are encrypted on submappers 12-15.  vt_op_dec_p maps a raw byte to the
 * opcode it runs; vt_sh_raw[n] is the raw byte that runs branch n ($10+$20n)
 * or, for n = 8, JMP abs; vt_sh_norm[n] is the handler that byte runs with no
 * hack installed.  A rebuild restores every op_table slot, which removes an
 * installed hack, so the hack state is cleared for set_cpu_hack to redo. */
/* s.96: vt_op_dec_p points at the identity or at vt_op_dec_enc (it was a
 * 256-byte array copied on every toggle) */
#define VT_ID4(n)   (n), (n) + 1, (n) + 2, (n) + 3
#define VT_ID16(n)  VT_ID4(n), VT_ID4((n) + 4), VT_ID4((n) + 8), VT_ID4((n) + 12)
#define VT_ID64(n)  VT_ID16(n), VT_ID16((n) + 16), VT_ID16((n) + 32), VT_ID16((n) + 48)
const u8 vt_op_ident[256] = { VT_ID64(0), VT_ID64(64), VT_ID64(128), VT_ID64(192) };
EWRAM_DATA const u8 *vt_op_dec_p = vt_op_ident;
EWRAM_BSS u8 vt_sh_raw[9];
EWRAM_BSS void *vt_sh_norm[9];

/* s.88: fills vt_sh_raw_c for both states (encrypted from vt_op_dec_enc,
 * when built) and vt_sh_norm; vt_optable_load copies the live row. */
__attribute__((target("arm")))
static void vt_sh_tables(void)
{
    for (int n = 0; n < 9; ++n) {
        u8 canon = n < 8 ? (u8)(0x10 + 0x20 * n) : 0x4C;
        int r = 0;
        if (vt_enc_cache_mode) while (r < 255 && vt_op_dec_enc[r] != canon) r++;
        vt_sh_raw_c[1][n] = (u8)r;
        vt_sh_raw_c[0][n] = canon;
        vt_sh_norm[n] = vt_optable_canonical[canon];
    }
}

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

static inline void _adpcm_decode_nibble(VTAdpcmChan *ch, u8 nibble)
{
    nibble &= 0x0F;

    s16 step = ima_step_table[ch->step_index];
    s32 delta = step >> 3;
    if (nibble & 4) delta += step;
    if (nibble & 2) delta += step >> 1;
    if (nibble & 1) delta += step >> 2;
    if (nibble & 8) delta = -delta;

    s32 pred = (s32)ch->predictor + delta;
    if (pred >  32767) pred =  32767;
    if (pred < -32768) pred = -32768;
    ch->predictor = (s16)pred;
    ch->pcm_out   = ch->predictor;

    int new_idx = (int)ch->step_index + ima_index_table[nibble];
    if (new_idx <  0) new_idx = 0;
    if (new_idx > 88) new_idx = 88;
    ch->step_index = (u8)new_idx;
    ch->step_size  = (u8)ima_step_table[ch->step_index];
}

// Advance a channel by one sample tick.
static inline s16 _adpcm_advance(VTAdpcmChan *ch)
{
    if (!ch->playing) return 0;

    // Rate counter: decode a new nibble only when it underflows.
    if (ch->rate_counter > 1) {
        ch->rate_counter--;
        return ch->pcm_out;
    }
    ch->rate_counter = ch->period ? ch->period : 1;

    // Fetch next byte from ROM
    extern u8 *rombase; 
    u8 byte_val = rombase[ch->cur_addr & 0x7FFFF];
    u8 nibble   = ch->second_nibble ? (byte_val & 0x0F) : (byte_val >> 4);

    if (ch->second_nibble) {
        ch->cur_addr++;
        // End-of-sample detection.
        if (ch->end_addr && ch->cur_addr >= ch->end_addr) {
            ch->playing = false;
            ch->pcm_out = 0;
            return 0;
        }
    }
    ch->second_nibble = !ch->second_nibble;

    _adpcm_decode_nibble(ch, nibble);
    return ch->pcm_out;
}

// ---------------------------------------------------------------------------
// Register write dispatcher
// ---------------------------------------------------------------------------
/* s.88: CPU x3 (VT369 $411C bit 7; h_OneBus/OneBus_VT369.cpp: the CPU
 * runs one cycle per PPU dot instead of one per three).  PocketNES charges
 * each 6502 cycle as 3 dots with immediates (6502mac.h fetch & co.); every
 * such instruction is listed in section vt_cycpatch, and this rewrites the
 * ones in RAM (IWRAM, .vram1) between k*3 and k dots.  ROM handlers (the VT
 * extra opcodes and unofficial ones) keep 3 dots a cycle.  The timeline, the
 * APU, the VT timer and the sound HLE count dots, so they keep their speed,
 * as in the reference (APU->Run every third CPU cycle).  Jumper (an SMB
 * hack) sets it at boot; at 1x its NMI landed inside the main loop's
 * encrypted OAM copy and ran its own code through the opcode swap. */
EWRAM_BSS u8 vt_cpu_x3;
extern const u32 __start_vt_cycpatch[], __stop_vt_cycpatch[];
__attribute__((target("arm")))
void vt_cpu_x3_set(int on)
{
    on = on != 0;
    if (on == vt_cpu_x3) return;
    for (const u32 *p = __start_vt_cycpatch; p < __stop_vt_cycpatch; p++) {
        const u32 a = *p;
        if (a >= 0x08000000u || a < 0x02000000u) continue;   /* ROM: fixed */
        volatile u32 *ins = (volatile u32 *)a;
        const u32 w = *ins;
        const u32 rot = (w >> 8 & 0xF) * 2, imm8 = w & 0xFF;
        const u32 v = rot ? (imm8 >> rot | imm8 << (32 - rot)) : imm8;
        if (v & 0xFF) continue;                       /* not a dot count */
        const u32 k = on ? v / 3 : v * 3;             /* in CYCLE units << 8 */
        if ((k >> 8) > 0xFF) continue;
        *ins = (w & ~0xFFFu) | 0xC00u | (k >> 8);     /* imm8 ror 24 = << 8 */
    }
    vt_cpu_x3 = (u8)on;
}

void vt_reg_write(u8 addr_lo, u8 val)
{
    /* s21b59: mapper 256 submapper 2 swaps $4107/$4108 (NintendulatorNRS
     * mapper256.cpp write4, cpuMangle[][]); identity for all others. */
    if (addr_lo >= 0x07 && addr_lo <= 0x08 && (vt.submapper & 0x4F) == 2)   /* not 419 (tag 0x40): it has no cpuMangle */
        addr_lo ^= 0x0F;   /* 0x07 <-> 0x08 */
    extern void vt_timer_install_now(void);
    if (!vt_timer_armed) {          /* first $41xx touch: start the free-run count */
        vt_timer_armed = 1;
        extern u8 vt_alu_on;
        vt_w41_fast = (vt_alu_on ? 1 : 0) | (vt_bank_nomangle ? 2 : 0);
        vt_timer_install_now();     /* in-core memory-handler context: race-free */
    }
    // $4100-$411F: system control shadow
    if (addr_lo < 0x20) {
        u8 vt_prev_reg = vt.reg[addr_lo];
        vt.reg[addr_lo] = val;

        // $4106 W: "Horizontal/Vertical Scrolling Selector" (NESdev VT02+
        // Registers).  Bit 0 chooses the nametable arrangement, exactly like
        // MMC3's $A000.  PocketVT used to shadow this byte and do nothing
        // else, so a scene that switched to horizontal scrolling kept the
        // iNES header's arrangement: the game's freshly written columns went
        // into a nametable that was never displayed, and the screen stayed
        // black until the camera scrolled far enough for the one nametable it
        // did have to come back around.  Apply it for real.  The switch has to
        // happen from ARM code with a valid stack, so just flag it here and
        // let write_vt4xxx call vt_set_mirroring() on the way out.
        if (addr_lo == 0x06 && ((vt_prev_reg ^ val) & 0x01)) {
            vt_mirror_value = val & 0x01;
            vt_mirror_dirty = 1;
        }

        // $4100 also holds the outer Video Bank 2 in its low nibble
        if (addr_lo == 0x00) {
            u8 new_outer = val & 0x0F;
            if (vt_chr_outer_4100 != new_outer) {
                vt_chr_outer_4100 = new_outer;
                vt_chr_sync_from_prg();
            }
        }

        // OneBus PRG bank mapping depends on these seven registers.
        switch (addr_lo) {
            case 0x00:                  // PA21 high-bit overlay
            case 0x05:                  // COMR6/COMR7 PRG+CHR layout control
            case 0x07:                  // PQ0 -> $8000-$9FFF
            case 0x08:                  // PQ1 -> $A000-$BFFF
            case 0x09:                  // PQ2 -> $C000-$DFFF when enabled
            case 0x0A:                  // PA8 / PQ3 outer PRG bits
            case 0x0B:                  // PS / FWEN / PQ2EN / TSYNEN
                vt_recompute_prg_banks();
                vt_chr_sync_from_prg();
                break;
            case 0x12:                  // VT369: $6000 ROM bank (s.81)
            case 0x1C:                  // VT369: bit 6 maps ROM at $6000
                if (vt_console == 0x0A) {
                    vt_recompute_prg_banks();
                    if (addr_lo == 0x1C) vt_cpu_x3_set((val & 0x80) != 0);   /* s.88: bit 7, CPU x3 */
                }
                break;
            default:
                break;
        }

        switch (addr_lo) {
            case VT_REG_TIMER_LO: // 0x01
                // VT03 datasheet $4101 W: "Preload Times of timer interrupt".
                // Furb h_OneBus.cpp:  case 0x101: reloadValue = val;
                // Just set the preload value.  Don't touch counter, don't
                // start anything.  The counter ticks unconditionally; this
                // is just the value it reloads to when it wraps from 0.
                vt.timer_period = val;
                {   /* s.87: a write right after an expiry sets the running count */
                    extern void vt_timer_reload_check(void);
                    if (vt_timer_armed) vt_timer_reload_check();
                }
                break;
            case VT_REG_TIMER_HI: // 0x02
                // VT03 datasheet $4102 W: "Load preload timer data and start".
                // Furb h_OneBus.cpp:  case 0x102: counter = 0;
                // The "start to count" phrasing is misleading -- the timer
                // is ALWAYS counting on real hardware; there's no enable bit
                // for the counter itself.  Writing $4102 just zeros the
                // counter so the next tick wraps and reloads from $4101.
                // Crucially this does NOT enable the IRQ -- $4104 is the
                // only thing that does that.
                vt.timer_counter = 0;
                vt_timer_install_now();   /* re-phase: counts from this write */
                break;
            case VT_REG_TIMER_CTRL: { // 0x03
                // VT03 datasheet $4103 W: "Disable the timer interrupt".
                // Furb h_OneBus.cpp:  case 0x103: enableIRQ = false;
                //                                 EMU->SetIRQ(1);
                // Disables IRQ generation AND acks any pending IRQ on the
                // CPU side.  Writing any value triggers both.
                vt.timer_ctrl    &= (u8)~0x02;    // bit1 = IRQ enable cleared
                vt.want_timer_irq = 0;
                extern u8 _wantirq;
                _wantirq         &= (u8)~0x02;   // VT_IRQ_MAPPER
                break;
            }
            case 0x04: // $4104 W "Enable the timer interrupt"
                // Furb h_OneBus.cpp:  case 0x104: enableIRQ = true;
                // The only way to actually arm the timer IRQ on real
                // hardware.  Star Ally relies on this -- it writes
                // $4101 (period) + $4103 (clear) + $4104 (arm) in its
                // timer ISR every fire, and never writes $4102.
                vt.timer_ctrl |= 0x02;
                break;
#if VT09_ENCRYPTION
            case VT_REG_SECURITY:
                // $410F: schedule encryption state change
                if (vt_tk8007) { vt_tk_data = val & 0x0F; break; }   /* 419: ADPCM data nibble (mapVT.s normally takes it) */
                vt09_set_encryption(val == 0x00);
                break;
#endif
            default:
                break;
        }
        return;
    }

    // $4130-$4137: VT32/VT369 hardware multiply/divide (guide s.80;
    // NintendulatorNRS OneBus_VT369.cpp APU_VT369::IntWrite/IntRead).
    if (addr_lo >= 0x30 && addr_lo <= 0x37 && vt_alu_on) {
        switch (addr_lo) {
        case 0x30: vt_alu14 = (vt_alu14 & 0xFFFFFF00u) | ((u32)val <<  0); break;
        case 0x31: vt_alu14 = (vt_alu14 & 0xFFFF00FFu) | ((u32)val <<  8); break;
        case 0x32: vt_alu14 = (vt_alu14 & 0xFF00FFFFu) | ((u32)val << 16); break;
        case 0x33: vt_alu14 = (vt_alu14 & 0x00FFFFFFu) | ((u32)val << 24); break;
        case 0x34: vt_alu56 = (u16)((vt_alu56 & 0xFF00) | val); break;
        case 0x35: vt_alu56 = (u16)((vt_alu56 & 0x00FF) | (val << 8));
                   vt_alu14 = (vt_alu14 & 0xFFFFu) * (u32)vt_alu56;        /* multiply */
                   break;
        case 0x36: vt_alu67 = (u16)((vt_alu67 & 0xFF00) | val); break;
        case 0x37: vt_alu67 = (u16)((vt_alu67 & 0x00FF) | (val << 8));
                   if (vt_alu67) {                                          /* divide */
                       u32 q = vt_alu14 / vt_alu67;
                       vt_alu56 = (u16)(vt_alu14 % vt_alu67);
                       vt_alu14 = q;
                   }
                   break;
        }
        /* read-back table for mapVT.s read_vt4xxx ($4130-$413D; $4138-$413D
         * mirror $4130-$4135).  $4136 is the busy count: the result is
         * ready at once here, so it always reads 0. */
        for (int i = 0; i < 4; i++) vt_alu_rd[i] = vt_alu_rd[8 + i] = (u8)(vt_alu14 >> (8 * i));
        vt_alu_rd[4] = vt_alu_rd[12] = (u8)vt_alu56;
        vt_alu_rd[5] = vt_alu_rd[13] = (u8)(vt_alu56 >> 8);
        vt_alu_rd[6] = 0;
        vt_alu_rd[7] = 0;
        return;
    }

    // $4120-$412F: ADPCM channel registers
    if (addr_lo >= 0x20 && addr_lo < 0x30) {
        u8 ch_idx  = (addr_lo - 0x20) >> 3; 
        u8 reg_off = (addr_lo - 0x20) & 0x07;
        VTAdpcmChan *ch = &vt.adpcm[ch_idx];

        switch (reg_off) {
            case VT_ADPCM_ADDR_LO:
                ch->start_addr = (ch->start_addr & 0xFFFFFF00) | val;
                break;
            case VT_ADPCM_ADDR_HI:
                ch->start_addr = (ch->start_addr & 0xFFFF00FF) | ((u32)val << 8);
                break;
            case VT_ADPCM_VOLUME:
                ch->volume = val & 0x7F;
                break;
            case VT_ADPCM_FLAGS:
                ch->flags = val;
                if (val & 0x01) {
                    ch->cur_addr      = ch->start_addr;
                    ch->predictor     = 0;
                    ch->step_index    = 0;
                    ch->step_size     = (u8)ima_step_table[0];
                    ch->second_nibble = false;
                    ch->rate_counter  = ch->period ? ch->period : 1;
                    ch->playing       = true;
                } else {
                    ch->playing = false;
                    ch->pcm_out = 0;
                }
                break;
            case VT_ADPCM_PERIOD_LO:
                ch->period = (ch->period & 0xFF00) | val;
                break;
            case VT_ADPCM_PERIOD_HI:
                ch->period = (ch->period & 0x00FF) | ((u16)val << 8);
                break;
            case VT_ADPCM_END_LO:
                ch->end_addr = (ch->end_addr & 0xFFFFFF00) | val;
                break;
            case VT_ADPCM_END_HI:
                ch->end_addr = (ch->end_addr & 0xFFFF00FF) | ((u32)val << 8);
                break;
            default:
                break;
        }
        return;
    }

    // $4130-$413F: hardware ALU
    if (addr_lo >= 0x30 && addr_lo < 0x40) {
        u8 reg_off = addr_lo - 0x30;
        switch (reg_off) {
            case VT_ALU_OP_A_LO:
                vt.alu_operand_a = (vt.alu_operand_a & 0xFFFFFF00) | val;
                break;
            case VT_ALU_OP_A_HI:
                vt.alu_operand_a = (vt.alu_operand_a & 0xFFFF00FF) | ((u32)val << 8);
                break;
            case VT_ALU_OP_B_LO:
                vt.alu_operand_b = (vt.alu_operand_b & 0xFFFFFF00) | val;
                vt.alu_result = (u32)((s16)vt.alu_operand_a * (s16)vt.alu_operand_b);
                break;
            case VT_ALU_OP_B_HI:
                vt.alu_operand_b = (vt.alu_operand_b & 0xFF00) | ((u32)val << 8);
                break;
            default:
                break;
        }
        return;
    }

    if (addr_lo == 0x69) {
        if (vt.encryption_mode == 13 || vt.encryption_mode == 15) {
            u8 new_active = (val & 1) ? 0 : 1;
            if (new_active != vt.encryption_active) {
                vt.encryption_active = new_active;
                vt_optable_toggle();          /* s.88 */
            }
        }
        return;
    }

    /* s.81: on VT369, $4140-$41FF are the sound CPU's and other registers
     * (Table Soccer VT369 writes $4144/$4148/$414C/$4165/$4189 at boot); they
     * landed in the palette here. */
    if (vt_console == 0x0A) {
        extern void vt369_snd_ctl(u32 val);
        if (addr_lo == 0x62) vt369_snd_ctl(val);      /* s.84: sound CPU on/off */
        else if (addr_lo == 0x2D && val == 0) vt_dma_lo = 0;   /* s.86: as the reference */
        else if (addr_lo >= 0x40 && addr_lo < 0x60) { /* s.84: GPIO mask / latch */
            const u32 port = (addr_lo >> 3) & 3, r = addr_lo & 7;
            if (r == 0) vt369_gpio_mask[port] = val;
            else if (r == 2 || r == 3) vt369_gpio_latch[port] = val;
        }
        return;
    }

    if (addr_lo >= 0x40 && addr_lo < 0x80) {
        vt_palette_write(addr_lo - 0x40, val);
        return;
    }

    if (addr_lo >= 0x80) {
        vt_oam_ext_write(addr_lo - 0x80, val);
        return;
    }
}

/* ---------------------------------------------------------------------------
 * s.95: savestates.  What a VT cart's machine holds beyond the NES blocks of
 * a savestate (savestate2.c): the VT registers and the shadows the write
 * handlers keep of them, the palette RAM, VT369's registers, palette, OAM and
 * sound CPU RAM.  vt_state_io copies it into or out of the "VTST" block,
 * vt_state_apply rebuilds what is derived from it.  The caches (tiles, sprite
 * and split slots, the GBA palette) are not saved: loadcart has just reset
 * them, or they are invalidated here, and they rebuild themselves.
 * ------------------------------------------------------------------------- */
#include "vt_state.h"
EWRAM_BSS static u8 vt_state_x3;      /* CPU x3 to set: vt_cpu_x3 tracks the patches */

u8 *vt_regs_state_io(u8 *p, int save)
{
    if (save) vt_state_x3 = vt_cpu_x3;
    VT_SV(p, save, vt);
    VT_SV(p, save, vt_chr_reg);
    VT_SV(p, save, vt_chr_reg_2018);
    VT_SV(p, save, vt_chr_reg_201A);
    VT_SV(p, save, vt_chr_outer_4100);
    VT_SV(p, save, vt_mirror_value);
    VT_SV(p, save, vt_dma_settings);
    VT_SV(p, save, vt_dma_lo);
    VT_SV(p, save, vt_timer_render_seen);
    VT_SV(p, save, vt_timer_armed);
    VT_SV(p, save, vt_w41_fast);
    VT_SV(p, save, vt_timer_last_fire);
    VT_SV(p, save, vt_mmc3_cmd);
    VT_SV(p, save, vt369_gpio_mask);
    VT_SV(p, save, vt369_gpio_latch);
    VT_SV(p, save, vt_alu14);
    VT_SV(p, save, vt_alu56);
    VT_SV(p, save, vt_alu67);
    VT_SV(p, save, vt_alu_rd);
    VT_SV(p, save, vt_state_x3);
    VT_SV(p, save, tk);
    VT_SV(p, save, vt_tk_4017);
    VT_SV(p, save, vt_tk_data);
    return p;
}

u32 vt_state_io(u8 *p, int save)
{
    u8 *const p0 = p;
    u32 magic = VT_STATE_MAGIC, size = 0;
    if (!vt_active) return 0;
    if (!save) {
        memcpy(&magic, p, 4); memcpy(&size, p + 4, 4);
        if (magic != VT_STATE_MAGIC || size < 8 || size > VT_STATE_MAX) return 0;
    }
    p += 8;
    p = vt_regs_state_io(p, save);
    p = ppu_vt_state_io(p, save);
    p = vt369_state_io(p, save);
    p = vt369_snd_state_io(p, save);
    size = (u32)(p - p0);
    if (save) { magic = VT_STATE_MAGIC; memcpy(p0, &magic, 4); memcpy(p0 + 4, &size, 4); }
    return size;
}

/* After loadcart (power-on VT state) and the NES blocks, with the VT block's
 * variables back in place: rebuild the derived state in dependency order.
 * The PRG memory map itself came back with the MAPR block (bank6-bankE,
 * rebankswitch); recomputing vt_prg_banks only re-marks the same banks. */
void vt_state_apply(void)
{
    vt_prg_invalidate();
    vt_recompute_prg_banks();
    vt_rebuild_optable();                  /* opcode encryption, from vt */
    vt_cpu_x3_set(vt_state_x3);
    vt369_state_apply();                   /* enhanced mode before the BG mode below */
    ppu_vt_state_apply();
    vt_chr_sync_from_prg();
    vt369_snd_state_apply();
}

u8 vt_reg_read(u8 addr_lo)
{
    if (addr_lo < 0x20) {
        // $4119 read = RS232 Flags (NESdev "VT02+ Registers").  Only two of
        // its bits describe the console rather than the serial port:
        //   bit 3 XPORN   (0 = NTSC, 1 = PAL)
        //   bit 4 XF5OR6  (0 = 60 Hz, 1 = 50 Hz)
        // Lonely Island's NMI palette task ($E0B1) reads this and tests
        // AND #$18 -- i.e. "am I on a PAL/50Hz machine?" -- to pick which of
        // two palette-upload routines to run.  The routines differ in where
        // the 128-byte DMA lands: $3F00 (both bits set) or $3F01 (clear).
        // Returning 0 here sent every entry one slot late, so backgrounds
        // sampled colours meant for other pixel values -- the grass came out
        // pastel mint instead of green, and the whole overworld looked
        // "glitched".  The board these carts ship on is a PAL/50Hz VT03
        // (which is also why the reference capture matches the $3F00 upload),
        // so report that.  $E0B1 is the ONLY reader of $4119 in this ROM, so
        // nothing else is affected.
        // s.93: CORRECTED.  The cart is NTSC (its NES 2.0 header says so); on
        // an NTSC VT03 the DMA really lands one entry early, which is what the
        // $3F01 routine compensates for.  vt_4119 now follows the header and
        // the DMA paths model the early landing (vt_pal_dma_shift).
        if (addr_lo == 0x19) return vt_4119;
        if (addr_lo == VT_REG_TIMER_CTRL) { // 0x03
            u8 status = vt.timer_ctrl & 0x7F; 
            if (vt.want_timer_irq) status |= 0x02;
            return status;
        }
        if (addr_lo >= (u8)(VT_ALU_BASE - VT_REG_BASE + VT_ALU_RESULT_0) &&
            addr_lo <  (u8)(VT_ALU_BASE - VT_REG_BASE + VT_ALU_RESULT_0 + 4)) {
            u8 byte_idx = addr_lo - (u8)(VT_ALU_BASE - VT_REG_BASE + VT_ALU_RESULT_0);
            return (u8)(vt.alu_result >> (byte_idx * 8));
        }
        return vt.reg[addr_lo];
    }

    if (addr_lo >= 0x20 && addr_lo < 0x30) {
        u8 ch_idx = (addr_lo - 0x20) >> 3;
        return vt.adpcm[ch_idx].playing ? 0x01 : 0x00;
    }

    return 0xFF;
}

void vt_adpcm_tick(s16 *buf, int samples)
{
    for (int s = 0; s < samples; s++) {
        s32 mixed = 0;
        for (int c = 0; c < 2; c++) {
            VTAdpcmChan *ch = &vt.adpcm[c];
            if (!ch->playing) continue;
            s16 sample = _adpcm_advance(ch);
            mixed += ((s32)sample * (s32)ch->volume) >> 7;
        }
        if (mixed >  32767) mixed =  32767;
        if (mixed < -32768) mixed = -32768;
        buf[s] = (s16)((s32)buf[s] + mixed);
    }
}

#if VT_ADPCM_SOUND
// Called from ARM-mode sound.s via bl_long -- must be compiled in ARM mode.
__attribute__((target("arm")))
void vt_adpcm_mix_gba(void)
{
    /* guide s.84: while the VT369 sound CPU runs, DirectSound B is its */
    { extern u8 vt369_snd_on; extern void vt369_snd_fill_stacked(void);
      if (vt369_snd_on) {
          /* the idle-DMC path just stopped timer 0 (the sample clock):
           * restart it before anything else (vt369_snd.c, vt369_snd_timer) */
          volatile u16 *tm0cnt_h = (volatile u16 *)0x04000102;
          if (!(*tm0cnt_h & 0x80)) *tm0cnt_h = 0x80;
          /* s.90: rendering 128 samples takes ~55 scanlines.  Inside a vblank
           * handler (it re-enables IME before its HBlank DMA set-up) the
           * render waits for the end of that handler (vt_16c_palette_fixup);
           * run here it pushed the set-up into the next picture, whose table
           * then started a few lines late: Sky Fighter's black line at the
           * nametable seam.  Elsewhere the vblank IRQ may now nest in the
           * render: timer1interrupt masks it, and a render running at the
           * start of vblank held the whole handler back the same way. */
          extern u8 _inside_gba_vblank, vt369_fill_pending;
          if (_inside_gba_vblank) { vt369_fill_pending = 1; return; }
          vt369_fill_pending = 0;
          *(volatile u16 *)0x04000200 |= 1;                 /* IE: vblank */
          vt369_snd_fill_stacked();
          return;
      } }
    // PCMWAV is a fixed GBA address in palette RAM area (see equates.h)
    s8 * const buf  = (s8*)0x05000280;
    const int  SIZE = 128;   // PCMWAVSIZE from equates.h

    /* s.79: a second copy of the VT timer used to live here -- it counted
     * 114 CPU cycles per call against a period measured in SCANLINES, so
     * whenever NES DMC was playing (this runs from the DMC refill interrupt)
     * and a game had its timer IRQ enabled, it raised IRQ_MAPPER on every
     * refill.  The real timer is the timeout-scheduled one in sound.s
     * (vt_timer_handler); this copy is gone. */

    for (int s = 0; s < SIZE; s++) {
        s32 mixed = 0;

        for (int c = 0; c < 2; c++) {
            VTAdpcmChan *ch = &vt.adpcm[c];
            if (!ch->playing) continue;

            s16 sample = _adpcm_advance(ch);

            // Scale 16-bit signed -> 8-bit signed range, apply volume.
            s32 v = ((s32)sample * (s32)ch->volume) >> 14;
            mixed += v;
        }

        // Clamp to [-128, 127] and add to existing NES APU output
        if (mixed >  127) mixed =  127;
        if (mixed < -128) mixed = -128;
        s32 sum = (s32)buf[s] + mixed;
        if (sum >  127) sum =  127;
        if (sum < -128) sum = -128;
        buf[s] = (s8)sum;
    }
}
#endif // VT_ADPCM_SOUND