# arqATR

An emulator for Atari's 6502 machines, built for ARM and x86 handhelds: the Atari 2600, 5200,
7800 and Lynx, and the 400/800/XL/XE computers. It is written from the ground up, with the most accurate emulator of
each console as the reference its behaviour is checked against (`docs/DESIGN.md`,
`docs/REFERENCES.md`).

## Status

Every console runs games in `atrrun`, the headless runner. None is finished: the table says what
was checked and how.

| Part | State |
|---|---|
| 6502 (NMOS with undocumented opcodes, 65C02s) | Passes SingleStepTests in full, cycle by cycle |
| Atari 2600 | All 942 files run (two are sound demos with a black screen, as in Stella). Against Stella at frame 400: 486 identical, 791 within 1%; the rest mostly differ in game state. Controllers are told from the game's code and Stella's per-game facts. DPC+ and CDF (CDF, CDFJ, CDFJ+) boards run their ARM code on a Thumb interpreter; a DPC+ game and CDFJ and CDFJ+ test programs are identical to Stella. Games whose code talks to a SaveKey (or an AtariVox's memory) get one in the right port, kept as the save file. |
| Atari 7800 | All games run, including SOUPER (Rikki & Vikki) and the XM homebrew. Against A7800 at frame 1200 of 126 games: 75 identical, 107 within 1%; the rest mostly differ in game state. Rampart (proto) waits on its attract screen until the stick moves. Not working: Pole Position II (beta), whose own copy of the BIOS's cartridge check rejects its `$FFF8` byte, so it restarts forever (real hardware would too); the two diagnostic carts and the development card. The BIOS itself is not run (games start as it leaves them); games whose header asks for a SaveKey or AtariVox get one in the second port, kept as the save file; the rest get a High Score Cart, which keeps their best scores in the save file. No YM2151 yet. |
| Atari 5200 | All 181 games run with the BIOS, Bounty Bob Strikes Back included. Against atari800 (libretro) at frame 900 of 182 files: 81 identical, 124 within 1%; the rest are mostly prototypes and betas where one of the two is still on the BIOS logo, or game state. ANTIC's DMA takes its own cycles, and lines are drawn as the beam goes, so mid-line register changes show. |
| Atari 400/800/XL/XE | Every file in the library runs (25 cartridges, 3 ATR and 3 ATX disks, an 8K cartridge saved as .atx), and the homebrew tried: Islands and Delete Me Hard (XEX), Doom 8-bit (ATR), Cosmic Hero 2 Prologue (SIC! cartridge, PAL), and two Atari Benelux cassettes. Cartridges: 8K, 16K, XEGS and SIC!, by size or CAR header. Disks through an 810 drive on the serial bus (games save to a blank disk in drive 2), ATX copy protection included (duplicate sectors by the disk's rotation, controller errors, weak bytes). XEX programs loaded as DOS does. CAS tapes through the program recorder: boot tapes boot with Start held, and BASIC tapes are CLOADed and RUN for you. Against atari800 at frame 900 of 26 cartridges: 5 identical, 17 within 1%. Altirra's Acid800 tests: 56 of 58 pass (ANTIC's DMA, line buffer, WSYNC, DLI and scrolling timing, GTIA's player shifters, collisions, phantom DMA and pseudo mode E, POKEY's timers, serial port and serial status, the drive's reply read bit by bit off SKSTAT). Not passed: ANTIC's HSCROL bug (playfield DMA running on past its stop into the next line), and the 65C816 test, which skips on a 6502. 800XL by default, 130XE and 800 (OS-B) by option; BASIC on for DOS disks and BASIC tapes. Not yet: the .scp flux format. |
| Atari Lynx | Against Gearlynx at frame 1500 of 737 cartridges: 382 identical, 468 within 1%; the rest mostly differ in game state. Sideways games are turned; the UART loops back as on a lone Lynx (no link to a second one). BLL programs start with the hardware as the boot ROM leaves it. Not working: the cut-short .lnx of Rapid Racer, which Gearlynx can't start either (its .lyx works). |

## The libretro core

`build/arq_atr_libretro.so` runs all four consoles in RetroArch or any libretro frontend; copy
`libretro/arq_atr_libretro.info` beside it into the frontend's info folder. The console is told by
the game's folder (a name with `2600`, `5200`, `7800` or `lynx` in it), then by the file: its
header, its extension, and for a bare `.bin` the 7800 cartridge signature (anything else is a 2600
game). Games inside `.zip` files are unpacked by the frontend. The system folder holds the BIOS
files: `5200.rom` and `lynxboot.img` (both needed; Lynx `.bll` programs run without it), and the
computers' `ATARIXL.ROM`, `ATARIBAS.ROM` and `ATARIOSB.ROM`.

| | 2600 | 5200 | 7800 | Lynx |
|---|---|---|---|---|
| D-pad | stick | stick (the left analog stick too) | stick | pad (turned with sideways games) |
| B | fire | bottom fire | left button | B |
| A | fire (Genesis pad: button C) | top fire | right button | A |
| Start | Reset | Start | Reset | Pause |
| Select | Select | Pause | Select | |
| X | | `*` | Pause | |
| Y | | `#` | | |
| L / R | left / right difficulty A/B | `1` / `2` | left / right difficulty A/B | Option 1 / Option 2 |
| L2 / R2 | colour / B&W | `3` / `0` | | |
| R3 | | Reset | | |

- **2600 paddles:** each player turns one paddle with the left stick, the D-pad or the mouse. A pair
  takes two players: players 1 and 2 on the left port. The "2600 paddles" option can instead make
  the stick's position the knob's.
- **Driving controller:** the stick or D-pad turns the wheel.
- **Keypads on the keyboard:**
  - 2600 left keypad: `1 2 3 / Q W E / A S D / Z X C`.
  - 2600 right keypad: `8 9 0 / I O P / K L ; / , . /`.
  - 5200 keypad: `1`-`0`, with `-` for `*` and `=` for `#`. F4 is Start and F3 is Pause.
- **400/800/XL/XE:** the RetroPads are joysticks 1-4 (B or A to fire). Start, Select and X are
  the console's Start, Select and Option keys (F4, F3, F2 on the keyboard), L2 or F5 is Reset, F7
  Break, Y the space bar and R Return; the host keyboard is the Atari's (arrows are control with
  `- = + *`, F1 Help, \` the inverse key). The system folder needs `ATARIXL.ROM` (or `ATARIOSB.ROM`
  for the 800) and, for BASIC, `ATARIBAS.ROM`. Games in a folder named `atari800` or `atarixe` go
  to the computers. The game's disk is write-protected; drive 2 holds a blank DOS 2 disk that is
  kept as the save file. For games that only save to drive 1, Disc Control can swap the save disk
  in ("Save disk") and the game's back ("Game disk").
- **7800 High Score Cart:** games that look for it keep their best scores in the save file. The
  built-in cart is arqATR's own and stores scores the way Atari's does, so a save file works with
  either; the "7800 High Score Cart" option can use Atari's ROM instead (`hiscore.rom` in the system
  folder) or leave the cart out. A new high score asks for initials: up and down change a letter,
  fire keeps it, left goes back, and the end mark after `-` leaves the rest blank.
- **Options:** the region, the 2600 controllers (auto by the game), the 5200 16K chip layout and the
  7800 High Score Cart.
  RetroArch's port device menu can also plug a 2600 joystick, paddles, keypad, driving controller
  or Genesis pad into either jack while a game runs.
- **Achievements and cheats:** the core gives RetroArch each console's memory map, in the layout
  RetroAchievements expects for the 2600, 7800 and Lynx (it has no 5200 set). Cheat codes are RAM
  writes: `address:value` in hex (`00D5:99`), several joined with `+`.

`tools/corecheck.py` runs games in the core and in `atrrun` and compares their last frames: all
1,292 games in the library above give the same frame both ways.

## Building

```sh
git submodule update --init
cmake -S . -B build
cmake --build build
```

The `arqulators` submodule is Arqulators, the code the Arqulation emulators share: here `libretro.h`, the
libretro core's options and files, and `retrorun`, which runs any libretro core headless.

`atrrun --host-stats <game> [frames]` reports wall-clock time, host frames per second, and the
workload's speed as a multiple of emulated real time. For example, `1.00x real time` means the
runner processed one emulated second per wall-clock second; less than `1.00x` means it could not
keep up. This is maximum headless throughput, not frontend frame pacing. Use the normal `atrrun`
for this measurement; `atrrun-profiled` adds profiling overhead and is for identifying hot paths.

### Profiling the core

On GCC/Linux, CMake also builds `atrrun-profiled` against a separate `-pg`-instrumented copy of
the core. Run a representative game workload from the build directory, then inspect the report:

```sh
cmake --build build --target atrrun-profiled
cd build
./atrrun-profiled --system 800 --bios /path/to/ATARIXL.ROM game.xex 3000
gprof ./atrrun-profiled gmon.out > profile.txt
```

The `gprof` flat profile shows sampled CPU time by function; its call graph includes call counts
and estimated time propagated through callees. Use a long run (and the same game, options and input
when comparing changes) so startup and short-run sampling noise matter less. The report includes
the runner and core, so focus on the emulator functions under `src/`. Profiling is statistical and
adds overhead; timings are for locating hot paths, not benchmarking release speed. The normal
`arq_atr` library and libretro core have no profiling hooks.

## Licence

GPL-2.0-or-later (`LICENSE`).
