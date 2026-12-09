# Atari 2600 / 5200 / 7800 / Lynx: reference emulators, documents and test material

Research date: 2026-12-02. Purpose: pick behavioural references and test material for a new, accuracy-first C emulator (GPL-2.0-or-later) that uses other emulators and documents only as hardware references.

## How to read this report

Each claim carries one of three confidence marks.

- **[V]** verified this session against a primary source (repository metadata or source via the GitHub API, the project's own page, or the document itself).
- **[S]** seen only in a search-result summary or a third-party page; plausible, not confirmed at the primary source.
- **[M]** from my own background knowledge, not re-checked this session. Treat as a lead to confirm.

Things I could not check at all are collected in "Not verified" at the end. Note that forums.atariage.com returned HTTP 403 to automated fetches and web.archive.org is not reachable from this environment, so every AtariAge thread below is cited by URL but was read only through search snippets.

## Corrections to the starting beliefs

| Belief | Finding |
|---|---|
| Mesen2 has a Lynx core | **Wrong.** Mesen2 `master` has cores for NES, SNES, GB, GBA, PCE, SMS, WS only [V]. A fork, Nexen (TheAnsarya/Nexen, GPL-3.0), claims a new Lynx core in its release notes [S]; quality unknown. |
| ares covers only the 2600 | **Out of date.** ares gained an Atari 5200 core (`ares/a52`, ANTIC/GTIA/POKEY, CX53 Trak-Ball) in August 2026, with ANTIC DMA timing work in October 2026 [V]. It has no 7800 or Lynx core [V]. |
| 42Bastian wrote the free Lynx boot ROM | **Probably wrong attribution.** Holani's source credits the embedded free boot ROM to Björn Spruck ("Courtesy of https://bjoern.spruck.net/lynx/"), and its README to lynxdev.atari.org [V]. 42Bastian's contribution there is the BLL uLoader. |
| The Lynx CPU is a 65SC02 without Rockwell bit ops | **Model dependent.** drhelius/lynx-tests, built from real-hardware analysis, expects RMB/SMB/BBR/BBS to be NOPs on Lynx I and to work on Lynx II [V]. |
| "ARM Thumb core" is enough for ARM carts | **Incomplete.** DPC+/CDF/CDFJ target the Harmony's ARM7TDMI (Thumb-1). ELF/ACE carts target PlusCart/UnoCart-class Cortex-M hardware: Gopher2600 implemented Thumb-2 and later FPU instructions for them [S, from its release notes]. |
| Stella's TIA came from 6502.ts | **Confirmed** [S]: Stella 5.0's TIA core is a port of Christian Speckner's 6502.ts core, itself written from Andrew Towers' notes. |
| Acid800 has a 5200 build | **Confirmed** [V]: the Acid800 1.2 archive includes Acid5200 and AcidSAP. |
| A7800 is the 7800 reference | **Still true, but stale.** Last release v5.2 is from June 2022; last repository push November 2024 [V]. A new independent emulator, Test7800, appeared in 2025 and is active [V]. |
| Stella current version | 7.0 (October 2024) is the latest GitHub release; 8.0 is in development (SDL3 port, new EFF and DEVC mappers), with a placeholder date of "Dec dd, 2026" in Changes.txt [V]. |

## CPU cores and CPU tests (shared by all four systems)

### Variants needed

| System | CPU | Notes |
|---|---|---|
| 2600 | 6507 (NMOS 6502, 13 address lines, no IRQ/NMI pins) | RDY is driven by TIA WSYNC [M]. |
| 5200, 7800 | 6502C "Sally" (NMOS 6502 plus HALT input) | ANTIC or MARIA halts the CPU for DMA [M]. |
| Lynx | 65SC02 cell inside Mikey | MAME models it as `G65SC02` with the comment "vti core, integrated in vlsi, stz, but not bbr bbs" [V]. Make the Rockwell bit instructions a per-model switch (see correction above). |

### Test suites

| Suite | URL | Covers | License | Machine-checkable |
|---|---|---|---|---|
| SingleStepTests/65x02 | https://github.com/SingleStepTests/65x02 | 10,000 single-instruction cases per opcode with per-cycle bus activity. Sets: `6502`, `nes6502`, `synertek65c02`, `rockwell65c02`, `wdc65c02` [V]. | MIT [V] | Yes: JSON initial/final state plus cycle list. |
| Klaus Dormann functional tests | https://github.com/Klaus2m5/6502_65C02_functional_tests | All documented 6502 opcodes, 65C02 extended opcodes, decimal mode, interrupt test. | GPL-3.0 [V] | Yes [M]: success is a jump-to-self at a known address. |
| Bruce Clark decimal test | http://www.6502.org/tutorials/decimal_mode.html (URL live [V]) | Exhaustive ADC/SBC decimal results and flags, NMOS and CMOS variants. | Not stated; published in a tutorial [M] | Yes [M]: ERROR byte in memory. |
| Gearlynx's JSON runner | https://github.com/drhelius/Gearlynx/tree/main/tests | Shows the SingleStepTests suite being run against a Lynx CPU core [V]. | GPL-3.0 | n/a (example harness) |

Which SingleStepTests set matches the Lynx: `synertek65c02` is described in its README as "sometimes called the 65SC02" and adds PHX/PHY/PLX/PLY, STZ, TRB, TSB and (zp) without the bit instructions [V]. Use it for Lynx I and `rockwell65c02` for Lynx II. `wdc65c02` omits STP and WAI because they do not fit the test style [V], so those need separate tests.

Two cautions on SingleStepTests. First, its README says each set was generated from an implementation that conforms to documentation and passes other tests [V]; it is not a capture from silicon, so treat the cycle-level bus traces for the CMOS sets as strong evidence, not proof. Second, the NMOS set fixes one behaviour for the unstable opcodes; I did not check which constants it uses.

Klaus Dormann's suite is GPL-3.0, which cannot be combined into a GPL-2.0-or-later source tree as code. Fetching the binaries at CI time, or keeping them as separate test data, avoids the question.

### Unstable NMOS opcodes on Sally

References: the visual6502 wiki page on ANE (https://www.nesdev.org/wiki/Visual6502wiki/6502_Opcode_8B_(XAA,_ANE), URL live [V]), masswerk's illegal-opcode write-up (https://www.masswerk.at/nowgobang/2021/6502-illegal-opcodes, URL live [V]), and the CPU chapter of the Altirra Hardware Reference Manual.

What to implement [M]: ANE and LXA with a configurable "magic" constant; SHA, SHX, SHY and TAS storing `reg & (high byte + 1)`, with the AND dropped when the CPU is paused during the instruction's address-fixup cycle. On the C64 that pause is RDY; on Sally the equivalent is HALT from ANTIC or MARIA. I did not confirm from a primary source that Sally shows the same drop, so check the Altirra manual and Acid800's CPU tests before fixing the behaviour.

---

## Atari 2600

### 1. Reference emulators

| Role | Emulator | Repo | License | Language | Timing model |
|---|---|---|---|---|---|
| **Primary** | Stella 7.0 (8.0 in development) | https://github.com/stella-emu/stella | GPL-2.0 [V] | C++ | Colour-clock-level TIA (port of 6502.ts) [S] |
| **Runner-up** | Gopher2600 v0.57.2 (August 2026) | https://github.com/JetSetIlly/Gopher2600 | GPL-3.0 [V] | Go | Colour-clock-level; README claims no known 6507/TIA/RIOT problems [V] |
| Third | ares v148 (May 2026), `ares/a26` | https://github.com/ares-emulator/ares | ISC-style [V] | C++ | Not assessed |
| Low value | MAME `a2600` | https://github.com/mamedev/mame | BSD-3/GPL-2+ per file | C++ | `tia.cpp` untouched since 2023 apart from API changes [V] |

Why Stella first: broadest mapper coverage (about 65 bankswitch types in `Bankswitch.hxx`, including DPC+, CDF, BUS, ELF, MVC, AR) [V], a TIA core with developer options for known TIA revision glitches [S], and by far the most real-hardware feedback through AtariAge.

Why Gopher2600 second: independent implementation, the best ARM-cart story (Thumb, Thumb-2, FPU, ELF relocation, DWARF debugging) [V/S], and it uses Stella as its own visual reference [V], so the two agreeing is weaker evidence than it looks. Where they disagree, real hardware reports decide.

ares: the 2600 core has grown a lot. It now has 40 board files including `dpc-plus`, `cdf`, `elf`, `movie-cart`, and August 2026 commits added AtariVox, SaveKey, KidVid, MindLink, XG-1 and QuadTari [V]. One wiki still rates it "well behind Stella and MAME" [S], which likely predates this work. Its permissive licence makes it the easiest code to read without licence worry.

### 2. Hardware documents

| Document | Author | URL | Status |
|---|---|---|---|
| Stella Programmer's Guide | Steve Wright, 1979 | http://www.atarihq.com/danb/files/stella.pdf | live [V] |
| TIA Hardware Notes (`TIA_HW_Notes.txt`) | Andrew Towers | https://www.atarihq.com/danb/files/TIA_HW_Notes.txt | live [V]; schematic-derived, the key TIA reference |
| TIA schematics | Atari | https://atariage.com/2600/archives/schematics_tia/index.html | live [V] |
| TIA technical page | Dan Boris | https://www.atarihq.com/danb/tia.shtml | live [V] |
| Cart bankswitching ("sizes.txt") | Kevin Horton | http://kevtris.org/files/sizes.txt and http://blog.kevtris.org/blogfiles/Atari%202600%20Mappers.txt | both live [V] |
| Atari 2600 Specifications | Martin Korth (nocash) | https://problemkaputt.de/2k6specs.htm | live [V] |
| Stella user and debugger docs (mapper list, TIA options) | Stella team | https://stella-emu.github.io/docs/index.html | live [V] |
| Gopher2600 docs and dev docs | JetSetIlly | https://github.com/JetSetIlly/Gopher2600-Docs/wiki and https://github.com/JetSetIlly/Gopher2600-Dev-Docs | repos exist [V] |
| DPC+ and CDF notes | Darrell Spice Jr. (SpiceWare) | https://atariage.com/forums/topic/163495-harmony-dpc-programming and blog entries linked from Gopher2600's README | cited by Gopher2600 [V]; not fetched |
| TIA model differences | AtariAge thread | https://forums.atariage.com/topic/316950-tia-differences-between-models/ | [S] |
| Transistor-level TIA | visual6502 project | — | [M]; exact URL not checked |

The alienbill.com HTML copy of the Stella Programmer's Guide timed out; use the atarihq PDF.

### 3. Test ROMs

There is no canonical self-checking TIA test suite. I looked for one and found none: Stella's repository `test/roms` holds only a `profile` directory [V], and Gopher2600's README says its collected test ROMs are not yet distributed pending permissions [V].

| Material | Where | Covers | Pass/fail |
|---|---|---|---|
| CPU suites above | — | 6507 core | Machine-checkable |
| Omegamatrix's RSYNC test | https://forums.atariage.com/topic/197621-rsync-repositioning-and-emulation/ [S] | RSYNC repositioning vs WSYNC | Visual |
| Omegamatrix's HMOVE tests (cycle 74 and others) | https://forums.atariage.com/topic/280660-hmove-variations/ [S] | Late and "illegal" HMOVE | Visual |
| New-TIA-core test thread | https://forums.atariage.com/topic/259633-testing-the-new-stella-tia-core [S] | Collected edge-case ROMs from the 6502.ts port | Visual |
| Gopher2600 `regression` package | In its repo [V] | Video/audio digest regression framework (database not shipped) | Digest-based |

Practical CI approach: run each test ROM and game for N frames headless, hash the framebuffer and audio, and pin the hashes after confirming the image against Stella and Gopher2600 (and hardware photos in the threads). Redistribution of forum-attached test ROMs is unclear; fetch them rather than committing them.

### 4. Hard cases

Behaviours to get right [M unless marked]:

- HMOVE at every CPU cycle, including late HMOVE (cycles 73 to 75), HMOVE during the visible line, and the extra motion clocks that produce the "starfield" a 1982 space shooter draws with them.
- RESPx/RESMx/RESBL timing including resets during HBLANK and during an active copy; RESMP; NUSIZ changes mid-copy.
- RSYNC (Stella once ignored it [S]).
- Playfield and score-mode timing, PF register write delays, VDELP/VDELBL latching, colour write delays (Stella has a "delayed background colour" glitch option [S]).
- Collision latches at pixel resolution; CXCLR timing.
- INPT0–3 paddle capacitor charging and the VBLANK dump bit; INPT4/5 latching.
- RIOT timer: interval change on underflow, reading INTIM at the wrap cycle, TIMINT flag behaviour (see the AtariAge thread on a 1982 maze shooter's INTIM issue, https://forums.atariage.com/topic/169798/ [S]).
- Undriven TIA data-bus bits reading the last bus value.
- TIA audio: 4-bit/5-bit polynomial counters, AUDC modes, volume-only sample playback (a 1983 shooter's speech), the two-per-scanline audio clock.
- NTSC/PAL/SECAM palettes and frame-size autodetection.
- Bus stuffing (BUS mapper) and its dependence on console/TIA electrical behaviour.

Suggested regression cases [M]: a starfield drawn with HMOVE tricks, RSYNC use [S], the DPC board, sampled voice, Supercharger loads, DPC+ and CDFJ games, a MovieCart sample, and recent ELF homebrew. Add 2600 demos that lean on HMOVE tricks.

### 5. BIOS

None for the console [M]. The Supercharger needs its own BIOS for tape loading; Stella 8.0 will load real Supercharger audio "using real Supercharger BIOS" [V], while earlier versions used a replacement stub [M].

### 6. ROM formats

- `.a26`/`.bin` are raw images with no header. Mapper detection is by size plus byte-signature heuristics plus an MD5 properties database. Stella's implementation is `src/emucore/CartDetector.cxx` [V]; use it as the behavioural description of the heuristics (hotspot access patterns such as `STA $3F`, `$1FF8` accesses, "DPC+"/"CDF" signature strings [M]).
- Stella's current type list [V]: 03E0, 0840, 0FA0, 2IN1–128IN1, 2K, 3E, 3EX, 3E+, 3F, 4A50, 4K, 4KSC, AR, BF, BFSC, BUS, CDF, CM, CTY, CV, DEVC, DF, DFSC, DPC, DPC+, E0, E7, EF, EFF, EFSC, ELF, F0, F4, F4SC, F6, F6SC, F8, F8SC, FA, FA2, FC, FE, GL, JANE, MDM, MVC, SB, TVBOY, UA, UASW, WD, WDSW, WF8, X07.
- ARM carts: DPC+, CDF/CDFJ/CDFJ+ and BUS embed an ARM7TDMI Thumb driver plus game code; Stella runs them with `Thumbulator` [V]. ELF and ACE files are for PlusCart/UnoCart; Gopher2600 handles ELF relocation (REL32, PREL31) and Thumb-2/FPU [S]. Plan two ARM profiles: ARMv4T Thumb and ARMv7-M Thumb-2.
- Supercharger: 8448-byte-per-load `.bin` images and tape audio [M]. MovieCart `.mvc` streams [V, type exists].

---

## Atari 5200

### 1. Reference emulators

| Role | Emulator | Repo / site | License | Language | Timing model |
|---|---|---|---|---|---|
| **Primary** | Altirra 4.40 (2025-12-31); 4.50 test builds in 2026 [S] | https://virtualdub.org/altirra (source archive on the page) | GPL v2 per the page [V] | C++ (Windows only) | Cycle-exact [M] |
| **Runner-up** | atari800 (latest tag `ATARI800_7_2_1`, September 2026) | https://github.com/atari800/atari800 | GPL-2.0 [V] | C | Scanline-driven with cycle-exact ANTIC/GTIA paths [M] |
| Third | ares `a52` (new, August 2026) | https://github.com/ares-emulator/ares/tree/master/ares/a52 | ISC-style [V] | C++ | Not assessed; too new to trust alone |
| Low value | MAME `a5200` (in `atari/atari400.cpp`) | https://github.com/mamedev/mame | per file | C++ | Shares the old ANTIC/GTIA devices; controller problems reported [S] |

The atari800 tag `ATARI800_7_2_1` is what the GitHub API returned for "latest release"; the jump from the 5.x numbering I knew is unexplained, so confirm it on the releases page.

Altirra is the clear choice: it is written alongside the Hardware Reference Manual and Acid800, and it emulates the 5200 as a first-class mode. Whether the Altirra licence is "GPL-2.0-only" or "or later" was not checked in the source headers; it does not matter for reference-only use.

Unvetted newcomers seen on GitHub: Prodigy75000/AnticRust (clean-room 5200 core in Rust with an HLE BIOS).

### 2. Hardware documents

| Document | Author | URL |
|---|---|---|
| Altirra Hardware Reference Manual, 2026-01-02 edition | Avery Lee | https://www.virtualdub.org/downloads/Altirra%20Hardware%20Reference%20Manual.pdf (live, 2.2 MB [V]) |
| POKEY C012294 documentation (wiki copy) | Atari | https://7800.8bitdev.org/index.php/POKEY_C012294_Documentation (cited by Test7800 [V]) |
| 5200 technical pages and schematics | Dan Boris | https://www.atarihq.com/danb/ (5200 page URL not checked) |
| Cartridge type list (`.car` types incl. 5200) | Jindroush / atarimax | https://www.atarimax.com/jindroush.atari.org/acarts.html (live [V]) |
| ANTIC C012296 and GTIA C014805 data sheets | Atari | [M]; URLs not checked |

The Altirra manual is the document to implement from: it covers ANTIC DMA cycle maps, WSYNC, GTIA priority and collision quirks, POKEY polynomial counters, timers, serial and pot scanning, and has 5200-specific sections [M for the chapter list].

### 3. Test ROMs

| Suite | URL | Covers | License | Pass/fail |
|---|---|---|---|---|
| Acid800 1.2 (includes **Acid5200** and AcidSAP), with source and symbols | https://www.virtualdub.org/downloads/Acid800-1.2.7z [V] | CPU, ANTIC, GTIA, POKEY, PIA behaviours "program-visible" on hardware; the 1.2 notes mention a DLI-after-WSYNC timing test [S] | Not stated on the page [V] | On-screen per-test results [M]; no headless output confirmed |
| CPU suites above | — | Sally core | — | Yes |

I did not download or unpack the archive, so I cannot say which tests Acid5200 contains or whether it writes a result code anywhere scrapeable. For CI, the fallback is to read the text out of screen memory or hash the final frame. Discussion thread: https://atariage.com/forums/topic/171296-acid800-an-atari-test-suite/ [S].

### 4. Hard cases

Hardware facts to build on [M]:

- Memory map: 16 KB RAM at $0000–$3FFF, GTIA at $C000, POKEY at $E800, ANTIC at $D400, 2 KB BIOS at $F800–$FFFF, cartridge at $4000–$BFFF. There is no PIA.
- ANTIC DMA: the per-mode stolen-cycle map (display list, playfield, player/missile and refresh cycles) across a 114-cycle line; WSYNC release point; DLI and VBI timing; VCOUNT; vertical and horizontal scrolling edge cases.
- GTIA: priority modes including undocumented PRIOR combinations, the GTIA modes, collision registers, player/missile positioning mid-line; on the 5200 the CONSOL output bits select the controller and enable the pots.
- POKEY: 4/5/9/17-bit polynomial counters and their phase, 1.79 MHz clocking, 16-bit linked channels, high-pass filters, two-tone mode, STIMER, serial-timer IRQs, RANDOM, and pot scanning (fast and slow scan, ALLPOT).
- Controllers: non-centring analog sticks read through POKEY pots, the 15-key keypad through POKEY's keyboard scan, top fire buttons via the BREAK/shift lines, Trak-Ball as a pot-rate device.
- 4-port versus 2-port: different BIOS revisions and controller-port wiring; a few titles are incompatible with the later BIOS or with 2-port consoles.

Suggested regression cases [M, none verified this session]: 2-port/rev A sensitivity, 40 KB bankswitching, Trak-Ball games, the keypad, two fire buttons, POKEY and raster timing, dual sticks, plus Atari 8-bit demos ported to the 5200 for ANTIC/GTIA stress.

### 5. BIOS

| File | Size | Identity | Source |
|---|---|---|---|
| `5200.rom` (4-port, original) | 2 KB | MD5 `281f20ea4320404ec820fb7ec0693b38`; CRC32 `4248d3e3` | libretro a5200 and atari800 docs [V]; atari800 `sysrom.c` [V] |
| 5200 rev A (2-port) | 2 KB | CRC32 `c2ba2613` | atari800 `sysrom.c` [V]; MD5 not found |

Both libretro cores list the BIOS as optional and fall back to the built-in Altirra kernel [V]. atari800 also probes the names `atari5200.rom`, `atar5200.rom`, `5200.bin`, `atari_5200.rom` [V].

Open replacement: Altirra's 5200 kernel, copyright 2008–2018 Avery Lee, under an all-permissive notice ("Copying and distribution of this file, with or without modification, are permitted in any medium without royalty provided the copyright notice and this notice are preserved") as carried in atari800's `src/roms/altirra_5200_os.c` [V]. That is compatible with GPL-2.0-or-later. Newer kernel builds ship in the Altirra source archive.

### 6. ROM formats

`.a52`/`.bin` are raw with no header [M]. Sizes map to layouts: 4, 8, 16 and 32 KB images mirrored into $4000–$BFFF; 16 KB images are ambiguous between the one-chip and two-chip mirroring and need a CRC database or a user choice (atari800 asks); 40 KB is a 1984 platform game's board, two banked 4 KB windows and 8 KB fixed; 64 KB to 512 KB "Super Cart" images are homebrew bankswitched. `.car` files carry a 16-byte "CART" header with a type number that includes 5200 types (see the Jindroush list above).

---

## Atari 7800

### 1. Reference emulators

| Role | Emulator | Repo | License | Language | Timing model |
|---|---|---|---|---|---|
| **Primary** | A7800 v5.2 (June 2022; last push November 2024) | https://github.com/7800-devtools/a7800 | MAME licensing (driver files BSD-3-Clause; project GPL-2+) [V/S] | C++ | Cycle-counted DMA with hole penalties and mid-scanline register updates [V, README] |
| **Runner-up** | JS7800 (latest tag 0.0.9, January 2024; repo active November 2026) | https://github.com/raz0red/js7800 | GPL-2.0 [V] | JavaScript | ProSystem base with a DMA/timing rewrite contributed by Mike Saarna; POKEY rewrite by RevEng [V] |
| Cross-check | Test7800 v0.9.0 (October 2026) | https://github.com/JetSetIlly/test7800 | GPL-3.0 [V] | Go | New MARIA; CPU/TIA/RIOT/ARM from Gopher2600; supports ELF carts; self-described experimental [V] |
| Baseline only | MAME `a7800` (0.289, July 2026) | https://github.com/mamedev/mame | BSD-3-Clause for a7800/maria [V] | C++ | A cleanup landed April 2026 [V]; a bug report against 0.252 said it lacks mid-line updates [S] |
| Avoid as reference | ProSystem / prosystem-libretro | https://github.com/libretro/prosystem-libretro | GPL-2.0 | C | Per-game hacks; the 7800 wiki advises against it [V] |

A7800 remains the reference because its DMA numbers came from logic-analyser measurements (see the MAME `a7800.cpp` and `maria.cpp` history comments crediting Saarna and Tuccitto [V]) and because JS7800 imports its accuracy work. Its age is the risk: newer cart hardware should be cross-checked against JS7800 and Test7800. FPGA cores are a further cross-check: MiSTer-devel/Atari7800_MiSTer exists [S].

JS7800's feature list, useful as a checklist [V]: XM, YM2151, banksets, SOUPER, POKEY with filter, cycle stretch on TIA/RIOT/MARIA access, "Bankset Tests" and an "XM memory test" in its default cart list.

### 2. Hardware documents

| Document | Author | URL |
|---|---|---|
| 7800 Software Guide (community-updated Atari/GCC document) | Atari/GCC, wiki editors | https://7800.8bitdev.org/index.php/7800_Software_Guide (live [V]) |
| Common Emulator Development Issues | 7800 wiki | https://7800.8bitdev.org/index.php/Common_Emulator_Development_Issues [V] |
| A78 Header Specification | 7800 wiki | https://7800.8bitdev.org/index.php/A78_Header_Specification [V] |
| Bankswitching guide | 7800 wiki | https://7800.8bitdev.org/index.php/ATARI_7800_BANKSWITCHING_GUIDE (live [V]) |
| 7800 Hardware Facts (measurements) | AtariAge thread | https://forums.atariage.com/topic/224025-7800-hardware-facts [S] |
| MARIA DMA cycles | AtariAge thread | https://forums.atariage.com/topic/343425-maria-dma-cycles/ [S] |
| MARIA silicon bug | AtariAge thread | https://forums.atariage.com/topic/215357-i-found-a-maria-silicon-bug/ [S] |
| Old `.a78` format primer | AtariAge thread | https://forums.atariage.com/topic/333208-old-world-a78-format-10-31-primer/ (cited by Test7800 [V]) |
| 7800 technical page, schematics | Dan Boris | https://www.atarihq.com/danb/a7800.shtml (live [V]; the two PDF names I guessed were 404) |
| Original tech doc | Atari | https://www.atariage.com/7800/archives/tech_doc.txt [S] |
| Historic documents index | 7800 wiki | https://7800.8bitdev.org/index.php?title=Historic_Documents [V] |
| QuadTari guide | — | https://www.bitethechili.com/quadtari/devGuide.md (cited by Test7800 [V]) |

Timing figures from the Software Guide, extracted by an automated reader and worth re-reading on the page before coding [V with that caveat]:

- Clocks: MARIA 7.16 MHz; Sally 1.79 MHz (4 MARIA cycles per CPU cycle); 1.19 MHz (6 MARIA cycles) on TIA and RIOT accesses. A line is 454 MARIA cycles, 113.5 CPU cycles.
- DMA starts 28 MARIA cycles (7 CPU cycles) into the line. Halt and release align to CPU cycle boundaries, costing up to 3 extra MARIA cycles, or up to 5 during a slow access.
- Start-up plus shutdown: 16 MARIA cycles on ordinary lines, 24 on the last line of a zone. 4-byte header 8, 5-byte header 10. Direct graphics 3 per byte; indirect 6 (one-byte characters) or 9 (two-byte). Objects in a DMA hole still cost 3, 6 or 9. First DMA of a frame costs 8 more.
- DLI: no DMA cost; NMI is raised when DMA ends on the last line of the zone.
- WSYNC halts on the write cycle; a write in the last cycles of a line lands on the next line.

MAME's `maria.cpp` records "Last Line DMA value corrected to 6" relative to other lines [V], consistent with 24 versus 16 plus rounding. The holey-DMA cost was disputed in the Hardware Facts thread (3 cycles versus the GCC document's 0) [S]; the wiki now lists non-zero costs.

### 3. Test ROMs

| Material | URL | Covers | Pass/fail |
|---|---|---|---|
| 7800 Utility Cart (beta) | https://7800.8bitdev.org/images/5/57/7800utilitycart.beta.zip (linked from the wiki's Emulators and Tools page [V]) | System info, joystick, colour bars, internal and external RAM, sound chips, AtariVox and HSC management | Interactive, visual |
| RevEng's DMA test ROM (two "DMA hole" tests) | Mentioned in the Software Guide thread https://forums.atariage.com/topic/222380-7800-software-guide-updated/page/2/ [S] | DMA penalties | Visual; **file location not found** |
| DMA bar test in "Hardware Facts" | thread above [S] | Bar length proportional to DMA per zone | Visual |
| Atari 7800 Diagnostic Cartridge | https://pages.cs.wisc.edu/~harvey/7800/diag.html [S] | Official diagnostic; BupSystem's author used it for MARIA timing [S] | Visual |
| JS7800 bundled tests | In JS7800's default cart list [V] | Banksets, XM memory | Visual |
| A7800 `a7800dev`/`a7800pdev` targets | A7800 README [V] | Displays DMA usage per scanline, useful for comparing your DMA accounting | Visual |

No self-checking 7800 suite turned up. The Common Emulator Development Issues page is in effect the regression specification, using commercial games. Redistribution terms for the test ROMs are unstated.

### 4. Hard cases

From the wiki's Common Emulator Development Issues page [V]:

| Kind of game | What it exposes |
|---|---|
| Heavy DMA (horizon lines, busy screens) | DMA penalties and timing; TIA address space must float |
| Display lists ended by a non-zero byte | MARIA ignores bits 7 and 5 of the terminator, so test `!(value & 0x5F)` |
| SuperGame boards | Bankswitch hotspot must decode across $8000–$BFFF |
| Two-button games | RIOT two-button handling and default RIOT state |
| A cartridge that starts racing the beam | First frame must start in VBLANK; SWCHA must update more than once a frame |
| Games reading undriven bits | Undriven TIA bits must reflect the last bus byte |
| A prototype with a start-up race | Sensitive to initial beam position |
| 320-mode games | Composite artifacting in 320 modes |
| POKEY games | POKEY RANDOM; cycle-accurate POKEY: 16-bit joined channels, 1.79 MHz clocking, two-tone, filters |
| Water effects | Header-read DMA penalty [S] |

Further behaviours [M unless marked]: Kangaroo mode and colour-burst kill (CTRL), 160A/B and 320A/B/C/D decoding, the border colour bit, line-RAM double buffering, MSTAT VBLANK, INPTCTRL lock sequence and the BIOS-to-cart handover, 2600 mode entry, TIA audio mixed with POKEY/YM2151/Covox, the BIOS cartridge signature check on NTSC, High Score Cart RAM/ROM at $1000–$3FFF, AtariVox/SaveKey, XM (POKEY, YM2151, extra RAM, control register), BupChip, SOUPER, banksets (separate ROM views for Sally and MARIA), POKEY at $450, $440, $800 and $4000.

### 5. BIOS

| File | Size | Identity | Source |
|---|---|---|---|
| NTSC: `7800 BIOS (U).rom` (MAME `7800.u7`) | 4 KB | MD5 `0763f1ffb006ddbe32e52d497ee848ae`; CRC32 `5d13730c`; SHA-1 `d9d134bb6b36907c615a594cc7688f7bfcef5b43` | libretro ProSystem docs [V]; MAME [V] |
| PAL: `7800 BIOS (E).rom` (MAME `c300558-001b.u7`) | 16 KB | CRC32 `d5b61170`; SHA-1 `5a140136a16d1d83e4ff32a19409ca376a8df874`; MD5 `397bb566584be7b9764e7a68974c4263` | MAME [V]; MD5 and libretro filename [M] |
| Prototype with a built-in game (`c300558-001a.u7`) | 16 KB | CRC32 `a0e10edf` | MAME [V] |

The BIOS is optional in ProSystem and A7800 [V]. The pairing of the MD5 and CRC for the NTSC file comes from two sources and was not checked against an actual file.

Open replacement: 7800OpenBIOS by Mike Saarna, https://github.com/7800-devtools/7800OpenBIOS. The BIOS source is CC0; the bundled game is not and may be distributed only as part of the BIOS [V]. Building without the game blobs gives a CC0 BIOS; I did not check that the build supports that.

### 6. ROM formats

`.a78`: 128-byte header, fields per the wiki specification [V]:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | Header version (current 4; use 3 when no v4 feature is needed) |
| 1 | 16 | `ATARI7800` magic text |
| 17 | 32 | Title |
| 49 | 4 | ROM size without header |
| 53 | 2 | Cart type bits |
| 55, 56 | 1 each | Controller 1 and 2 type |
| 57 | 1 | TV type: bit 0 PAL, bit 1 composite, bit 2 multi-region |
| 58 | 1 | Save device: bit 0 HSC, bit 1 SaveKey/AtariVox |
| 63 | 1 | Slot passthrough: bit 0 XM |
| 64 | 1 | v4 mapper: 0 linear, 1 SuperGame, 2 Activision, 3 Absolute, 4 Souper |
| 65 | 1 | v4 mapper options (bit 7 bankset ROM; low bits select what sits at $4000) |
| 66 | 2 | v4 audio: bits 0–2 POKEY location ($440, $450, both, $800, $4000), bit 3 YM2151 at $460, bit 4 Covox at $430, bit 5 ADPCM stream at $420 |
| 68 | 2 | v4 interrupt sources: POKEY 1, POKEY 2, YM2151 |
| 100 | 28 | `ACTUAL CART DATA STARTS HERE` |

Cart type bits 0–15 [V]: POKEY $4000; SuperGame bankswitched; SuperGame RAM at $4000; ROM at $4000; bank 6 at $4000; banked RAM; POKEY $450; mirror RAM at $4000; Activision; Absolute; POKEY $440; YM2151 $460/$461; Souper; banksets; halt banked RAM; POKEY $800.

Controller codes [V]: 0 none, 1 7800 joystick, 2 lightgun, 3 paddle, 4 Trak-Ball, 5 2600 joystick, 6 driving, 7 keypad, 8 ST mouse, 9 Amiga mouse, 10 AtariVox/SaveKey, 11 SNES2Atari, 12 Mega7800.

v4 fields take precedence over the v3 equivalents [V]. Multi-byte fields are big-endian [M]; the page does not say. The wiki page does not describe v1/v2 layouts; the "old world" primer thread does. BupChip does not appear in the header fields the reader extracted, so check how JS7800 detects it. Headerless `.bin` images need a CRC/MD5 database (ProSystem's is the common one [M]).

---

## Atari Lynx

### 1. Reference emulators

| Role | Emulator | Repo | License | Language | Timing model |
|---|---|---|---|---|---|
| **Primary** | Gearlynx 1.2.41 (2026-11-29) | https://github.com/drhelius/Gearlynx | GPL-3.0 [V] | C++ | Self-described "very accurate"; timing model validated with logic-analyser captures [V]; cycle granularity not stated |
| **Runner-up** | Felix v0.6.4 (April 2025) | https://github.com/laoo/Felix | MIT [V] | C++ (Windows only) | Described as cycle-exact [S] |
| Third | Holani (library; holani-retro 1.0.0, August 2026) | https://github.com/LLeny/holani | GPL-3.0 [V] | Rust | "Cycle-stepped" [V] |
| Legacy | Handy, Mednafen/Beetle Lynx, libretro-handy | https://github.com/libretro/libretro-handy | zlib-style [M] | C++ | Instruction-stepped; known inaccuracies |
| Low value | MAME `lynx` | https://github.com/mamedev/mame | GPL-2.0+ [V] | C++ | TODO list: ComLynx missing, timings unverified, no EEPROM, no Lynx II ROM [V] |

Gearlynx is first because its author publishes the hardware tests and four measured-timing guides alongside it, it is the most actively developed (commits the day of this report [V]), it models Lynx I versus Lynx II, and it covers ComLynx, EEPROM, AUDIN banking and LNX2 headers [V]. Felix is the best second opinion: MIT-licensed, written with the homebrew toolchain authors' involvement (42Bastian keeps a fork [V]), and the emulator developers used before Gearlynx existed.

Other unvetted projects seen: ScientificBrad/ReaLynx (clean-room C#), szTheory/lynxplosion, Nexen's Lynx core. MiSTer-devel/AtariLynx_MiSTer is an HDL implementation worth reading for bus timing [S].

### 2. Hardware documents

| Document | Author | URL |
|---|---|---|
| Epyx "Handy" development kit binder: 600 dpi scans plus OCR Markdown (`howard-hardware.md`, `handyrom-specification.md`, `cartridge-boot.md`, release notes) | Epyx (Dave Needle, R. J. Mical et al.) | https://github.com/AtariLynx/handy-docs (fork: https://github.com/42Bastian/handy-docs) [V] |
| Handy Amiga SDK diskettes | Epyx | https://github.com/AtariLynx/handy-amiga (live [V]) |
| Lynx developer documentation, HTML edition | Epyx/Atari, HTML by the monlynx.de maintainer | https://www.monlynx.de/lynx/lynxdoc.html and https://www.monlynx.de/lynx/hardware.html (both live [V]) |
| CPU Page Mode Guide | drhelius | https://github.com/drhelius/lynx-tests/blob/main/lynx-page-mode.md [V] |
| Timer Guide | drhelius | https://github.com/drhelius/lynx-tests/blob/main/lynx-timers.md [V] |
| Video Timing Guide | drhelius | https://github.com/drhelius/lynx-tests/blob/main/lynx-video-timing.md [V] |
| Sprite Performance Guide | drhelius | https://github.com/drhelius/lynx-tests/blob/main/lynx-sprite-performance.md [V] |
| BLL, lyxass, demos | 42Bastian Schick | https://github.com/42Bastian/new_bll (Apache-2.0), https://github.com/42Bastian/lynx_hacking (Apache-2.0) [V] |
| Lynx development wiki | community | https://atarilynxdev.net/doku.php (live [V]) |
| cc65 Lynx notes (header, EEPROM, block sizes) | cc65 team | https://cc65.github.io/doc/lynx.html [S] |

No Mikey or Suzy internal schematics or decap material turned up; a 2018 AtariAge thread asking for them (https://forums.atariage.com/topic/279417-mikeysuzy-schematics/) suggests none is public [S]. The drhelius guides are the nearest thing to measured ground truth.

Frame timing from the Video Timing Guide [V]: Timer 0 backup 158 gives a 159 µs line; Timer 2 backup 104 gives 105 lines (102 visible plus 3 VBlank); 16.695 ms per frame, about 59.90 Hz. One line is 2544 ticks of the 16 MHz clock, with the 1920-tick active transfer at the end of the line. DISPADR's low two bits are masked. Games reprogram these timers for other rates (50, 60, 75 Hz), so the frame rate is variable by design.

### 3. Test ROMs

| Suite | URL | Covers | License | Pass/fail |
|---|---|---|---|---|
| **Lynx Hardware Tests** v1.4.9 (August 2026) | https://github.com/drhelius/lynx-tests (releases carry a zip of built `.lnx` files) | 18 suites: audio, audio2, cpu, math, memio, page-mode, sdoneack, sprites1–5, timers, timers2, uart, uart2, uart3 (loopback), uart4 (two consoles), plus the interactive refresh-rate tool [V] | MIT [V] | Each test compares result bytes to expected values in the ROM and prints a status per test with raw diagnostic bytes [V] |
| 42Bastian demos and BLL samples | repos above | Real-world exercise of sprites, timers, audio | Apache-2.0 | Visual |
| CPU suites | see CPU section | 65SC02 core | — | Yes |

Headless use: results live in a `g_results` array checked against `k_expected_results` in each `main.c` [V]. A CI harness can either hash the final frame or read `g_results` using the symbol address from the cc65 map file; the second needs a build from source. Several expectations accept more than one value or a range (hardware variance, Lynx I versus II) [V]. uart4 needs two linked instances. Being MIT-licensed, the built ROMs can be vendored.

### 4. Hard cases

Drawn from the lynx-tests suite list [V], which doubles as an implementer's checklist:

- CPU: one-cycle interrupt delay after CLI; D flag cleared on interrupt entry; two-byte BRK; fixed JMP (ind); reserved-opcode NOP lengths; one-byte reserved NOPs not sampling IRQ; "page mode" (MAPCTL bit 7) changing fetch timing.
- Mikey timers: shared prescaler phase, enable-order effects, live CNT and prescaler rewrites, one-shot and reload DONE behaviour, RESET_DONE, linking (including audio channel to timer and timer to audio), per-register read/write arbitration timing.
- Audio: LFSR feedback taps, integrate mode, clipping, live reconfiguration, zero volume.
- Suzy math: accumulate, signed multiply with the retained sign latch, the $8000 bug, divide by zero, operation latency.
- Suzy sprites: literal and packed data at 1–4 bpp, scaling, stretch and tilt accumulators, clipping and "super clipping", all eight sprite types with collision buffer and depository semantics, linked SCBs, drawing under display DMA contention.
- SDONEACK/CPUSLEEP handshake, SUZYBUSEN, sleeping with a pending IRQ.
- UART/ComLynx: frame timing at four baud rates, TXRDY/TXEMPTY, break, parity as ninth bit, overrun, level-sensitive IRQ, self-echo on the shared open-collector wire, collisions between consoles.
- Register mirrors and colour-register widths.

Additional areas [M]: cartridge addressing through the shift-register strobe and ripple counter with AUDIN as an extra bank bit; EEPROM types 93C46 to 93C86 on the cart; the boot ROM's header decryption; LCD rotation and left-handed flip; the sprite-engine "shadow" bug (MAME's comment describes the missing inverter on the E pen [V]).

Named titles: I keep none here. One cartridge's protection SCB is reproduced in sprites2 test 8 [V]. Worth trying [M]: games that use ComLynx, EEPROM saves, heavy sprite scaling, plus 42Bastian's demos and recent homebrew.

### 5. BIOS

| File | Size | Identity | Source |
|---|---|---|---|
| `lynxboot.img` | 512 bytes | MD5 `fcd403db69f54290b51035d82f835e7b` | libretro Gearlynx docs: required for that core [V] |
| MAME `lynxa.bin` ("alternate rom save") | 512 bytes | CRC32 `0d973c9d`; SHA-1 `e4ed47fae31693e016b081c6bda48da5b70d7ccb` | MAME, flagged BAD_DUMP [V] |
| MAME `lynx.bin` ("rom save") | 512 bytes | CRC32 `e1ffecb6`; SHA-1 `de60f2263851bbe10e5801ef8f6c357a4bc077e6` | MAME, flagged BAD_DUMP [V] |
| Lynx II ROM | — | Not dumped according to MAME [V] | |

I believe `lynxboot.img` with that MD5 is the same image as MAME's `lynxa.bin` [M]; I did not confirm the MD5-to-CRC pairing. Emulator behaviour differs: Gearlynx requires the ROM, Handy and Mednafen use it only for the boot animation, and Holani does not need it [S, Recalbox wiki].

Open replacement: Holani embeds a 512-byte "Free Lynx Boot Rom", credited to Björn Spruck's site in the source and to lynxdev.atari.org in the README [V]. **Its licence is not stated in Holani and the author's page returned 404**, so the terms need to be established before bundling it in a GPL-2.0-or-later project. A 2012 AtariAge thread describes a replacement ROM aimed at loading commercial games without being an identical copy (https://forums.atariage.com/topic/192912-replacement-testers-wanted/ [S]); that may be the same work. Writing your own is feasible: the job is to set up Mikey/Suzy, read and decrypt the cartridge's first-stage loader, and jump to it.

### 6. ROM formats

- **`.lnx`**: 64-byte header then raw cart data. Layout [M, consistent with the cc65 `exehdr.s` summary [S]]: `"LYNX"` (4); bank 0 page size, u16 LE (bytes 4–5); bank 1 page size (6–7); version (8–9); cart name (32); manufacturer (16); rotation (1: 0 none, 1 left, 2 right); AUDIN used (1); EEPROM (byte 60: 0 none, 1–5 for 93C46, 93C56, 93C66, 93C76, 93C86, with flag bits for SD-saved EEPROM and 8-bit organisation); 3 spare bytes. Page sizes of 512, 1024 and 2048 bytes correspond to 128, 256 and 512 KB carts [S].
- **LNX2**: Gearlynx parses a second header variant with per-bank descriptor bytes (bank type in the top two bits) and treats such files as authoritative over its game database [V]. I found no written specification; Gearlynx's `media.cpp` is the reference.
- **`.lyx`**: headerless raw cart image; page size inferred from file size; rotation, EEPROM and AUDIN must come from a database (Gearlynx ships one in `game_db.h` [V]).
- **`.o`** (BS93): homebrew executable with a 10-byte header: `$80 $08`, load address, length, then `"BS93"` [M; Gearlynx validates the magic, the "BS93" string and the size field [V]]. Load into RAM and jump; no cart.
- Headerless Lynx dumps need converting or a database lookup for Handy-derived cores [S].

---

## Cross-cutting recommendations

1. Build the CPU first against SingleStepTests with per-cycle bus checking, then Dormann and Clark. One NMOS core serves 6507 and Sally (add HALT/RDY); one CMOS core serves the Lynx with a model switch for the Rockwell bit instructions.
2. Share TIA between the 2600 and 7800, RIOT likewise, and POKEY between the 5200 and 7800 carts. The Altirra manual and Acid5200 then validate POKEY for both.
3. For the two systems without self-checking suites (2600, 7800), build a frame-and-audio hash harness early and pin hashes only after comparing images with two reference emulators.
4. Licence hygiene for bundled blobs: the Altirra 5200 kernel is safe (all-permissive); 7800OpenBIOS is CC0 without its bundled game; the free Lynx boot ROM is unresolved.

## Not verified

- Anything on forums.atariage.com beyond search snippets, including the location of RevEng's DMA test ROM and the HMOVE/RSYNC test attachments.
- The contents of the Acid800 1.2 archive: which tests Acid5200 includes, its licence, and whether results can be read without the screen.
- Whether Altirra passes Acid5200, and whether atari800 or ares do.
- The free Lynx boot ROM's licence and current download location.
- A verified list of Lynx, 2600 and 5200 regression cases.
- Sally's behaviour for SHA/SHX/SHY/TAS when HALT falls in the instruction.
- The constants SingleStepTests uses for ANE and LXA.
- MD5 values marked [M] (7800 PAL BIOS), the 5200 rev A MD5, and the MD5-to-CRC pairings for the NTSC 7800 BIOS and `lynxboot.img`.
- Whether Gearlynx is cycle-stepped or instruction-stepped with sub-instruction timing.
- The quality of ares' new 5200 core, Nexen's Lynx core, and the other unvetted projects named.
- The atari800 "7.2.1" version number.
- ELF cart details (ARM profile, how library calls are resolved); read Gopher2600's ARM7TDMI wiki page and Stella's `CartELF.cxx`.
- The `.lnx` header byte offsets after the version field and the BS93 field endianness.

## Source list

Repositories (metadata and files read through the GitHub API): stella-emu/stella, JetSetIlly/Gopher2600, JetSetIlly/test7800, ares-emulator/ares, mamedev/mame, atari800/atari800, 7800-devtools/a7800, 7800-devtools/7800OpenBIOS, raz0red/js7800, drhelius/Gearlynx, drhelius/lynx-tests, LLeny/holani, laoo/Felix, SourMesen/Mesen2, TheAnsarya/Nexen, 42Bastian/handy-docs, 42Bastian/new_bll, SingleStepTests/65x02, Klaus2m5/6502_65C02_functional_tests.

Pages fetched: https://virtualdub.org/altirra, https://7800.8bitdev.org/index.php/A78_Header_Specification, https://7800.8bitdev.org/index.php/Common_Emulator_Development_Issues, https://7800.8bitdev.org/index.php/7800_Software_Guide, https://7800.8bitdev.org/index.php?title=Emulators_and_Tools, https://docs.libretro.com/library/prosystem/, https://docs.libretro.com/library/a5200/, https://docs.libretro.com/library/atari800/, https://docs.libretro.com/library/gearlynx/.

## Building the reference emulators for the checks

- **Stella and Gearlynx:** their libretro cores, built as they come (Stella with g++-13).
- **atari800 (5200):** libretro-atari800, `make`. `tools/compare.py` runs it through `retrorun`
  with the 5200 joystick device (`--device 0 0x201`); its picture is wider and taller than
  arqATR's, which the comparison lines up by the pictures' outlines.
- **A7800 v5.2 (7800):** MAME-based, headless through a Lua script (`tools/a7800cmp.py`), PAL
  games on its `a7800p` system. Building it with GCC 12 and Python 3.12 took:
  - `.tostring()` to `.tobytes()` and file mode `'rU'` to `'r'` in its Python build scripts;
  - a space in genie's `max_args` (`$1 $(_args)`) for GNU Make 4.3;
  - sol2's three `stack::push<const charN_t*>` calls in `stack_push.hpp` made `pusher<...>{}.push`;
  - `<string>`, `<cstdint>`, `<cstring>`, `<limits>`, `<memory>` and `<stdexcept>` force-included
    in C++ files (with `PRECOMPILE=0`, as a force-included header stops the precompiled one);
  - without SDL_ttf and fontconfig headers: the SDL font module and `FcInit`/`FcFini` left out;
  - `NO_USE_MIDI=1`, and SDL, GL and Xinerama found through a private `pkg-config` file and
    library links where only their runtime libraries were installed.
