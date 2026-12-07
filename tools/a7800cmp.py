#!/usr/bin/env python3
"""a7800cmp.py <frames> <atrrun script> <game.a78>...: runs each game in atrrun and in A7800 (MAME,
headless, driven by a Lua script made from the same input script) and scores their pictures at
the frame as compare.py does. A7800 runs without the BIOS, as arqATR does, and PAL games (header
byte 57) on its PAL console. Games need an .a78 header: tools/mka78.py writes them for bare images.
A7800 is MAME 0.2xx based; building it with a current GCC needs a few changes (docs/REFERENCES.md).

Environment: JOBS, KEEP (a folder for the worst pairs), MAME (the A7800 binary)."""
import os, subprocess, sys, tempfile, shutil
import numpy as np
from concurrent.futures import ThreadPoolExecutor
from PIL import Image
sys.path.insert(0, os.path.expanduser('~/arqATR/tools'))
import compare

frames, script, games = int(sys.argv[1]), sys.argv[2], sys.argv[3:]
mame = os.environ.get('MAME', os.path.expanduser('~/arqATR-refs/a7800/mame64'))
atrrun = os.environ.get('ATRRUN', os.path.expanduser('~/arqATR/build/atrrun'))
keep = os.environ.get('KEEP')

PORT = {1: 'P1 Up', 2: 'P1 Down', 4: 'P1 Left', 8: 'P1 Right', 0x10: 'P1 Button 1', 0x20: 'P1 Button 2'}
CONSOLE = {1: 'Reset', 2: 'Select', 4: 'Pause'}

def lua(events, path):
    lines = ['local n = 0', 'local fields = {}',
             'for tag, port in pairs(manager:machine():ioport().ports) do',
             '  for name, field in pairs(port.fields) do fields[name] = field end', 'end',
             'local screen = manager:machine().screens[":screen"]',
             'emu.register_frame(function()', '  n = n + 1']
    for frame, names in events:
        lines.append(f'  if n == {frame} then')
        for name in sorted(set(PORT.values()) | set(CONSOLE.values())):
            lines.append(f'    if fields["{name}"] then fields["{name}"]:set_value({1 if name in names else 0}) end')
        lines.append('  end')
    for f in range(frames - 3, frames + 4):
        lines.append(f'  if n == {f} then screen:snapshot("b{f:05d}.png") end')
    lines.append(f'  if n == {frames + 4} then manager:machine():exit() end')
    lines.append('end)')
    open(path, 'w').write('\n'.join(lines) + '\n')

def events():
    state = {'console': 0, '0': 0}
    out = []
    for line in open(script):
        f = line.split()
        if len(f) < 3 or line.startswith('#') or f[1] not in state:
            continue
        state[f[1]] = int(f[2], 16)
        names = {v for k, v in PORT.items() if state['0'] & k} | {v for k, v in CONSOLE.items() if state['console'] & k}
        out.append((int(f[0]) + 1, names))
    return out

def run(game):
    tmp = tempfile.mkdtemp(dir='/dev/shm')
    try:
        # A7800 runs the game without a High Score Cart
        subprocess.run([atrrun, '--system', '7800', '--option', 'a78_hsc=off', '--input', script, '--ppm-range', str(frames), str(frames),
                        tmp + '/a', game, str(frames)], capture_output=True, timeout=300)
        lua(events(), tmp + '/run.lua')
        # A7800 has the PAL console as its own system
        system = 'a7800p' if open(game, 'rb').read(64)[57] & 1 else 'a7800'
        subprocess.run(['timeout', '-s', 'KILL', '600', mame, system, '-cart', os.path.abspath(game), '-video', 'none',
                        '-sound', 'none', '-nothrottle', '-skip_gameinfo', '-seconds_to_run', str(frames // 50 + 10),
                        '-autoboot_script', tmp + '/run.lua', '-snapshot_directory', tmp, '-homepath', tmp,
                        '-cfg_directory', tmp + '/cfg', '-nvram_directory', tmp + '/nv', '-rompath', tmp],
                       capture_output=True, cwd=tmp)
        ours_path = tmp + f'/a{frames:05d}.ppm'
        if not os.path.exists(ours_path):
            return (0.0, 0, 0, game, 'no picture of ours')
        ours = compare.load(ours_path)
        best, best_path = (0.0, 0, 0), None
        for root, _, files in os.walk(tmp):
            for name in files:
                if not (name.startswith('b') and name.endswith('.png')):
                    continue
                a = np.asarray(Image.open(os.path.join(root, name)).convert('RGB')).astype(np.uint32)
                theirs = a[:, :, 0] << 16 | a[:, :, 1] << 8 | a[:, :, 2]
                s, dy = compare.score(ours, theirs)
                if best_path is None or s > best[0]:
                    best, best_path = (s, dy, int(name[1:6]) - frames), os.path.join(root, name)
        if best_path is None:
            return (0.0, 0, 0, game, 'no picture of theirs')
        if keep and best[0] < 0.995:
            base = os.path.basename(game).replace(' ', '_')
            shutil.copy(ours_path, os.path.join(keep, base + '.ours.ppm'))
            shutil.copy(best_path, os.path.join(keep, base + '.theirs.png'))
        return (*best, game, '')
    except Exception as e:
        return (0.0, 0, 0, game, repr(e)[:80])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

with ThreadPoolExecutor(int(os.environ.get('JOBS', 6))) as pool:
    for s, dy, off, game, note in pool.map(run, games):
        print(f'{s:.4f}\t{dy}\t{off}\t{game}\t{note}', flush=True)
