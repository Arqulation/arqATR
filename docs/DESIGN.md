# Design

arqATR is written from the ground up. The emulators and documents in `REFERENCES.md` are what its
behaviour is checked against; none of their code is copied.

## Layout

```
src/atr.h          what a console gives a frontend (struct AtrCore): create, run a frame, picture,
                   sound, save states, memory
src/atr.c          which console takes a file
src/cpu/           the 6502 (m6502.inc), included by each console with its own bus, and the
                   recompiler that Balanced and Fast run in its place (jit.c, with a backend for
                   x86-64 in x64/, for AArch64 in a64/ and for other hosts in ops/; nojit.c is
                   for builds with none of them)
src/common/        what consoles share: the sound resampler (blip), and chips more than one console
                   has (TIA sound, RIOT, POKEY, the SaveKey's EEPROM) once a second console needs them
src/a26/           Atari 2600: 6507, TIA, RIOT, cartridge boards
src/a8/            Atari 5200 and 400/800/XL/XE: Sally, ANTIC, GTIA, POKEY; the computers' PIA,
                   cartridges (cart.c), an 810 disk drive on the serial bus (sio.c), the program
                   recorder (tape.c) and the XEX loader (a8.c)
src/a78/           Atari 7800: Sally, MARIA, TIA sound, RIOT, cartridge boards and their sound chips;
                   the High Score Cart's ROM (hsc.s, built by tools/asm6502.py into hsc.inc)
src/lynx/          Atari Lynx: 65SC02, Mikey, Suzy, cartridge, EEPROM
tools/atrrun.c     the headless runner: frame and sound hashes, pictures, scripted input
tests/             the CPU against SingleStepTests, and each console's test ROM lists
libretro/          the libretro core (after the consoles), then the Arqulators app
```

A console is one `struct` holding the whole machine, with no globals, so save states are the
struct itself (pointers into it written as offsets, as arqNES does) and two consoles can run in
one process (netplay, run-ahead). The 2600's and 7800's states leave out the parts of it for
memory the game's board doesn't have, and what is made again before it is read.

## Timing

Every console runs its CPU one bus cycle at a time: the 6502 core calls the console's read or
write for each cycle, and that call first brings the rest of the machine up to the cycle.

| Console | Master clock | CPU cycle | Video |
|---|---|---|---|
| 2600 | 3.579545 MHz colour clock | 3 clocks | TIA per colour clock, 228 a line, run behind the CPU until something can see it, in stretches where it can; the DPC's music runs behind the TIA |
| 5200 | 1.789772 MHz machine cycle (2 colour clocks) | 1 cycle, unless ANTIC's DMA takes it (a per-cycle map of each line) | ANTIC and GTIA per colour clock, 114 cycles a line, drawn up to the beam before each GTIA write |
| 7800 | 7.159090 MHz | 4 clocks (6 for TIA and RIOT) | MARIA: DMA per line stealing its measured cycles, 454 clocks a line |
| Lynx | 16 MHz | 5 to 6 ticks by access kind, as measured (lynx-tests) | Mikey's timers drive the line and frame; Suzy's sprite engine holds the bus for its measured time |

RDY (2600 WSYNC), HALT (Sally) and Suzy's bus requests are the bus's business: its read or write
runs the clocks the CPU is held for before the access happens, so the CPU core has no notion of
being stopped.

The Lynx's CPU only stops for a timer whose running out can be seen at once: the display's two,
one that interrupts, and the serial port's clock while a byte is on the wire. The others are
brought up to date when Mikey is next accessed and when a frame ends. A sound channel's steps are
heard at their own ticks whenever they are counted. Fast hears a channel that steps above
62.5 kHz as its mean level over each 16 µs.

## The recompiler

Balanced and Fast run a console's code compiled to the host's, a block at a time, with the same
results as the interpreter, which Exact keeps. Every console uses it. On the 2600 it runs every
cartridge board but DPC+ and CDF, whose fast fetch turns any `LDA #` into a register read (and
CDF's fast jump any `JMP $0000` into a jump to a stream's address). Board addresses
that do more than give a byte (hotspots, RAM write ports, the bus a board watches) are left to the
console, and so is code where the board waits on the next access (the Supercharger's write, FE's
stack watch). A game goes back to the interpreter for a while after a frame that ran mostly there
anyway.

- An instruction's ticks come from the interpreter: `trace.c` runs it on a bus that only records,
  so compiled code counts each access as the interpreter makes it, the Lynx's cheaper fetches
  included.
- After every instruction the ticks are compared with the console's next deadline. There its
  timers run, and a frame can end. Interrupts go to the interpreter, and so do the instructions
  that change whether one is taken (CLI, SEI, PLP, RTI, BRK).
- A write to bytes that code was compiled from throws that code away. An operand a game keeps
  rewriting is read from memory as its instruction runs.
- Code from memory that has been switched before checks the map as it is entered, so a bank
  switch only changes the map. Other code from a bank that is switched out is kept, links and
  all, for when the bank comes back.
- An access outside the plain RAM, when it is the instruction's last, calls the console's own
  read or write at the tick it happens. Other instructions that reach outside the RAM run on the
  interpreter.

Where the recompiler has no backend (32-bit ARM, or a build with `ARQ_ATR_JIT` off, for systems that
don't let a program make code), `ops/backend.c` turns the same blocks into prepared operations, which
one C function runs. It needs no memory that can be run. Each block is made twice: quick operations
that count no time until the block ends, used when all of it fits before the deadline, and careful
ones that look at the clock after every instruction. On a Cortex-A55 (32-bit, Fast) a frame takes
58-66% less time than on the interpreter for the Lynx, 22-32% for the 7800, 12-14% for the 5200 and
the computers and 6-11% for the 2600. `ARQ_ATR_BLOCKS` off leaves only the interpreter.

The files are laid out as arqGBA's are: `jit.h` is what a console sees, `jit-internal.h` and
`jit-compile.h` are shared with the backends, and the backends emit with Arqulators' encoders.

## The reference for each console

| Console | Behaves as | Second opinion | Documents |
|---|---|---|---|
| 2600 | Stella | Gopher2600 | TIA_HW_Notes (Towers), the TIA schematics, Stella Programmer's Guide |
| 5200, 400/800/XL/XE | Altirra | atari800 | Altirra Hardware Reference Manual |
| 7800 | A7800 | JS7800, Test7800 | 7800.8bitdev.org: Software Guide, A78 header, Common Emulator Development Issues |
| Lynx | Gearlynx | Felix, Holani | the Epyx hardware documents (handy-docs), lynx-tests' measured-timing guides |

## The 7800 High Score Cart

Atari's High Score Cart sits between the console and the game: a 4K ROM at `$3000` and 2K of
battery-backed RAM at `$1000`. Games call the ROM at its top (`$3FF7` status, `$3FFA` show the
table, `$3FFD` enter a score, `$3FEB` put the cart's display registers back from an interrupt), and
some homebrews read and write the RAM themselves, so arqATR's own ROM (`src/a78/hsc.s`) keeps the
same RAM layout and gives the same answers. It was written from the outside: Atari's ROM was run in
a test cartridge as a black box (what each call returns, the RAM it changes, how long it takes),
next to the game-side code that calls it. Its code was not read. The screen, the initials entry and
the owner's name entry are arqATR's own, but the screen's top follows Atari's: the game's display
list list copied until 65 lines are in (or, with none, the game's name), and a display list
interrupt on the cart's first line if the game's first has one, so the game's own handler can call
`$3FEB`.

The RAM: `$1002-$1006` hold the signature `68 83 AA 55 9C` and `$1008` the owner's name (up to 32
characters, how many at `$1028`). A directory of 69 slots fills from the top down, in four arrays:
game ID high (`$1029`) and low (`$106E`), level (`$10B3`, `$7F` for a free slot) and age (`$10F8`, 1
for the slot used last; the oldest goes when all are taken). Slot n's five records are at `$113D +
25n`: two bytes of initials (three 5-bit letters) and a 3-byte binary score, low byte first.
Entering any score but 0 copies the table's last record to `$17FA` first.

## Checks

- `sst`: every opcode of the NMOS 6502 and of three 65C02s, cycle by cycle (SingleStepTests).
- Self-checking test ROMs where they exist: lynx-tests (Lynx), Acid5200 (5200).
- Frame and sound hashes of games and test ROMs pinned once they match the reference emulator
  (`tests/<console>/`), run by `tools/check.sh`.
- `atrrun --state-check`: a state saved and loaded every frame changes nothing.
- `tools/acid800.py`: Altirra's Acid800 tests for the 8-bit computers, read off the screen, with `acid800.atr` in drive 1 as the disk the tests came from (`atrrun --disk`).
