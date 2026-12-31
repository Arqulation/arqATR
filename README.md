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
| Atari 2600 | Every game in my library runs (the sound demos show a black screen, as in Stella). Against Stella, most frames are identical or within 1%; the rest mostly differ in game state. Controllers are told from the game's code and Stella's per-game facts. DPC+ and CDF (CDF, CDFJ, CDFJ+) boards run their ARM code on a Thumb interpreter, identical to Stella on the games and test programs tried. Games whose code talks to a SaveKey (or an AtariVox's memory) get one in the right port, kept as the save file. |
| Atari 7800 | Every game in my library runs, SOUPER and XM boards included. Against A7800, most frames are identical or within 1%; the rest mostly differ in game state. The diagnostic cart needs the BIOS option, as it checks the BIOS. Not working: a prototype whose own copy of the BIOS's cartridge check rejects its `$FFF8` byte, so it restarts forever (real hardware would too), a beta of the diagnostic cart that the BIOS turns away, and the development card, which runs code its development system's computer would have loaded. The XM has its YM2151, POKEY and 128K of RAM. By option the BIOS runs first (the Atari logo, and on NTSC its cartridge check); otherwise games start as it leaves them; games whose header asks for a SaveKey or AtariVox get one in the second port, kept as the save file; the rest get a High Score Cart, which keeps their best scores in the save file. |
| Atari 5200 | Every game in my library runs with the BIOS. Against atari800 (libretro), most frames are identical or within 1%; the rest are mostly prototypes and betas where one of the two is still on the BIOS logo, or game state. ANTIC's DMA takes its own cycles, and lines are drawn as the beam goes, so mid-line register changes show. |
| Atari 400/800/XL/XE | Every cartridge, disk and tape in my library runs, and the homebrew tried (XEX, ATR, SIC! cartridges, cassettes). Cartridges: 8K, 16K, XEGS and SIC!, by size or CAR header. Disks through an 810 drive on the serial bus (games save to a blank disk in drive 2), ATX images and SCP flux images keep their copy protection (duplicate sectors by the disk's rotation, controller errors, weak bytes). XEX programs loaded as DOS does. CAS tapes through the program recorder: boot tapes boot with Start held, and BASIC tapes are CLOADed and RUN for you. Against atari800, most cartridges are identical or within 1%. Altirra's Acid800 tests all pass but the 65C816 test, which skips on a 6502; that includes ANTIC's HSCROL bug, playfield DMA running on past a missed stop into the next lines (after Altirra's model). 800XL by default, 130XE and 800 (OS-B) by option; BASIC on for DOS disks and BASIC tapes. |
| Atari Lynx | Against Gearlynx, most frames are identical or within 1%; the rest mostly differ in game state. Sideways games are turned. A core option links two Lynxes with a ComLynx cable, side by side, for games two people play over the cable. BLL programs start with the hardware as the boot ROM leaves it. Not working: a cut-short .lnx that Gearlynx can't start either (its .lyx works). |

## The libretro core

`build/arq_atr_libretro.so` runs all four consoles in RetroArch or any libretro frontend; copy
`libretro/arq_atr_libretro.info` beside it into the frontend's info folder. The console is told by
the game's folder (a name with `2600`, `5200`, `7800` or `lynx` in it), then by the file: its
header, its extension, and for a bare `.bin` the 7800 cartridge signature (anything else is a 2600
game). Games inside `.zip` files are unpacked by the frontend. The system folder holds the BIOS
files, all optional: `5200.rom`, `lynxboot.img` and the computers' `ATARIXL.ROM`, `ATARIBAS.ROM` and
`ATARIOSB.ROM`. Without `lynxboot.img`, Lynx cartridges start with arqATR's own boot ROM
(`src/lynx/boot.s`), which starts every one in my library but a prototype that runs part of Atari's.
Without `5200.rom`, the 5200 uses arqATR's own BIOS (`src/a8/bios5200.s`).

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
| L3 | on-screen keypad | on-screen keypad | | |

- **2600 colours:** the "2600 Palette" option shows games in Stella's or z26's colours instead.
- **Left stick:** it presses the D-pad too, on every console and the computers; the "Left Stick as D-Pad"
  option turns that off. Paddles, the driving controller and the 5200's own analog stick keep it for
  themselves.
- **2600 paddles:** each player turns one paddle with the left stick, the D-pad or the mouse. A pair
  takes two players: players 1 and 2 on the left port. The "2600 paddles" option can instead make
  the stick's position the knob's.
- **Driving controller:** the stick or D-pad turns the wheel.
- **Keypads on the keyboard:**
  - 2600 left keypad: `1 2 3 / Q W E / A S D / Z X C`.
  - 2600 right keypad: `8 9 0 / I O P / K L ; / , . /`.
  - 5200 keypad: `1`-`0`, with `-` for `*` and `=` for `#`. F4 is Start and F3 is Pause.
- **On-screen keyboard:** L3 opens the Atari's keyboard over the picture on the 8-bit computers, with
  Start, Select, Option, Help, Break and Reset along its top; a keypad on the 5200; and one for each
  2600 port with a keypad in it (L and R change between two). The left and right sticks each move a
  highlight and L2 and R2 type with them, or the D-pad and A do. Y holds a key down (Shift, Control), X
  deletes, Start enters and L3 closes it. On a touch screen, tap the keys. For a pad without sticks, set
  "Two-Thumb Typing" to Buttons: the D-pad and A B X Y move the highlights and L and R type. Player 1's
  controls go to the keyboard while it is open; the "On-Screen Keyboard" option turns it off. "Keyboard
  Opacity" is how much of the picture it hides (half, unless set). "Keyboard Position" puts it at the top; R3,
  or a tap on the arrow in its corner, moves it to the other end while you play. "Keyboard Typing Buttons"
  picks L and R or L2 and R2 to type with.
- **400/800/XL/XE:** the RetroPads are joysticks 1-4 (B or A to fire). In a cartridge or
  program of 16K or less whose code reads paddles, the left stick is the paddle and the D-pad's left
  and right its trigger; for any other paddle game, turn "Left Stick as D-Pad" off. Start, Select and X
  are the console's Start, Select and Option keys (F4, F3, F2 on the keyboard), L2 or F5 is Reset, F7
  Break, Y the space bar and R Return; the host keyboard is the Atari's (arrows are control with
  `- = + *`, F1 Help, \` the inverse key). The computers start with `ATARIXL.ROM` (or
  `ATARIOSB.ROM` for the 800) from the system folder, and without it with the built-in AltirraOS, which
  some programs don't run on. A save state only loads with the OS, and in a BASIC program the BASIC, it was made on.
  BASIC is on for a disk or tape with a saved BASIC program on it, or as the "Atari 8-Bit BASIC" option
  says. It is `ATARIBAS.ROM` from the system folder, else the built-in Altirra BASIC, which runs programs
  faster than Atari's. Games in a folder named `atari800` or `atarixe` go to the computers. The game's disk is write-protected; drive 2 holds a blank DOS 2 disk that is
  kept as the save file. For games that only save to drive 1, Disc Control can swap the save disk
  in ("Save disk") and the game's back ("Game disk"). For a game on several disks, load an `.m3u` that
  names one disk on each line, or add disks from the frontend's Disc Control.
- **7800 High Score Cart:** games that look for it keep their best scores in the save file. The
  built-in cart is arqATR's own and stores scores the way Atari's does, so a save file works with
  either; the "7800 High Score Cart" option can use Atari's ROM instead (`hiscore.rom` in the system
  folder) or leave the cart out. A new high score asks for initials, starting from those of the
  score it moves down: up and down change a letter, fire keeps it, left goes back, and the end mark
  after `-` leaves the rest blank. With "Built-in, with the owner's name", a blank cart first asks
  for its owner's name, as Atari's does: up and right or down and left change a character, fire
  keeps it, the arrow steps back and the end mark finishes.
- **Options:** the region, the 2600 controllers (auto by the game), the left stick as D-pad, the 5200
  16K chip layout and the 7800 High Score Cart.
  RetroArch's port device menu can also plug a 2600 joystick, paddles, keypad, driving controller
  or Genesis pad into either jack while a game runs.
- **Achievements and cheats:** the core gives RetroArch each console's memory map, in the layout
  RetroAchievements expects for the 2600, 7800 and Lynx (it has no 5200 set). Cheat codes are RAM
  writes: `address:value` in hex (`00D5:99`), several joined with `+`.

`tools/corecheck.py` runs games in the core and in `atrrun` and compares their last frames: every
game tried gives the same frame both ways.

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

The 2600's other palettes (`src/a26/palettes.inc`) are Stella's (GPL-2.0-or-later).

The game tables are facts gathered from sources that allow it: `src/lynx/games.inc` from MAME's Lynx
software list (CC0-1.0), the cartridges' own LNX headers and two rotations seen on screen
(`tools/lynxgames.py`); `src/a78/games.inc` from MAME's 7800 software list (CC0-1.0,
`tools/a78games.py`); `src/a26/games.inc` from Stella's game properties (GPL-2.0-or-later,
`tools/a26games.py`).

The built-in OS ROMs (`src/a8/altirraos-*.inc`) are AltirraOS 3.49, © 2008-2026 Avery Lee, under an
all-permissive notice (`LICENSES/AltirraOS.txt`). The built-in BASIC (`src/a8/altirrabasic.inc`) is his
Altirra BASIC 1.59, under the same notice (`LICENSES/AltirraBASIC.txt`).
