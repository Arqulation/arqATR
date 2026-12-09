#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
# Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE.
#
# lynxgames.py <MAME's hash/lynx.xml> <dump or folder>... > src/lynx/games.inc: the facts a Lynx
# cartridge image without a header doesn't carry, by the CRC-32 of its ROM without the header: the page
# size of each bank, the rotation, AUDIN as a bank switch and the EEPROM. From these sources only:
# - MAME's software list (CC0-1.0): a cartridge's page size ("granularity"), its rotation and whether
#   AUDIN switches its banks ("audin_offset");
# - the dumps themselves (.lnx, .lyx, .o and .bin files, or .zips holding them, in folders or not):
#   their LNX headers' page sizes for both banks, and the rotation and EEPROM where a header gives
#   them (version 1 headers leave those bytes 0); and a dump MAME doesn't list that is the start of one
#   it does (given among the dumps, as in its software-list ROM set) is the same cartridge, so it takes
#   that one's facts. A header's AUDIN byte is left out, as lynx.c leaves it: a header's page size
#   already covers the whole image, so the second pair of banks AUDIN picks would read past its end;
# - SEEN below: rotations neither gives, seen on screen.
# Where both say, MAME's list wins over a header. A dump is listed when what it says differs from what
# an image without a header gets. No names.
#
# lynxgames.py --check <lynx.xml> <dump or folder>...: each dump's CRC and where its facts come from,
# every fact the sources give differently, then the entries.
import os
import sys
import xml.etree.ElementTree as ET
import zipfile
import zlib

ROTATE_LEFT, ROTATE_RIGHT, AUDIN = 2, 4, 16
EEPROM_93C46, EEPROM_8BIT = 32, 1024
EXTENSIONS = ('.lnx', '.lyx', '.o', '.bin')

# Dumps whose picture stands on its side unless it is turned, and that neither MAME's list nor a header
# says so of: checked with arqATR, the picture upright turned and on its side not.
SEEN = {
    0x689F31A4: ROTATE_LEFT,  # a 512K aftermarket release with a version 1 header
    0xDCD723E3: ROTATE_RIGHT,  # a 128K prerelease, no header
}


def default_page(size):
    # As lynx.c sizes a cartridge without a header: 256 pages, the image rounded up to a power of two
    # of at least 64K.
    rounded = 0x10000
    while rounded < size:
        rounded <<= 1
    return rounded // 256


def from_mame(path):
    facts = {}
    for software in ET.parse(path).getroot().findall('software'):
        for part in software.findall('part'):
            features = {f.get('name'): f.get('value') for f in part.findall('feature')}
            for area in part.findall('dataarea'):
                for rom in area.findall('rom'):
                    if not rom.get('crc'):
                        continue
                    size = int(rom.get('size'), 0)
                    fact = {'size': size}
                    if 'granularity' in features:
                        fact['bank0'] = int(features['granularity'], 0)
                    fact['rotate'] = {'LEFT': ROTATE_LEFT, 'RIGHT': ROTATE_RIGHT}.get(features.get('rotation'), 0)
                    fact['audin'] = AUDIN if 'audin_offset' in features else 0
                    facts[int(rom.get('crc'), 16)] = fact
    return facts


def dumps(paths):
    # (name, bytes) of every image under the paths: loose files and the files inside .zips
    for top in paths:
        walk = [(os.path.dirname(top), None, [os.path.basename(top)])] if os.path.isfile(top) else os.walk(top)
        for root, _, files in walk:
            for name in sorted(files):
                path = os.path.join(root, name)
                if name.lower().endswith('.zip'):
                    with zipfile.ZipFile(path) as z:
                        for inner in z.namelist():
                            if inner.lower().endswith(EXTENSIONS):
                                yield '%s:%s' % (path, inner), z.read(inner)
                elif name.lower().endswith(EXTENSIONS):
                    with open(path, 'rb') as f:
                        yield path, f.read()


def from_header(data):
    # An LNX header: "LYNX", the banks' page sizes (16 bits each), a version, the name and maker, then
    # the rotation (1 left, 2 right), AUDIN (bit 0, not used) and the EEPROM (bits 0-2: none, 93C46, 56, 66, 76,
    # 86; bit 7 8-bit words).
    body = data[64:]
    size = len(body)
    bank0 = data[4] | data[5] << 8
    bank1 = data[6] | data[7] << 8
    # lynx.c halves a bank 0 claim of twice a whole 256K-or-larger image, one converter's mistake
    rounded = default_page(size) * 256
    if not bank1 and bank0 >= 2048 and size == rounded and bank0 * 256 >= rounded * 2:
        bank0 //= 2
    fact = {'size': size, 'bank0': bank0 or default_page(size), 'bank1': bank1}
    # Bytes 58-60 were spare in the first headers: 0 there says nothing
    if data[58] in (1, 2):
        fact['rotate'] = ROTATE_LEFT if data[58] == 1 else ROTATE_RIGHT
    if data[59] & 1:
        fact['audin byte'] = True
    eeprom = data[60]
    if 1 <= eeprom & 7 <= 5 or eeprom & 0x80:
        fact['eeprom'] = (EEPROM_93C46 << ((eeprom & 7) - 1) if 1 <= eeprom & 7 <= 5 else 0) | (EEPROM_8BIT if eeprom & 0x80 else 0)
    return zlib.crc32(body), body, fact


def table(xml, paths, report=None):
    mame = from_mame(xml)
    headers = {}
    listed = {}  # the bytes of the dumps MAME lists
    loose = {}  # the bytes of the others, by CRC
    for name, data in dumps(paths):
        if len(data) > 64 and data[:4] == b'LYNX':
            crc, body, fact = from_header(data)
            if crc in headers and headers[crc] != fact and report:
                report('headers differ for %08X: %s' % (crc, name))
            headers.setdefault(crc, fact)
            source = 'LNX header'
            audin = fact.get('audin byte', False)
        else:
            crc, body = zlib.crc32(data), data
            source = 'no header'
            audin = False
        if crc in mame:
            listed[crc] = body
            source += ', listed by MAME'
        else:
            loose[crc] = body
        if report:
            report('%08X %s: %s' % (crc, source, name))
            if audin:
                report('%08X: the header says AUDIN banking, left out' % crc)
    # A dump that is the start of a listed one
    under = {}
    for crc, body in loose.items():
        for big, whole in listed.items():
            if 0x10000 <= len(body) < len(whole) and whole.startswith(body):
                under[crc] = mame[big]
                if report:
                    report('%08X is the start of %08X, which MAME lists' % (crc, big))
                break
    entries = {}
    for crc in set(mame) | set(headers) | set(under) | set(SEEN):
        m, h = mame.get(crc) or under.get(crc, {}), headers.get(crc, {})
        size = h['size'] if h else len(loose[crc]) if crc in loose else m.get('size', 0)
        if report:
            for key in ('bank0', 'rotate'):
                if key in m and key in h and m[key] != h[key]:
                    report('%08X: MAME says %s %s, the header %s' % (crc, key, m[key], h[key]))
            if crc in SEEN and (m.get('rotate') or h.get('rotate')):
                report('%08X: seen, and a source says too' % crc)
        # MAME's list for what it covers, the header for the rest, then what was seen
        bank0 = m.get('bank0', h.get('bank0', 0))
        flags = m.get('rotate') or h.get('rotate') or SEEN.get(crc, 0)
        flags |= m.get('audin', 0) | h.get('eeprom', 0)
        entry = (bank0 if bank0 and bank0 != default_page(size) else 0, h.get('bank1', 0), flags)
        if entry != (0, 0, 0):
            entries[crc] = entry
    return entries


def main():
    if sys.argv[1] == '--check':
        entries = table(sys.argv[2], sys.argv[3:], print)
        for crc in sorted(entries):
            print('%08X %d %d 0x%03X' % ((crc,) + entries[crc]))
        return
    entries = table(sys.argv[1], sys.argv[2:])
    print("// Made by tools/lynxgames.py from MAME's software list (hash/lynx.xml), the LNX headers of dumps")
    print("// and rotations seen on screen: the cartridges whose facts differ from what an image without a")
    print("// header gets, by the CRC-32 of the ROM without its header. Each: the CRC, bank 0's and bank 1's")
    print("// page sizes (0 for the size's own), flags (2 rotated left, 4 right, 16 AUDIN banking, 32-512")
    print("// EEPROM 93C46-93C86, 1024 8-bit EEPROM).")
    for crc in sorted(entries):
        bank0, bank1, flags = entries[crc]
        print('{ 0x%08X, %d, %d, 0x%03X },' % (crc, bank0, bank1, flags))


main()
