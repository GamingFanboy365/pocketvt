# PocketVT -- handoff for Claude Code

PocketVT is a fork of PocketNES (GBA NES emulator) extended to run VT02/VT03/VT09
"OneBus" famiclone ROMs (NES 2.0 mapper 256 and friends).
**Read MAINTAINERS_GUIDE.md sections 60-73 before touching the PPU**: they record
what is proven, what was disproved, and why. Sections are numbered; newest last.

## Working agreement
- Do not ask to test or debug. Verify in-sandbox, ship complete trees.
- Honest tone: say what is unverified; correct earlier claims explicitly.
- Every session: ship playable .gba files plus the source tree.

## Build
```
LIBGBA=/path/to/libgba bash build_pvt.sh   # -> ../pvt_build/pocketvt.gba (core only)
EXTRA_CFLAGS=-DFOO BUILD=/some/dir bash build_pvt.sh   # variant build
tools/restage.sh [builddir]            # ALWAYS, right after build_pvt.sh
python3 builder.py rom1.nes [rom2.nes ...]   # run IN the build dir -> play_me.gba
sudo docker run --rm -v "$PWD":/src -w /src devkitpro/devkitarm make  # devkitARM build -> ./pocketvt.gba
```
Toolchain: gcc-arm-none-eabi, libnewlib-arm-none-eabi, libgba headers
(git clone https://github.com/devkitPro/libgba). Harnesses use libmgba (`libmgba-dev`).
**Docker `make` is incremental and does not rebuild .s files when config.h
changes** (no asm header deps): `sudo rm -rf build` first after touching any
define (guide s.79g).
The repo-root pocketvt.elf / pocketvt.gba are committed and come from the Docker
build; CI (.github/workflows/build.yml) rebuilds and commits them on every PR, so
after pushing, pull before committing again. The Docker build uses a different GCC than build_pvt.sh: its core is NOT
byte-comparable with a build_pvt.sh core. Compare within one path only.
`EXTRA_CFLAGS` reaches the assembler too (`.s` files use `#if`).

## Reference emulator: furb_cli + compare_furb.py (USE THIS instead of asking for screenshots)
Furbtendulator (the reference) builds as a headless Linux CLI from the gitignored
source in reference/Furbtendulator-main (tools/furb_cli/README.md):
```
apt install g++-multilib libmgba-dev; pip install numpy pillow
python3 tools/furb_cli/build.py                  # -> tools/furb_cli/build/furb_cli
python3 tools/compare_furb.py testroms/Scramble.nes --at 300,700 --input "320-325:Start" \
        [--core ../pvt_build/pocketvt.gba]        # -> furbcmp/cmp_t*.png + report.json
```
Same ROM, same input, keyed to NES frames on both sides (PocketVT's `frametotal`),
so slow carts stay aligned. `struct` = palette-independent picture match; the
mismatch lines list disagreeing colour pairs (black<->colour = positional,
colour<->colour = palette). First results: Time Pilot 100%, Scramble title 99.97% / gameplay
99.0% (residue = the 1-px terrain edge, +-1 row; decimation or a real 1-row
offset, undecided), Push the Ball 97.5%, Add 'em Up 81.8% with the top strip
flagged (open item 1; 99.2-99.98% since s.73, and its play session's 85% was
the input timing below, s.105).
Input timing (s.105): PocketVT reads the GBA keys on the pre-render line, so
compare_furb runs furb_cli with `--input-latch prerender` (rebuild furb_cli
with build.py; an older binary only gets a warning and line 241), and pvt_run
re-keys whenever frametotal moves. A pad read in vblank otherwise lands one
frame apart (Add 'em Up's board, Sky Fighter's game). furb_cli dumps a frame
at line 240, gbaplay FTDUMP at the pre-render line: PocketVT's dump n+1 is
Furbtendulator's frame n plus its NMI.
furb_cli alone dumps PPM + raw palette indices + $2000/$4100 registers + palette
RAM + CPU RAM per frame. Games can diverge over long runs; compare early frames.
It also does what the GUI does (s.76): FDS/NSF/VS, any setting (--set/--config),
any controller (--device, p1..p4:, key:, mouse:, trigger), WAV/AVI, savestates,
movies, cheats, DIP, --trace. `python3 tools/furb_cli/selftest.py` checks them.

## THE TRAP THAT HAS BITTEN SIX TIMES
`build_pvt.sh` **rm -rf's the build directory**, deleting builder.py, every .nes
and every harness binary. Afterwards builder.py silently reports
"Successfully compiled 0 game(s)" and every test runs a bare ~105 KB core --
which looks exactly like a catastrophic regression. **Run `tools/restage.sh`
after every build** (it copies builder.py, testroms/*.nes and every .nes in
`$PVT_ROMS`; `$PVT_HARNESS` = dir of harness .c files to rebuild), and check that
a play ROM is larger than the ~107 KB core. builder.py now exits non-zero when
it injected 0 games.

## Regression procedure (do this for ANY change)
**Run `python3 tools/regress/regress.py` before every push** (s.98,
tools/regress/README.md). It builds the old core (origin/main) and the new one
(your working tree) on build_pvt.sh AND the devkitARM image, plays all 33 test
carts on both and writes `regress_out/<time>/report.md`: PASS/WARN/FAIL per
cart and toolchain, exit 1 on any FAIL. ~10 min with cached cores;
`--quick` (8 carts, build_pvt, no reference) for iteration, `--carts A,B`,
`--old <ref>`. A FAIL blocks the push; every WARN gets a sentence in the guide
section of the change. Paste the report's table into the PR.
- **ROMs**: never in git (CI fails on one). The user keeps them as ONE file,
  `pocketvt_testroms.zip` (30 carts when last uploaded, s.103; the zip sent
  back in s.103 adds Tent, 31, and s.104's both World Wide Top Scorers, 33; a cart that arrives as a single upload goes
  into it, and the updated zip goes back to the user): ask for that single
  upload; the runner finds the
  carts by md5 in testroms/, ~/.claude/uploads or `--bundle` and stages them.
  tools/regress/carts.json is the manifest (md5s, benign RAM bytes, drift).
- What it checks: state (NES RAM + picture at 15 NES frames, input keyed to NES
  frames, -DVT369_SND_OFF on VT369 unless carts.json says state_sound (Battle
  Field shows a black screen without the sound HLE, s.101); a RAM difference is re-run with
  -DVT_NO_SPEEDHACK; dead stack below an equal SP is benign), ref (compare_furb
  struct at the guide's frames, must not drop; a drop of more than 0.5 at one
  frame is scored again over NES t-8..t+8 and is a WARN when the means agree,
  s.99e), flicker (GBA frames unlike both neighbours, which agree, counted
  over the state session by gbaplay FLICKFT: more than the old core is a WARN,
  five more a FAIL; on VT369 carts the speed session counts them with sound
  on too, 5 more WARN, 20 FAIL; s.100), speed (50 s, sound on).
- CI (`checks` job in build.yml) runs what needs no ROM: no ROMs in git, no
  fixed EWRAM/IWRAM addresses in code (tools/ci/lint_ram_addresses.py), the
  .bss budget assert, the VT369 sound host test, the smoke ROMs
  (tools/ci/smoke: CPU instructions + VT PRG banking vs Furbtendulator's RAM, a
  2bpp picture vs its blessed hash) on both toolchains, every diagnostic
  define building. A ppu smoke FAIL means the picture changed: look at the PNG,
  re-bless (`smoke.py --bless --furb ...`) only if intended.
- By hand, when the runner cannot answer: compare_furb `exact5` for colours
  (5-bit space, s.79h); NMIs per 60 frames at `nmi_count` (read from the ELF);
  probes in tools/probes (pacetrace for frame-end timing, s.98).

## Diagnostic habits that paid off
- Read symbols fresh after every link (`arm-none-eabi-nm pocketvt.elf`); never
  hardcode addresses -- they move.
- Measure before theorising. Most dead ends here came from reasoning off
  end-of-frame snapshots. Instrument the pipeline stage by stage (see s.72).
- `-DVALUE_SENTINEL` build: BG pixels encode their palette slot (s.58).
- Tile-partition matching against a reference identifies which ROM tile a
  screen cell uses independently of palette (s.68).
- `-DFORCE_BK_REPAIR`: if a BKEXTEN screen looks scrambled, a clean result
  here means a cache stomp, not a decode fault (s.69). `-DBK_STOMP_PROBE`
  counts slot pages that differ from a fresh assembly (vt_bk_probe), then
  ftwatch the first address for the writer (s.85b).
- tools/probes/: one-question mGBA harnesses (speed, frame hashes, VRAM/RAM
  dumps, live PC/lastbank, single-step watchpoints, stack depth). README there.
  gbaplay drives the L+R menu (GBA-frame keys), carries SRAM across runs and
  dumps state at exact NES frames: the savestate replay test (s.95).
- Speed A/B on a VT369 cart: key the input to NES frames (gbaplay KEYSN,
  cycprof KEYSPROF) and check correctness on -DVT369_SND_OFF builds, whose
  NES RAM and pictures must match byte for byte; with sound on the HLE runs
  on GBA time and the game state drifts (s.96a). cycprof's OPT/LB line says
  where the 6502 fetches its code from (VRAM 1 cycle a byte, cart ROM 4).
  cycprof charged each step to the instruction before it until s.96: older
  per-function numbers put a function's entry on the code ahead of it.
- Diagnostic hooks used this project: DMA_LOG (mapVT.s video DMA), TLOG /
  NMIDBG style counters; s.87 adds -DVT_NO_SPEEDHACK, -DVT_DIAG_NOVSYNC
  (frame end never waits) and -DVT_TIMER_LOG (VT timer expiry/re-arm ring);
  s.97 adds -DVT_NO_JMPSKIP (no "jmp *" skip in either JMP wrapper);
  s.102 adds -DVT_NO_B4 (no vt_branch4_generic skip of unheld *-4 loops).
  The idle-loop finder samples the 6502 on GBA time, so a cart that installs
  hacks during a race (VG Pocket's game launch) can differ in NES RAM between
  two correct cores: confirm with -DVT_NO_SPEEDHACK builds (s.97e). Always build them into a SEPARATE build dir and
  verify the shipping tree is clean afterwards.

## Current state (after s.107)
s.107 (Football Training VT03 54.2 -> 58.5, VT369 52.4 -> 57.8, Top Scorer
VT03 56.9 -> 58.2 NES fps): a sprite bank switch copies and dirties only the
changed 1K pages while vt_render_run owns the tile writes (vt_render_owns),
the rebuild sends only rebuilt pages (vt_chr4_copy_pages), equal-source pages
are copied, vt_build_16color_palette is skipped when its inputs and the GBA
palette entries it wrote (vt_pal_out) are unchanged (vt_pal_unchanged),
8-bit-bus 4bpp pages and band map rows decode by bit-matrix merges
(vt_c2p_page8/cells8), vt_bm_frame reuses an unchanged line scan
(vt_bm_same_copy) and tests quiet rows in one ARM pass (vt_bm_busy_rows), and
mapper 419's pad strobes skip the TK-8007 handler. Any 2bpp render into a
lent split slot 2 sets vt_split_stomp2 and vt_split_repair rebuilds the slot
(the probes miss partial-page renders: Table Soccer VT03's title garbage in
the merge, s.107e). EWRAM +2180 bytes. Star Ally VT03 has ref_drift_from 1000
(its NES 1000 animation-phase swing, accepted by the user).
s.105 (no emulator change): Add 'em Up's 85% and Sky Fighter's 41.86% in the
play reference were Start presses read in vblank landing one frame apart on
the two emulators (input latch, see Reference emulator); with the pre-render
latch both follow Furbtendulator's RAM to NES 1400 (99.59% / 96.5%).
See MAINTAINERS_GUIDE.md s.106 (Math Genius 256K 48.6 -> 60 NES fps: its
NMI copies 896 bytes ROM -> RAM a frame with LDA ($zs),Y / STA ($zd),Y / INY
/ [CPY #n] / BNE|BCC; on VT carts STA ($nn),Y is vto_sta (overlay) /
vt_sta_iiy (ROM), and vt_cpy_c (vt_cpyloop.c) runs such a loop natively,
turn by exact cycle cost, only the turns that fit in the timeslice, leaving
the rest to the interpreter at the LDA; loops with <= 16 turns left stay
interpreted; -DVT_NO_CPYLOOP turns it off. A linker veneer
(__vt_bk_slot_get_veneer) sat inside the overlay window and a longer blob
hung the BKEXTEN carts: vt_bk_slot_get is long_call, check_globals.py
refuses a veneer there, the blob fills the build_pvt window exactly),
s.104 (World Wide Top Scorer, VT03 419.0 and VT369
256.13, reported with a garbled goalkeeper and texts: 4bpp sprites took the
bottom CHR bank band's banks. vt_bands_frame_end snapshots the frame's bands
(vt_sb_*, published with the PIX16EN lines); a sprite whose band reads a page
from another bank than the primary's gets a virtual page 8-23
(spr_cache_map 128-255), and update_sprites XORs vt_spr_vpage[row*8+page]
into the bankbuffer byte on the redirect path (0 = unchanged). PIX16EN
sprites use plain16's 4KB pair slots (eight with bands, vt_spr_wide); plain
SP16EN sprites ($2010 = $86) go through vt_spr_plain4 (2KB slots by page and
bank, vt_chr4_assemble_page_vram) only when some band differs; its build is
kept while the bands, primary banks, $2000 and the sprites' (row, page) set
stay the same (vt_p4c, vt_p4dm; any other sprite path or a state load clears
it), and vt_render_run stays on under it (vt_spr_p4_live: its slots are the
low 16KB of OBJ VRAM). Band tables are kept while the bands are unchanged
(vt_sb_seq/vt_sb_derive). Top Scorer VT03 56.9-57.0 fps, ~0.3 under main
(the OAM scan in keeper play); s.104e: band map mode shows a map row split by a bank switch with each band's tiles, through two spare rows a frame), s.103 (Tent, VT369 256.13, reported as "no button
starts the game" and slow: it waits for vblank in LDA $2000 / BPL with NMI
off, and a OneBus PPU reads $2000 as $2002 (Furbtendulator
PPU_OneBus::IntRead; $3000 too on non-VT369, $2008+ stays open bus):
vt_ppu_r2000 in PPU_read_tbl[0] from mapVTinit, empty_PPU_R back on every cart
load, and on VT369 vt369_ppu_R_reg sends $2000 to vt369_stat_R. vt369_stat_R
also ends the slice for LDA/BIT $2000-$3FFF / BPL *-5 taken (boot 13 -> 30
NES fps). B holds a BNE of any length beside A's (_D0y byte 16, `cmnne
r0,#255`, 255 = none), looks again while its loop is unused 8+ frames and not
a find_idle_loop find (slot 3, vt_hb_retarget), and its searches pass a loop
that starts after the pc to find_poll_loop/find_idle_loop (vt_hb_find): the
level start 41/29 -> 49/59 fps; Sky Fighter's worst second 26 -> 38. The BPL
rule gives Math Genius 512K two more NMIs in its boot than main, a frame
counter 1 behind Furbtendulator's instead of 3: its state FAIL in s.103's
regression run is that offset), s.102 (Math Genius, a 256K and a 512K VT369 cart
reported not working: the 256K draws its keypad, rows 22-29, from a second BG
pattern base that a timer IRQ at line 175 sets ($2020 = $04): the enhanced
renderer records base changes by line (vt369_base_mark, from vt_band_hook and
vt_band_mark) and the frame end gives each map row its band's base
(vt369_frame_rows; tile ids 1024+ are base slot 1). The 512K's main loop was
missed by find_idle_loop (an inner scan loop entered afresh by fall-through:
is_turn returns -1, the head is skipped); slot B may share A's raw opcode at
an equal branch length, keeps a costly find_idle_loop find when A moves on,
and a Bxx *-4 over a zero-page read that no slot holds skips whole turns
(vt_branch4_generic, speedhack_asm.s)), s.101 (Battle Field, VT369 256.13, reported with
broken sprites: with $201E bit 0 clear, enhanced sprites take their patterns
from the $2016 bank, or the $2012 bank for the right table, not from
$2022/$2023; vt369_sbase in ppu_vt369.c),
s.100 (Football Training's reported flicker: after
a sprite bank switch the 4bpp CHR rebuild ran ~370 lines before the vblank's
HBlank DMA set-up, so one frame in ten went out unscaled; it runs after the
set-up now, and a nested vblank leaves inside_gba_vblank at 1. With SP16EN,
vt_render_run puts 4bpp tiles where PocketNES's 2bpp renderer would have
written BG and OBJ tiles in the main thread, which showed as a garbled goal
net and a grey player for 1-3 frames; regress.py counts flicker frames),
s.99 (four CUBE Tech carts reported faulty, Football
Training VT03/VT369, Let's Count, Speed Type: band map mode gives every BG map
row its own 32 tiles when a frame has more bank bands than the 3 split slots
(vt_bm_*, ppu_vt.c); the VT timer's rephase counts from the exact write to
the next clock + N, and a VT369 with $411C bit 7/5 clocks 289 dots after
PocketNES's MMC3 point (vt_timer_clk0, sound.s), which also ends Funny Coins'
one-line streaks; PIX16 sprites 4 px left of where they were and PIX16EN
taken per NES line (vt_spr_line_mode); the idle-loop finder's back-off per
slot and an immediate search when a hack goes stale; gbaplay dumps every
NES-frame arrival; regress.py scores a one-frame ref drop over a window;
s.99g: Football Training 36 -> 51-52 fps and Let's Count 60, by a video DMA
into the nametables straight to NT RAM in band map mode (vt_bm_dma_4014), the
4bpp CHR rebuilt only for pages whose source changed (vt_chr4_stale) and
cart ROM read a word at a time),
s.98 (tools/regress runs every test cart against
the old core in one command, and CI's `checks` job runs the ROM-free checks:
smoke ROMs, RAM-address lint, .bss assert, diagnostic builds; find_idle_loop
starts from the 6502's real flags, ending Funny Coins' stuck 15 fps; the VT369
nametable DMA goes by the word; a second idle-loop hack slot (slot 2, "B")
holds another branch or JMP loop beside the main hack, so Sky Fighter holds
60 through its slow stretch; an empty sprite-0 slot no longer takes slot 0's
hack out on VT carts), s.97 (five carts checked against s.96 on both
toolchains: the VT JMP wrapper runs from the IWRAM overlay (vto_jmp) and a JMP
speed hack passes other JMPs to vt_jmp_norm; nmi_handler's debug counter is
the symbol nmi_count, no longer a fixed address inside CHR_DECODE; the 2bpp
renderer marks the BG pages it writes (vt_bg2_stomp) and the 4bpp copy puts
them back in the same vblank, which also ends Table Soccer VT369's stale
"BRA" tile; every test cart checked, s.97e-g), s.96 (Jumper 53.6 -> 59.5 fps: its code moved into
the VRAM PRG copy, "jmp *" loops skipped exactly, spriteinit from tables, an
IWRAM overlay over dead mapper code for the opcode-table toggle, the VT369
sound decode and the frame-end patch; op_table copied back at every cart
load; nested sound fills queued; the IRQ stack at 0x03007F00), s.95 (EZ-Flash Omega: doReset restores WAITCNT 0
before the flash-cart reset; savestates: buffers inside the heap, a VT-safe
redecompress, the VTST block of VT machine state; the menu font on 8bpp
VT369 pictures; the label "PocketVT 1.0"), s.94 (the UMC UM6578, NES 2.0 mapper 405, internal
251: Star Ally UM6578 runs through src/um6578.c + src/Mappers/mapUM.s with its
own BG tile cache, per-line scroll segments and Furbtendulator's UM colours;
mapper 405 was never a VT variant), s.93 (Soccer 2009: $A000 mirroring applied at once;
$4119 from the header's region with the NTSC VT03 palette-DMA offset; COLCOMP
with SPEXTEN sprites; eight 2 KB extension sprite slots; VT03 COLCOMP colours
are Furbtendulator's, tools/gen_vt03_lut.py; compare_furb struct keyed in
5-bit RGB; MMC3 bank fast path and scrub chunk signatures), s.92 (find_idle_loop: a 6502 simulator speed-hacks
idle loops that JSR and read the pads -- Aero/Hex titles 60; the VT369 has no
DMC, so $4010/$4015 bit 4 are filtered once $2010/$201E is set -- Funny
Coins' IRQ storm; update_sprites' OAM writes redirected while VT369 enhanced
mode is on -- Zuma's top row at the slow timing), s.91 (flash carts: WAITCNT is set by a start-up
read test, vt_waitcnt_probe, not blindly; SELECT at power-on keeps the slow
timing; SRAM_V marker), s.90 (Sky Fighter's black line: the VT369 sound
refill delayed the vblank HBlank DMA set-up; the render now waits for the end
of a vblank handler), s.89 (VT369 slowdown and flicker: the GBA OBJ line
budget, reference-counted sprite slots, palette and nametable dirty marks,
the writeBG hook, nametable DMA, $4107/$4108 and the divider in vt_w4_bank,
the poll-loop finder's back-up), s.88 (Jumper and Sky Fighter: VT369 CPU x3 by
patching the op-cost immediates, $2007 CHR reads, VT369 sprite-0 hit, NES
OAM layout and 8bpp sprites, the Cross River tile rule, BG tiles shared by
content, $4169 toggles without a table rebuild, poll-loop speed hacks), s.87 (frame pacing with vblank credits; VRAM fast
path for $4107/$4108 and the multiplier; Star Ally's vblank-overrun glitches;
VT timer reload), s.86 (Zuma: VT369 DMA low byte $4024, 16-row
sprites from $2000 bit 5; speed hacks under every opcode encryption), s.85 (VT369 start-up stall; Jewel Master VT03 sprites
and BKEXTEN slot checksums), s.84 (VT369 sound CPU HLE; corrects s.83), s.83 (bank switching), s.82 (VT369 enhanced picture, $3000 nametable window),
s.81 (VT369 $6000 ROM, 15-bit palette), s.80 (VT369 CPU side), s.79 (Table Soccer, VG colours, real BIOS, wait
states, sound) and s.77-78 (raster-split slots, speed).
- Working: Star Ally, Lonely Island, Scramble, Lucky Lawn Mower VT09, VG Pocket
  (all 50; colours now Furbtendulator's), Push the Ball, Time Pilot, Add 'em Up,
  Aero Gyrodine, Hex City X, Table Soccer VT03 (mapper 419; menus 97.8%, match 99.7%),
  Jewel Master VT03 (256.15, BKEXTEN + 16-colour sprites; title 99.9%),
  Table Soccer VT369 (non-enhanced renderer; select screen 99.2%),
  Lucky Lawn Mower VT369 (99.7%), Jewel Master (99.9%) and Fire Fighter VT369
  (96%; game-state drift) through the enhanced renderer, src/ppu_vt369.c.
  Zuma (VT369, 256.13; title 99.6%, gameplay 98% -- its ball colours are
  random, like Jewel Master's jewels), Jumper (VT369 SMB hack, 99.9%; 59.5
  fps mean, 54 at a level reload, s.96), Sky Fighter (VT369, gameplay 96-98%, 60 fps), Funny Coins (VT369,
  title 100%, board 99.3-99.4%, 57-58 fps mean) and Soccer 2009 (VT03 with a 256K CHR ROM, 256.0;
  menus 99.5%, matches 97-99% with exact colours), Star Ally UM6578 (UM6578,
  405; title 100%, gameplay 98-99% where the game state has not drifted,
  54-61 fps). s.99: Football Training VT03 (419, 98.4-99.6%, 54 fps since
  s.100; 58.5 since s.107), Football Training VT369 (99.3-99.7%, 52 fps; 57.8
  since s.107), Let's Count (98.4-99.4%, 60
  fps) and Speed Type (99.3-99.9%, 59.3 fps), all 256.13 VT369 but the first,
  all through band map mode. s.101: Battle Field (VT369 256.13, enhanced
  8bpp; 99.1-99.99%, 60 fps). s.102: Math Genius 256K (VT369 256.13, two
  BG bases a frame; 100% at every reference frame, 48.7 fps; 60 since s.106) and 512K
  (98.9-100%, 57.7 fps). s.103: Tent (VT369 256.13; A starts a level, as on
  Furbtendulator; title 100%, play 99.9%; 60 fps but ~1 s at 49 when a level
  starts). s.104: World Wide Top Scorer VT03 (419.0; gameplay 97.4-99.0%,
  was 95.3-96.2) and VT369 (256.13, non-enhanced; 96.3-98.0%, was
  93.8-96.8; its sound-off build shows a black screen, state_sound).
- CPU x3 ($411C bit 7, every VT369 test cart sets it): vt_cpu_x3_set
  rewrites every `cyc`-recorded cost immediate in RAM (section vt_cycpatch,
  6502mac.h) between 3 and 1 dots a cycle. New cycle charges in RAM code
  MUST use the `cyc` macro or `fetch`; ROM handlers keep 3 dots (VT extra
  opcodes), NMI entry and OAM DMA read vt_cpu_x3.
- VT369 sound CPU: high-level, src/vt369_snd.c (programs $40AE and $0293 are
  exercised; host test tools/probes/vt369snd_test.c must report 0 failing).
  Starts are rising edges; the per-sample loops are ARM in IWRAM (the space
  apack.s gave up). DirectSound B while it runs: two DMA buffers, timer 0
  restarted in vt_adpcm_mix_gba. Misc ROM at $1000, GPIO $4140-$415F.
  furb_cli dumps sound RAM as `.snd`; `-DVT369_SND_OFF` turns the HLE off.
- VT369 enhanced mode ($201E != 0) owns BG VRAM, the tilemap, the GBA palette
  and OAM (vt369_enh); PocketNES's BG writers are off via vt_bkexten_live.
  8bpp BG tiles may use 0x06008000+ after vt_prg_evict (s.77a). Pattern
  bases follow $201E bit 0: set, $2020/$2021 (BG) and $2022/$2023 (sprites);
  clear, the $2012/$2016 banks shifted by $201C (vt369_bg_base; for sprites
  vt369_sbase, right table by $2000 bit 3 or, in NES 8x16 mode, by each
  tile's bit 0, s.101; the 8x16 case is untested). s.102: two BG bases a
  frame: base changes are recorded by NES line (vt369_base_mark, called from
  vt_band_hook for $2020/$2021 and from vt_band_mark for $2012-$2017),
  vt369_frame_rows (NES line 242) votes each map row onto the base of the
  band its lines were in (scrollbuff/bg0cntbuff runs, as band map mode), and
  the cache keys tiles by id: 0-1023 base slot 0 (the top band's, content-
  shared through vt369_canon), 1024-2047 base slot 1 (no sharing). One-base
  frames read the base live at the vblank as before; vt369_rows1 = 0 skips
  the row table. A third base in a frame is drawn with the top band's.
- vt_palette_ram holds FULL bytes (VT369 colours are 15-bit); VT03/VT09
  readers must mask & 0x3F. On VT369 vt_reg_write ignores $4140-$41FF.
- $4119 reads vt_4119 (loadcart.c): $00 NTSC, $18 PAL/Dendy from NES 2.0 byte
  12, $00 on VT32/VT369, $18 with no console type. An NTSC VT03 lands a video
  DMA's palette bytes one entry early (vt_pal_dma_shift; games DMA to $3F01).
  That case has its own copy of the DMA loop: per-byte work added to the
  shared loop exposed the stale tile cache on Table Soccer VT369 (s.93).
- VT03 COLCOMP colours: src/vt03_palette_lut.h is generated by
  tools/gen_vt03_lut.py (Furbtendulator's NTSC model, VT03Palette=0; --check
  against furb_cli --dump-palette). The 64 standard colours are the s.57 DACs.
- Raster-split slots: 3 (block 2, block 3, and the primary's unused pattern
  half when free), tallest bands first, 4bpp and 2bpp, MMC3 CHR writes mark
  bands too. `-DVT_SPLIT_SLOTS=0` turns them off (and band map mode).
- Band map mode (s.99a): more bank sets in a frame than the slots hold ->
  char base 2 for every line, blocks 2-3 = 32 row buffers of 32 tiles, each map
  row on screen (blocks 12/13) owns one, decoded with its band's banks (a vote
  over the frame's scrollbuff/bg0cntbuff lines); per-cell redecode from a
  row snapshot; back to the slots after 60 calm frames (VT_BM_CALM).
  s.104e: a run of lines whose band lost its map row's vote shows a spare
  row (30/31 of the block, decoded from the same names with its banks) by
  its BG0VOFS; the retargeted scrollbuff lines (vt_bm_rt_*) are put back
  before vt_bm_frame scans that buffer again and on vt_bm_leave.
  vt_bm_live is the byte after vt_bkexten_live (vt_bg_owner[2]); ppu.s's two
  map writers read both with one ldrh. `-DVT_BM_LOG` logs the decisions.
  A video DMA into the nametables goes straight to NT RAM while it is live
  (vt_bm_dma_4014, ppu_vt369.c, called from mapVT.s's $4014 path; s.99g).
- 4bpp primary CHR (s.99g): vt_chr4_assemble(pages) re-decodes only the pages
  vt_chr4_stale() names (bank byte offset, CHR base, mask, $2010 bit 6 against
  the last build); anything else that changes how a page decodes must clear
  vt_chr4_built_ok. Everything after a build (2bpp window copy, 512 dirty
  tiles, whole-buffer VRAM copy) is as before: cheaper versions put 2bpp
  renders on screen (Aero Gyrodine). Under BKEXTEN the old byte loops and the
  full assembly stay (Jewel Master VT03's pause screen garbled with them
  faster: a timing race, open item 3).
- VT timer: N+1 lines free-running; an in-picture rephase ($4102) reloads at
  the first clock after the write's exact time (vt_w41_now) and fires N
  clocks later; N from vblank (`VT_TIMER_NPLUS1`). Clocks sit at
  vt_timer_clk0 (sound.s): PocketNES's MMC3 point (dot 292 of the line before)
  on VT03, 289 dots later on a VT369 with $411C bit 7 or 5 (s.99b). Split
  lines match Furbtendulator exactly on every test cart.
- WAITCNT = 0x4317 (`VT_FAST_WAITCNT`): 3/1 + prefetch, set by vt_waitcnt_probe
  (gba_crt0_my.s, EWRAM) only if the cart reads back the same at that timing
  (s.91); measure speeds on the normal path (vt_waitcnt_mode 1). Speed (NES fps):
  Time Pilot 57-60, Scramble 60, SA 60 (47 in its heaviest stretch), Aero/Hex
  60 (titles too since s.92), Table Soccer VT03 60 (s.88), LLM VT09 60, LI/VG/Add 'em Up 60,
  Soccer 2009 menus 60 and matches 42-44 (CPU-bound: no idle time to skip, s.93);
  VT369 (all at CPU x3): Table Soccer, LLM, Zuma, Jewel Master 60, Sky
  Fighter 60 (58.7 mean over the s.97 session: a 3 s dip while its second loop
  is found, s.98), Funny Coins 57-58 mean (music-start dip 3-5 s, s.98f), Fire
  Fighter 54-60 in gameplay, Jumper 54-60 (s.96); s.99: Speed Type 59.3,
  Let's Count 60, Football Training VT369 52 and VT03 54 (s.100; 57.8 and
  58.5 since s.107; gameplay
  45-60, menus 60, a ~1 s dip to ~20 at a change of round; 31-33 before s.99g);
  s.102: Math Genius 512K 57.7 (33-35 before), 256K 48.7 (24-26; the game's
  copy loop at $C530 and its 6502 code in EWRAM: 633 tile slots evict the
  VRAM PRG copy); s.106: 256K 60.0 (copy loops native), Fire Fighter 60 in
  the regression session and in play.
- Frame pacing (s.87a): every GBA vblank is a credit, every NES frame spends
  one; the frame end waits only without credit (vt_vsync_ahead). Speed probes
  can show 61-62 while a slow stretch is made up; the average stays 60.
- The vblank handler must not run into the next frame (s.87c): BKEXTEN map
  work runs in vt_bk_late (from vrom_update_tiles) after the HBlank DMA
  set-up, and run_palette skips itself while vt_pal_owned. Anything heavy
  added before the DMA set-up brings back shifted frames and grey lines.
  The 4bpp CHR rebuild (vt_chr4_rebuild_stacked) runs after it too, in a
  top-level vblank only (s.100): before it, a 370-line rebuild left the next
  frame without HBlank DMA (unscaled). A nested vblank arms the DMA, then
  puts inside_gba_vblank back to 1; at 2, the next vblank bails with the
  DMAs stopped.
- writemem_4 on VT carts (not 419) is write_vt4xxx_v in .vram1 (s.87b);
  ROM handler in vt_w4_next = vt_w4_bank ($4107/$4108 and $4136/$4137, s.89c),
  then vt_w4_slow. Write handlers may clobber only r0-r2 and addy: r3 is
  m6502_nz. `.vram1` ends at 0x06003FF0: 16 bytes left.
- The VT369 sound refill (~55 scanlines) must never run between a vblank
  handler's entry and its HBlank DMA set-up (s.90): vt_adpcm_mix_gba defers it
  to vt_16c_palette_fixup while `_inside_gba_vblank` is set. Measure the set-up
  line with bpcount PEEK=04000004 on vblankinterrupt and vbl5.
- VT369 enhanced mode patches writeBG_mapper_9_mod (ppu.s) into a B to
  vt369_nt_mark (`.ewram`) to mark nametable writes (s.89b); nametable video
  DMA goes through vt369_dma_nt. readmem_0 must keep jumping to ram_R_mask:
  loadcart.c patches it for 4K RAM (s.89e).
- Speed hacks: the finder and set_cpu_hack decode opcodes through vt_op_dec
  (filled by vt_rebuild_optable) and patch op_table at the RAW byte, for any
  encryption submapper (s.86d). They run from ROM. find_idle_loop (s.92)
  reads A/X/Y from vt_isim_regs (stored by the ROM stub
  speedhack_manager_regs), keeps all its state in EWRAM, and is rate-limited
  with back-off: running it every attempt cost Sky Fighter 4-7 fps.
- Two idle-loop hacks at once (s.98): slot 2 ("B", vt_hack_b_* in
  new_speed_hack.c) holds a second branch or JMP loop whose RAW opcode differs
  from the main hack's (each opcode's y-handler has one patched branch length).
  dobranchhack/dobranchhackbne (6502.s) and op_vt_JMP_absy compare
  speedhack_pcb after speedhack_pc; dobranchhack2b skips via usespeedhack_r2.
  set_cpu_hack ends in vt_hack_b_check (re-apply, or swap when A moves onto
  B's loop); anything that rebuilds op_table or relocates PRG must handle
  _speedhack_pcb/_pcb2 as it does _speedhack_pc/_pc2. find_idle_loop starts
  from the 6502's flags (vt_isim_regs[3..4] = m6502_nz, cycles). C called from
  assembly with bl_long must be target("arm") (an ldr to pc does not switch to
  Thumb on the ARM7). On VT carts set_cpu_hack(1) with an empty slot 1 keeps
  slot 0's hack. s.102: B may share A's raw opcode when the branch length is
  equal (vt_hb_shares; never unpatch a handler A shares); when the finder
  replaces A's loop, B takes the old one if B is free, or if the old one was a
  find_idle_loop find (vt_isim_hack[]) and B's is not. is_turn returns -1
  when a turn comes back to its head by another path: the head is an inner
  loop's and find_idle_loop runs on to the enclosing loop's backward jump.
  dobranchhack/dobranchhackbne fall through to vt_branch4_generic (ROM): a
  taken Bxx *-4 over LDA/LDX/LDY/CMP/CPX/CPY/BIT zp skips whole turns to the
  end of the timeslice, second chance included; it sees only branches of the
  handler's patched length. PocketNES's timeslices run from one timed event
  to the next, not a line, so a hack skips most of a frame in one go.
  s.103: _D0y checks a second length, B's own (byte 16; set by vt_hb_apply,
  255 = none, reset by vt_hb_forget and cpuhack_reset), so any two BNEs
  share; B never writes byte 12. B re-searches (every 4th frame, into
  speedhacks[3]) while its loop has been unused 8+ frames and is not
  vt_hb_costly; a loop B inherits from A starts at 8. B's searches go
  through vt_hb_find (find_first_instruction can return an inner loop ahead
  of the pc); A's search is unchanged. vblank_handler_0 stores the 6502's
  registers in vt_isim_regs for B's simulations and runs vt_hack_b_vblank on
  the EWRAM stack; quickhackfinder is always_inline (a frame of its own on
  A's search, the deepest user-stack chain, cost Funny Coins 40 bytes).
- UM6578 (s.94): mapUMinit patches two literal words in ppu.s
  (vt_frame_end_call, vt_vbl_fixup_call) to um_frame_end / um_vblank_stacked;
  cart.s restores them on every cart load, so VT carts run unchanged code.
  Its big tables (~53K, um_mem_size) sit above the ROM cache; the cart runs
  without the turbo PRG copy. Its BG cache owns char base 2 and screen blocks
  27-31. The 6502 reset writes $4017=$40 for it (frame IRQ off at power-on).
- Savestates (s.95): the VTST block (vt_state.h; vt_regs.c vt_state_io /
  vt_state_apply, with a VT_SV list in ppu_vt.c, ppu_vt369.c, vt369_snd.c)
  holds the VT machine state. ANY new VT register, RAM or chip state must be
  added there (bump VT_STATE_MAGIC on layout changes) or a loaded state runs
  with it at power-on. Caches are rebuilt, never saved. sram.c's BUFFER1/2/3
  are heap+0/64K/128K and must stay below ewram_heap_end (loadcart.c):
  state_buffers_fit refuses otherwise (UM6578: always). After an SRAM or
  state menu, redecompress on VT/UM carts repeats only init_cache's recorded
  PRG copies (rec_copy); VT vblank work is skipped while ewram_owner_is_sram.
  Check with tools/probes/gbaplay (FTDUMP replay; guide s.95).
- Menus: ui_palette_claim(1/0) (pocketnes_text.c) around ui() and the ROM
  menu; vt369_pal_upload leaves BG colours 64-95 (the font, banks 4-5) alone
  while vt_ui_pal is set.
- doReset (io.s) stores WAITCNT 0 before the flash-cart reset writes and
  SoftReset (s.95, as the PocketNES fork: the Omega's menu).
- memset32 (memcopy.s) is memset16 underneath: it only works for a value
  whose two halves are equal (the tail and any fill under 24 bytes use strh
  of the low half). Fill words with distinct halves with a loop (s.94).
- PRG page 0 lives in OBJ VRAM until the first VT sprite slot is written, then
  moves to its ROM/EWRAM twin (vt_prg_evict_obj). Never write OBJ slots 0-7
  without it.
- Hardware: build_pvt.sh cores now get a bootable header (tools/gbafix.py);
  every test ROM boots through the real BIOS (`compare_furb.py --bios
  reference/gba_bios.bin`, BIOS supplied by the user, gitignored).
- IWRAM overlay (s.96): the IWRAM code of konami.o, map023771.o, map1.o,
  map4.o and map9.o sits at __iwram_ovl_start-__iwram_ovl_end (1372 bytes
  on build_pvt since s.106); on a VT cart loadcart.c (iwram_ovl_select) puts
  src/vt_ovl.s there (1372 bytes since s.106: NO room left on build_pvt, 4
  expected on devkitARM; position-independent ARM, a link ASSERT checks the
  fit; ld's veneers land in this window, so IWRAM code calling ROM must use
  long_call: check_globals.py refuses a veneer there, s.106b) and sets
  vt_ovl_swap / vt_ovl_dec48 / vt_ovl_fend / vt369_mixp / vt_ovl_jmp /
  vt_ovl_sta; any other cart gets the mapper code
  back. NULL pointers mean the C versions run. Nothing a VT cart runs may live
  in those five objects' .iwram. -DVT369_DEC48_CHECK runs the IWRAM and C
  decoders side by side.
- JMP abs (s.97): vt_patch_optable puts vto_jmp (the overlay's copy of
  op_vt_JMP_abs: VT09 commit + "jmp *" skip, then _4C) in op_table[$4C] and in
  vt_jmp_norm; op_table_reset sets vt_jmp_norm to _4C for every other cart.
  op_vt_JMP_absy (a JMP speed hack) sends the JMPs it does not hack there.
  Anything that installs another JMP handler must keep vt_jmp_norm in step.
- No fixed RAM addresses in code (s.97): the NMI counter at 0x020007DF sat in
  CHR_DECODE (or vt_isim, depending on the link) for its whole life.
- 4bpp BG pages (s.97): render_recent_tiles ORs the 2K pages each run wrote
  into vt_bg2_stomp; vt_chr4_copy_to_vram copies marked pages whatever its
  four probe words say, and vt_16c_palette_fixup_body repeats it at the end
  of a top-level vblank. VT carts never take render_a_kilobyte. s.100:
  render_recent_tiles asks vt_render_run first; with SP16EN (not BKEXTEN,
  VT369 enhanced, SPEVA other than vt_spr_plain4's (s.104), SRAM menus, or a half lent to split slot 2) it
  copies the run's tiles from vt_chr4_buf to BG and to OBJ slot 8+t/64 (the
  page the overlay keeps there, else page t/64), and the 2bpp render is
  skipped (r4 += 16 per tile). Anything that makes vt_chr4_buf disagree with the 2bpp window
  between vblanks must turn that off.
- loadcart.c copies op_table back from its load address for every cart
  (s.96): a VT cart's encryption leaves it permuted. VT369 carts whose code
  runs from one 32K of cart ROM get it copied into the VRAM PRG copy after 60
  NES frames (vt_prg_hot_check); the 8bpp tile slots evict that copy only
  when the 319 low slots are full.
- r10 is globalptr for the interrupt handlers: never a scratch register in
  code that runs with interrupts on (spriteinit, s.96d).
- The IRQ stack starts at 0x03007F00 (s.96f): each nested interrupt takes 40
  bytes (BIOS 24, interruptdispatcher.s 16); main nested four deep (160
  bytes, all it had) when a game restarts from the ROM menu. spmin KEYSG=
  measures it (mode 0x12).
- The IWRAM user stack is ~150 bytes above .bss; ALL new C globals go in
  EWRAM_BSS (`__bss_end__` must stay <= 0x03007B84, which the linker now
  asserts; 0x03007B48 on both toolchains after s.104;
  the user stack's lowest point measured 0x03007B90 on Funny Coins in the
  sound HLE (vt_adpcm_mix_gba, s.100; 0x03007B9C on main with the same input,
  0x03007BA4 in s.98; 0x03007B8C over 160M steps in s.102; 0x03007BB0 over
  90M in s.103, under A's find_idle_loop with the vblank IRQ on top;
  0x03007BB4 on Top Scorer VT03 over 90M in s.104), 0x03007BAC
  on Hex City X from power-on and 0x03007C24 through a menu Restart). Heavy VT
  C runs on the 3K EWRAM stack. Measure with tools/probes/spmin from power-on;
  CHAIN=1 prints the return addresses under the lowest point (s.103).

## Open work, in priority order
0. s.99 fixed the four carts reported faulty (band map mode, the VT timer,
   PIX16 by line) and the finder's shared back-off. Left from it: band map
   mode holds 32 row buffers, so a horizontally scrolled screen whose rows
   show in both screen blocks keeps stale rows past 32 (vt_bm_stat[3]; no
   test cart does it); SPEXTEN sprites keep the per-frame PIX16 choice; a
   VT369 without $411C bit 7/5 and bit 5's 24-cycle IRQ delay are not
   modelled in vt_timer_clk0 (no test cart). The finder samples the 6502 only
   at a vblank or a sprite-0 hit, so a cart whose samples keep landing in an
   interrupt handler finds its loop late (s.99d). Football Training runs
   57.8-58.5 fps (s.107); left in its play: vt_bm_busy_rows ~11K and
   vt_bm_same_copy ~9K (EWRAM-bound compares), scale75 7.5K, mapper 419's
   handlers ~13K; its dips are scene changes (band map row decodes 25-39K,
   the game's ADPCM stream to the TK-8007 ~40K a frame). After a sprite bank
   switch the tiles still change mid-picture for a frame (s.100a); copying
   the OBJ slots at the rebuild did not help (s.107). From s.98: Funny Coins with the input moved
   3 frames slows in a loop at $CF27-$CF3A that reads the joypad ~2600 times
   a NES frame and touches VT369 registers and CHR banks (no finder hacks I/O
   reads; 52 fps mean in that session, 50 on main); its music-start dip is
   3-5 s. Sky Fighter dips for ~3 s where its
   heavy section starts, until slot B finds the second loop (the search runs
   every 16th frame and through find_idle_loop's rate limit). A VT03 smoke ROM
   with an 8K CHR-ROM maps $A000-$FFFF to banks 2/2/3 at power-on and crashes
   at its first $4107 write, where Furbtendulator maps 1/6/7 (s.98b): real
   dumps carry no CHR-ROM, Soccer 2009's 256K one works; check before a cart
   with a small CHR-ROM turns up.
1. s.104 leftovers: World Wide Top Scorer VT369's NO GOAL text (PIX16
   sprites) sits about a pixel off Furbtendulator's (main too; not traced).
   Band map mode has two spare rows a frame for straddling map rows (104e).
   Virtual pages: 16 a frame; vt_spr_plain4 builds two pages a
   vblank and its 8x8 case ($2000 bit 3 table) is untested; mixed PIX16
   frames (Let's Count) take bands with four 4KB slots; SPEXTEN sprites
   keep the bottom band's banks.
   s.103 leftovers: Tent's player sprite sits one GBA row above
   Furbtendulator's (37 px, 99.9%; not traced); its level start still runs
   ~1 s at 49 fps while A's 8 unused frames pass before the first search.
   vt369_stat_R's poll-loop rules cover VT369 only; other VT chips wait for
   the finder.
   VT369 leftovers (s.82): 8bpp 16-row sprites through $201D bit 2 are done
   but untested, hi-res mode ($201C bit 2), CPU x3 in ROM handlers (s.88d).
   s.101: enhanced sprites with $201E bit 0 clear in NES 8x16 mode (the
   table by each tile's bit 0) are done but untested; the outer-bank term
   (vt369relative) is still taken as 0; Battle Field does not start on a
   -DVT369_SND_OFF build (what it waits for was not traced), so its state
   check runs with sound on. s.102: base slot 1 of the enhanced BG cache
   shares no tiles by content, and a third BG base in one frame is drawn
   with the top band's (no test cart has three); the 256K Math Genius runs
   at 60 since s.106 (its copy loop at $C530 runs natively).
   Speed at x3: Fire Fighter 54-60 (s.89, before the s.96 overlay; not
   re-measured), Jumper's level reloads 54 (s.96g: tile-cache cell updates,
   ~530K cycles in the first reload frame, Thumb from ROM; the overlay has
   20 bytes free since s.97). Jumper waits on the sound CPU's tick counter $18F6, which
   the HLE advances per 128-tick fill (s.96g). Sound CPU: the $40AE per-channel rate
   divider, and the programs no test cart uses (s.84e).
2. Sound (s.79d): VT ADPCM $4120-$412F only mixes while NES DMC plays; the
   TK-8007 voice (Table Soccer) is not played; second APU $4020-$402F is
   absent. The APU plays ~2.2x louder than Furbtendulator's mix (s.84b).
   Measure with tools/probes/pvtwav + wavcmp.py (not for real-time streams:
   its envelope stretches for game speed, s.84b).
3. Stale BG tile cache (item 21): Push the Ball's 20 px; per-byte cost added to
   the video DMA loop made Table Soccer VT369 lose two bracket corners (s.93);
   EWRAM layout alone (s.93 core + 1600 B of EWRAM_BSS) re-exposes it, and
   s.94 leaves one stale tile on Table Soccer VT369's knockout screen (s.95:
   the select screen's Brazil label, 98.56% -> 98.54%). s.97 found two
   causes and fixed both: the NMI counter's fixed address wrote into
   CHR_DECODE (which entry depends on the layout), and 2bpp re-renders of
   4bpp pages that the 4-word probe of vt_chr4_copy_to_vram missed (now
   marked). Table Soccer VT369's "BRA" is whole again (98.59% on both
   toolchains, s.97e); Push the Ball is at 97.49%. The VG band of
   missing tiles was a BKEXTEN slot stomp, fixed by the slot checksums (s.85c);
   the VG games at 96-98% (3/4, 3/5, 4/1, 4/2) still have a small residue.
   s.99g: whether the 4bpp copies and BKEXTEN repairs win against the 2bpp
   re-renders after a bank switch depends on timing: copying fewer pages put
   2bpp tiles on Aero Gyrodine's HUD (one build layout passed, another
   failed), and a faster CHR flush or assembler garbled Jewel Master VT03's
   pause screen for ~30 frames. Exact stomp tracking would make both safe.
4. Table Soccer formation screen: two 6-line strips need a sixth char block.
5. (Funny Coins' 1-line streaks at its raster-split edges: fixed in s.99b,
   the VT369 timer clock.)
6. Soccer 2009 matches at 42-44 fps: the 6502 core alone is ~272K of the 281K
   cycles a frame; left over: sprite slot update ~15K, palette rebuild ~14K.
7. Star Ally UM6578: savestates refused (its 53K block leaves the heap too
   small for the savestate buffers, s.95); 8x16 sprites ~0.5 GBA line low
   (stock scaling); boot $2002 polling drifts game state against
   Furbtendulator (s.94). VT369 sound HLE runs on GBA timers, so a loaded
   state replays Funny Coins / Table Soccer VT369 with small RAM timing
   differences (s.95).
8. Scramble's shot (s.70c): one-pixel sprite on texture row 7 dropped by the
   sprite affine matrix.
9. Long NES frames show half-loaded pictures (s.100d): Sky Fighter's NES 107
   (battleplane select to the game) lasts ~17 GBA frames while the game loads
   its graphics, and each GBA vblank shows the state so far (noise behind the
   menu, stripes, a blank screen) for 3-8 frames; again at NES 1661. Every
   core does it; Furbtendulator shows one frame. Holding the last finished
   picture through a long NES frame would hide it.

## Reference material
LOCAL ONLY, gitignored, never commit (the user supplies them as test.zip):
- reference/nrs/: NintendulatorNRS OneBus sources (h_OneBus.cpp, OneBus.cpp,
  mapper256.cpp, ...). The authority on VT behaviour.
- reference/NESdev_Wiki-*.xml: NESdev wiki exports (VT02+ pages, MMC3).
- reference/gba_bios.bin: the real GBA BIOS (user-supplied) for
  `compare_furb.py --bios` and tools/probes/biosboot.
- reference/Furbtendulator-main/: the full Furbtendulator source (from
  Furbtendulator-main.zip); tools/furb_cli builds it headless. When
  reference/ is gone (a new container), the same source is in the public
  repo GamingFanboy365/furbtendulator: clone it next to this tree
  (../gamingfanboy365/furbtendulator; Furbtendulator-src/src-main/src has
  OneBus_VT369.cpp, src-mappers/src/Hardware has h_OneBus.cpp). s.101 was
  read from there.
- testroms/: Add 'em Up, Push the Ball, Scramble, Table Soccer (VT03), Time
  Pilot; supplied later: Aero Gyrodine, Hex City X, VG Pocket VT09, Lucky Lawn
  Mower VT369, Table Soccer VT369, Fire Fighter VT369, Jewel Master VT369,
  Star Ally, Lonely Island, LLM VT09, Jewel Master VT03, Funny Coins, Soccer
  2009, Star Ally UM6578 (UM6578 docs in reference/um6578/); s.99: Football
  Training VT03 and VT369, Let's Count, Speed Type; s.101: Battle Field;
  s.102: Math Genius 256K and 512K; s.103: Tent; s.104: World Wide Top
  Scorer VT03 and VT369.

In git:
- DATASHEET_DIGEST*.md: VT02/VT03 datasheet notes. Bit numbering there is
  1-INDEXED; the code is 0-indexed. DATASHEET_DIGEST.md appendices A/B hold the
  spec-vs-code verdicts (no VT extra opcodes; NMI polarity; $410F).
- MAINTAINERS_GUIDE.md (s.74 maps the retired docs and their open items),
  CHANGELOG.md (0.1-0.5.2 only), README.md.
- Reference screenshots supplied (NOT in the tree; ask for them):
  gg.png / 1.png (LLM opening), lawn.png (LLM gameplay), vgp.png / vgp2.png
  (VG menus), aero.png, hex.png, add.png, add2.png, bug.png, shot.png.
