#!/usr/bin/env python3
"""a78games.py <mame hash/a7800.xml> > src/a78/games.inc: the cartridge board of each known game,
by the CRC-32 of its ROM, for images that come without an .a78 header. From MAME's software list
(CC0). No names."""
import sys, xml.etree.ElementTree as ET

BOARDS = {'a78_rom': 0x0000, 'a78_pokey': 0x0001, 'a78_sg': 0x0002, 'a78_sg_pokey': 0x0003, 'a78_sg_ram': 0x0006,
          'a78_sg9': 0x000A, 'a78_abs': 0x0200, 'a78_act': 0x0100, 'a78_mram': 0x0080, 'a78_p450_ta': 0x0040,
          'a78_hsc': 0x0000, 'a78_xm': 0x0000, 'a78_xboard': 0x0000}
rows = []
for software in ET.parse(sys.argv[1]).getroot().iter('software'):
    pal = any(f.get('name') == 'compatibility' and 'PAL' in f.get('value', '') and 'NTSC' not in f.get('value', '')
              for f in software.iter('sharedfeat'))
    for part in software.iter('part'):
        slot = next((f.get('value') for f in part.iter('feature') if f.get('name') == 'slot'), 'a78_rom')
        for rom in part.iter('rom'):
            if rom.get('crc'):
                rows.append((int(rom.get('crc'), 16), BOARDS.get(slot, 0), pal))
print('// Made by tools/a78games.py from MAME\'s a7800 software list: CRC-32, .a78 cartridge type bits, PAL')
for crc, board, pal in sorted(set(rows)):
    print(f'{{ 0x{crc:08X}, 0x{board:04X}, {int(pal)} }},')
