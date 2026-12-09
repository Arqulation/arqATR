#!/usr/bin/env python3
"""a26games.py <Stella src/emucore/DefProps.hxx> > src/a26/games.inc: the facts about each known
game that its ROM image doesn't carry, from Stella's properties (by MD5): its board when the
image doesn't make it clear, its controllers, whether its ports or paddles are swapped, its
difficulty switches and its TV system. No names."""
import re, sys

BOARDS = {'2K': 'B_2K', '4K': 'B_4K', 'F8': 'B_F8', 'F8SC': 'B_F8', 'F6': 'B_F6', 'F6SC': 'B_F6', 'F4': 'B_F4',
          'F4SC': 'B_F4', 'FA': 'B_FA', 'FA2': 'B_FA2', 'E0': 'B_E0', 'E7': 'B_E7', 'FE': 'B_FE', '3F': 'B_3F',
          '3E': 'B_3E', 'UA': 'B_UA', '0840': 'B_0840', 'CV': 'B_CV', 'F0': 'B_F0', 'EF': 'B_EF', 'EFSC': 'B_EF',
          'DF': 'B_DF', 'DFSC': 'B_DF', 'BF': 'B_BF', 'BFSC': 'B_BF', 'DPC': 'B_DPC', 'AR': 'B_AR', 'SB': 'B_SB',
          'X07': 'B_X07', '4KSC': 'B_4K'}
SUPERCHIP = {'F8SC', 'F6SC', 'F4SC', 'EFSC', 'DFSC', 'BFSC', '4KSC'}
CONTROLLERS = {'JOYSTICK': 0, 'PADDLES': 1, 'PADDLES_IAXIS': 1, 'PADDLES_IAXDR': 1, 'KEYBOARD': 2, 'DRIVING': 3,
               'GENESIS': 4, 'BOOSTERGRIP': 4, 'JOY2BPLUS': 4}
rows = []
for line in open(sys.argv[1]):
    if not line.startswith('  { "'):
        continue
    f = re.findall(r'"((?:[^"\\]|\\.)*)"', line)
    if len(f) < 30:
        continue
    md5, startBank, board, ldiff, rdiff, tv, swap = f[0], f[7], f[8], f[11], f[12], f[13], f[14]
    display = f[25]
    left, right, swapPaddles = f[15], f[18], f[21]
    flags = []
    if board in BOARDS:
        flags.append(f'.board = {BOARDS[board]} + 1')
        if board in SUPERCHIP:
            flags.append('.superchip = 1')
    if left in CONTROLLERS and CONTROLLERS[left]:
        flags.append(f'.left = {CONTROLLERS[left]}')
    if right in CONTROLLERS and CONTROLLERS[right]:
        flags.append(f'.right = {CONTROLLERS[right]}')
    if startBank.isdigit():
        flags.append(f'.startBank = {int(startBank) + 1}')
    if display in ('PAL', 'PAL60'):
        flags.append('.palColors = 1')
    if swap == 'YES':
        flags.append('.swapPorts = 1')
    if swapPaddles == 'YES':
        flags.append('.swapPaddles = 1')
    if ldiff == 'A':
        flags.append('.leftPro = 1')
    if rdiff == 'A':
        flags.append('.rightPro = 1')
    if tv == 'BW':
        flags.append('.bw = 1')
    if flags:
        rows.append((md5, flags))
print("// Made by tools/a26games.py from Stella's game properties (stella.pro, GPL-2.0-or-later): each")
print('// game by the MD5 of its ROM, with the facts its image does not carry')
for md5, flags in sorted(rows):
    digest = ', '.join('0x' + md5[i:i + 2] for i in range(0, 32, 2))
    print(f'{{ {{ {digest} }}, {", ".join(flags)} }},')
