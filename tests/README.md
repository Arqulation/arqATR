# Tests

## The CPU

`sst nmos|cmos|rockwell|wdc <folder> [opcodes to skip]` runs Tom Harte's
[SingleStepTests](https://github.com/SingleStepTests/65x02) (MIT), one JSON file per opcode from
the set's `v1` folder:

```sh
sst nmos 6502 02 12 22 32 42 52 62 72 92 b2 d2 f2   # the 2600's, 5200's and 7800's CPU; the jam opcodes left out
sst cmos synertek65c02                               # the Lynx's
sst rockwell rockwell65c02                           # with the bit instructions (Lynx II)
sst wdc wdc65c02 cb db                               # WAI and STP have no tests
```

All four pass in full.

`cputest [programs] [first seed] [ticks between comparisons]` runs random programs on the interpreter
and in blocks, with whichever backend the build has, and compares registers, memory, the clock and
every I/O access. The programs change their own code, switch banks and are interrupted; the memory
is laid out as one of eight made-up consoles'. It stops at the fifth that differs. About one in 3,000
does, always one with the Lynx's cheaper fetches, by a tick.
