#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""asm6502.py source.s out.bin [--c out.inc]: a small two-pass 6502 assembler for the ROMs arqATR
builds into itself. One statement a line: `label:`, `name = expression`, an instruction, or one of
.org address, .byte/.word values, .text "string" (through the .charmap), .charmap "chars", first,
.res count[, fill], .align n[, fill], .assert expression, "message", .include "file".
Expressions: $hex, %binary, decimal, 'c', labels, * (here), + - * / & | ^ << >> == != and unary
< (low byte), > (high byte), -, ~, with parentheses. Labels starting with @ belong to the last
label without one. The output runs from the first .org to the end of what was assembled."""
import os
import re
import sys

OPCODES = {
    'adc': {'imm': 0x69, 'zp': 0x65, 'zpx': 0x75, 'abs': 0x6D, 'absx': 0x7D, 'absy': 0x79, 'indx': 0x61, 'indy': 0x71},
    'and': {'imm': 0x29, 'zp': 0x25, 'zpx': 0x35, 'abs': 0x2D, 'absx': 0x3D, 'absy': 0x39, 'indx': 0x21, 'indy': 0x31},
    'asl': {'acc': 0x0A, 'zp': 0x06, 'zpx': 0x16, 'abs': 0x0E, 'absx': 0x1E},
    'bit': {'zp': 0x24, 'abs': 0x2C},
    'brk': {'imp': 0x00},
    'clc': {'imp': 0x18}, 'cld': {'imp': 0xD8}, 'cli': {'imp': 0x58}, 'clv': {'imp': 0xB8},
    'cmp': {'imm': 0xC9, 'zp': 0xC5, 'zpx': 0xD5, 'abs': 0xCD, 'absx': 0xDD, 'absy': 0xD9, 'indx': 0xC1, 'indy': 0xD1},
    'cpx': {'imm': 0xE0, 'zp': 0xE4, 'abs': 0xEC},
    'cpy': {'imm': 0xC0, 'zp': 0xC4, 'abs': 0xCC},
    'dec': {'zp': 0xC6, 'zpx': 0xD6, 'abs': 0xCE, 'absx': 0xDE},
    'dex': {'imp': 0xCA}, 'dey': {'imp': 0x88},
    'eor': {'imm': 0x49, 'zp': 0x45, 'zpx': 0x55, 'abs': 0x4D, 'absx': 0x5D, 'absy': 0x59, 'indx': 0x41, 'indy': 0x51},
    'inc': {'zp': 0xE6, 'zpx': 0xF6, 'abs': 0xEE, 'absx': 0xFE},
    'inx': {'imp': 0xE8}, 'iny': {'imp': 0xC8},
    'jmp': {'abs': 0x4C, 'ind': 0x6C},
    'jsr': {'abs': 0x20},
    'lda': {'imm': 0xA9, 'zp': 0xA5, 'zpx': 0xB5, 'abs': 0xAD, 'absx': 0xBD, 'absy': 0xB9, 'indx': 0xA1, 'indy': 0xB1},
    'ldx': {'imm': 0xA2, 'zp': 0xA6, 'zpy': 0xB6, 'abs': 0xAE, 'absy': 0xBE},
    'ldy': {'imm': 0xA0, 'zp': 0xA4, 'zpx': 0xB4, 'abs': 0xAC, 'absx': 0xBC},
    'lsr': {'acc': 0x4A, 'zp': 0x46, 'zpx': 0x56, 'abs': 0x4E, 'absx': 0x5E},
    'nop': {'imp': 0xEA},
    'ora': {'imm': 0x09, 'zp': 0x05, 'zpx': 0x15, 'abs': 0x0D, 'absx': 0x1D, 'absy': 0x19, 'indx': 0x01, 'indy': 0x11},
    'pha': {'imp': 0x48}, 'php': {'imp': 0x08}, 'pla': {'imp': 0x68}, 'plp': {'imp': 0x28},
    'rol': {'acc': 0x2A, 'zp': 0x26, 'zpx': 0x36, 'abs': 0x2E, 'absx': 0x3E},
    'ror': {'acc': 0x6A, 'zp': 0x66, 'zpx': 0x76, 'abs': 0x6E, 'absx': 0x7E},
    'rti': {'imp': 0x40}, 'rts': {'imp': 0x60},
    'sbc': {'imm': 0xE9, 'zp': 0xE5, 'zpx': 0xF5, 'abs': 0xED, 'absx': 0xFD, 'absy': 0xF9, 'indx': 0xE1, 'indy': 0xF1},
    'sec': {'imp': 0x38}, 'sed': {'imp': 0xF8}, 'sei': {'imp': 0x78},
    'sta': {'zp': 0x85, 'zpx': 0x95, 'abs': 0x8D, 'absx': 0x9D, 'absy': 0x99, 'indx': 0x81, 'indy': 0x91},
    'stx': {'zp': 0x86, 'zpy': 0x96, 'abs': 0x8E},
    'sty': {'zp': 0x84, 'zpx': 0x94, 'abs': 0x8C},
    'tax': {'imp': 0xAA}, 'tay': {'imp': 0xA8}, 'tsx': {'imp': 0xBA}, 'txa': {'imp': 0x8A}, 'txs': {'imp': 0x9A},
    'tya': {'imp': 0x98},
}
BRANCHES = {'bcc': 0x90, 'bcs': 0xB0, 'beq': 0xF0, 'bmi': 0x30, 'bne': 0xD0, 'bpl': 0x10, 'bvc': 0x50, 'bvs': 0x70}
SIZES = {'imp': 1, 'acc': 1, 'imm': 2, 'zp': 2, 'zpx': 2, 'zpy': 2, 'indx': 2, 'indy': 2, 'abs': 3, 'absx': 3,
         'absy': 3, 'ind': 3}


class Error(Exception):
    pass


class Assembler:
    def __init__(self):
        self.symbols = {}
        self.charmap = {}
        # Pass one's choice of zero page or absolute for each instruction, kept in pass two
        self.wide = {}

    def value(self, text, final):
        tokens = re.findall(r"\$[0-9A-Fa-f]+|%[01]+|\d+|'.'|@?[A-Za-z_][A-Za-z0-9_.]*|<<|>>|==|!=|[-+*/&|^~<>()]", text)
        if ''.join(tokens) != re.sub(r'\s+', '', text):
            raise Error('bad expression: ' + text)
        self.tokens, self.at, self.strict = tokens, 0, final
        v = self.binary(0)
        if self.at != len(tokens):
            raise Error('bad expression: ' + text)
        return v

    LEVELS = [['==', '!='], ['|'], ['^'], ['&'], ['<<', '>>'], ['+', '-'], ['*', '/']]

    def binary(self, level):
        if level == len(self.LEVELS):
            return self.unary()
        v = self.binary(level + 1)
        while self.at < len(self.tokens) and self.tokens[self.at] in self.LEVELS[level]:
            op = self.tokens[self.at]
            self.at += 1
            w = self.binary(level + 1)
            if v is None or w is None:
                v = None
            else:
                v = {'==': int(v == w), '!=': int(v != w), '|': v | w, '^': v ^ w, '&': v & w, '<<': v << w, '>>': v >> w, '+': v + w, '-': v - w,
                     '*': v * w, '/': v // w if w else 0}[op]
        return v

    def unary(self):
        if self.at >= len(self.tokens):
            raise Error('expression ends early')
        t = self.tokens[self.at]
        self.at += 1
        if t in ('<', '>', '-', '~'):
            v = self.unary()
            return None if v is None else {'<': v & 0xFF, '>': (v >> 8) & 0xFF, '-': -v, '~': ~v}[t]
        if t == '(':
            v = self.binary(0)
            if self.at >= len(self.tokens) or self.tokens[self.at] != ')':
                raise Error('missing )')
            self.at += 1
            return v
        if t == '*':
            return self.pc
        if t[0] == '$':
            return int(t[1:], 16)
        if t[0] == '%':
            return int(t[1:], 2)
        if t[0] == "'":
            return ord(t[1])
        if t[0].isdigit():
            return int(t)
        name = self.scope + t if t[0] == '@' else t
        if name in self.symbols:
            return self.symbols[name]
        if self.strict:
            raise Error('unknown symbol ' + t)
        return None

    def operand(self, mnemonic, text):
        modes = OPCODES[mnemonic]
        text = text.strip()
        if not text:
            return ('imp' if 'imp' in modes else 'acc'), None
        if text.lower() == 'a' and 'acc' in modes:
            return 'acc', None
        if text[0] == '#':
            return 'imm', text[1:]
        m = re.fullmatch(r'\((.*),\s*[xX]\s*\)', text)
        if m:
            return 'indx', m.group(1)
        m = re.fullmatch(r'\((.*)\)\s*,\s*[yY]', text)
        if m:
            return 'indy', m.group(1)
        m = re.fullmatch(r'\((.*)\)', text)
        if m and 'ind' in modes:
            return 'ind', m.group(1)
        m = re.fullmatch(r'(.*),\s*([xXyY])', text)
        if m:
            return 'abs' + m.group(2).lower(), m.group(1)
        return 'abs', text

    def instruction(self, key, mnemonic, text):
        if mnemonic in BRANCHES:
            target = self.value(text, self.final)
            if target is None:
                return [BRANCHES[mnemonic], 0]
            offset = target - (self.pc + 2)
            if self.final and not -128 <= offset <= 127:
                raise Error('branch out of range')
            return [BRANCHES[mnemonic], offset & 0xFF]
        mode, expr = self.operand(mnemonic, text)
        modes = OPCODES[mnemonic]
        v = self.value(expr, self.final) if expr is not None else None
        if mode in ('abs', 'absx', 'absy'):
            short = {'abs': 'zp', 'absx': 'zpx', 'absy': 'zpy'}[mode]
            if key not in self.wide:
                self.wide[key] = v is None or not 0 <= v < 256 or short not in modes
            if not self.wide[key]:
                mode = short
        if mode not in modes:
            raise Error('%s has no %s mode' % (mnemonic, mode))
        out = [modes[mode]]
        size = SIZES[mode]
        v = v or 0
        if mode == 'imm' and self.final and not -128 <= v < 256:
            raise Error('immediate out of range')
        if size == 2:
            out.append(v & 0xFF)
        elif size == 3:
            out += [v & 0xFF, (v >> 8) & 0xFF]
        return out

    def strings(self, text):
        # Splits a directive's arguments at commas outside quotes
        parts, cur, quote = [], '', False
        for c in text:
            if c == '"':
                quote = not quote
            if c == ',' and not quote:
                parts.append(cur.strip())
                cur = ''
            else:
                cur += c
        if cur.strip():
            parts.append(cur.strip())
        return parts

    def lines(self, path):
        for number, line in enumerate(open(path), 1):
            m = re.match(r'\s*\.include\s+"(.*)"', line)
            if m:
                yield from self.lines(os.path.join(os.path.dirname(path), m.group(1)))
            else:
                yield path, number, line

    def run(self, path, final):
        self.final = final
        self.pc = None
        self.start = None
        self.scope = ''
        self.out = {}
        for where, number, line in self.lines(path):
            try:
                self.line(where, number, line)
            except Error as e:
                sys.exit('%s:%d: %s' % (where, number, e))

    def emit(self, data):
        if self.pc is None:
            raise Error('no .org')
        for b in data:
            if self.final and self.pc in self.out:
                raise Error('$%04X assembled twice' % self.pc)
            self.out[self.pc] = b & 0xFF
            self.pc += 1

    def line(self, where, number, line):
        line = re.sub(r';.*$', '', line.rstrip('\n')) if '"' not in line else self.strip(line)
        m = re.match(r'\s*(@?[A-Za-z_][A-Za-z0-9_]*):', line)
        if m:
            name = m.group(1)
            if name[0] == '@':
                name = self.scope + name
            else:
                self.scope = name
            if not self.final and name in self.symbols:
                raise Error('label defined twice: ' + name)
            self.symbols[name] = self.pc
            line = line[m.end():]
        line = line.strip()
        if not line:
            return
        m = re.fullmatch(r'([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)', line)
        if m:
            v = self.value(m.group(2), self.final)
            if v is not None:
                self.symbols[m.group(1)] = v
            return
        word, _, rest = line.partition(' ')
        word = word.lower()
        key = (where, number)
        if word == '.org':
            self.pc = self.value(rest, True)
            if self.start is None:
                self.start = self.pc
        elif word in ('.byte', '.word'):
            for part in self.strings(rest):
                v = self.value(part, self.final) or 0
                self.emit([v] if word == '.byte' else [v, v >> 8])
        elif word == '.text':
            for part in self.strings(rest):
                if part[0] == '"':
                    for c in part[1:-1]:
                        if c not in self.charmap:
                            raise Error('no character for %r' % c)
                        self.emit([self.charmap[c]])
                else:
                    self.emit([self.value(part, self.final) or 0])
        elif word == '.charmap':
            chars, first = self.strings(rest)
            for i, c in enumerate(chars[1:-1]):
                self.charmap[c] = self.value(first, True) + i
        elif word in ('.res', '.align'):
            args = self.strings(rest)
            n = self.value(args[0], True)
            fill = self.value(args[1], True) if len(args) > 1 else 0
            count = n if word == '.res' else (-self.pc) % n
            self.emit([fill] * count)
        elif word == '.assert':
            args = self.strings(rest)
            if self.final and not self.value(args[0], True):
                raise Error(args[1].strip('"') if len(args) > 1 else 'assertion failed')
        elif word in OPCODES or word in BRANCHES:
            self.emit(self.instruction(key, word, rest))
        else:
            raise Error('unknown statement: ' + line)

    @staticmethod
    def strip(line):
        out, quote = '', False
        for c in line.rstrip('\n'):
            if c == '"':
                quote = not quote
            if c == ';' and not quote:
                break
            out += c
        return out


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    a = Assembler()
    a.run(sys.argv[1], False)
    a.run(sys.argv[1], True)
    if not a.out:
        sys.exit('nothing assembled')
    end = max(a.out) + 1
    data = bytes(a.out.get(i, 0) for i in range(a.start, end))
    open(sys.argv[2], 'wb').write(data)
    if '--c' in sys.argv:
        with open(sys.argv[sys.argv.index('--c') + 1], 'w') as f:
            f.write('// Made by tools/asm6502.py from %s: do not edit\n' % os.path.basename(sys.argv[1]))
            for i in range(0, len(data), 16):
                f.write(''.join('0x%02X,' % b for b in data[i:i + 16]) + '\n')


if __name__ == '__main__':
    main()
