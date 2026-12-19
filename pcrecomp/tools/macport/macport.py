#!/usr/bin/env python3
"""macport: a pcrecomp Win32 lift to a native Mac app, one command a step.

A lifted Win32 game (a pcrecomp project: CMakeLists.txt, the generated C in
src/recomp/gen, the exe mapped at its own base in work/rebased) runs on macOS
through runtime/win32hle, pcrecomp's portable Win32: the same C the Windows
host compiles, built for Apple silicon (or Intel), SDL2 for the window, sound
and input, ffmpeg for the movies. The port itself is one small file,
mac/port.c. These steps make it, build it, test it and wrap it as a .app:

    macport.py doctor [--fix]                 what the Mac needs (Homebrew, the venv)
    macport.py disc GAME.cue --out cd/disc    a CD image as a folder: drive D:
    macport.py census game/GAME.EXE           what the game asks of Windows; what is missing
    macport.py init PROJECT --title T --exe GAME.EXE   mac/port.c, the CMake branch, mac/macport.json
    macport.py build PROJECT                  build-mac/<target>
    macport.py smoke PROJECT                  a timed headless run: pictures, sound, what failed
    macport.py run PROJECT [-- options]       play it, in a window
    macport.py app PROJECT                    build-mac/<Title>.app
    macport.py all PROJECT                    census, build, smoke, app

PROJECT is the folder with the project's CMakeLists.txt (default: here).
mac/macport.json keeps a game's settings: where its folder and CD are, and the
smoke test's length, screenshot times and the keys and clicks that get it past
its intro. Run this as `python3 -I pcrecomp/tools/macport/macport.py ...`: it
reads game files, which are untrusted data. pcrecomp/docs/MACOS.md is the
guide.
"""
import argparse
import json
import math
import os
import platform
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib
from typing import Any, NoReturn

HERE = os.path.dirname(os.path.abspath(__file__))
PCRECOMP = os.path.normpath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, os.path.join(PCRECOMP, 'tools', 'pe'))
import rsrc  # noqa: E402  # pyright: ignore[reportMissingImports]  pcrecomp/tools/pe/rsrc.py

VENV_PY = os.path.join(PCRECOMP, '.venv', 'bin', 'python')
REQUIREMENTS = os.path.join(PCRECOMP, 'requirements.txt')   # pefile and capstone, the tested versions
BUILD = 'build-mac'


def say(msg=''):
    print(msg, flush=True)


def die(msg, code=1) -> NoReturn:
    print('macport: ' + msg, file=sys.stderr, flush=True)
    sys.exit(code)


def shq(s):
    s = str(s)
    return s if re.fullmatch(r'[A-Za-z0-9_./:=+,@%-]+', s) else "'" + s.replace("'", "'\\''") + "'"


def check(cmd, **kw):
    """Run a command, its output shown; stop if it fails."""
    say('$ ' + ' '.join(shq(c) for c in cmd))
    r = subprocess.run(cmd, **kw)
    if r.returncode:
        die(f'{os.path.basename(str(cmd[0]))} failed ({r.returncode})', r.returncode)
    return r


# ------------------------------------------------------------------ doctor

NEEDS = [  # (what, a command or a pkg-config module, its Homebrew formula, what for)
    ('cmake', 'cmd', 'cmake', 'the build'),
    ('ninja', 'cmd', 'ninja', 'the build'),
    ('pkg-config', 'cmd', 'pkgconf', 'the build finding the libraries'),
    ('sdl2', 'pc', 'sdl2', 'the window, the sound, the input'),
    ('SDL2_ttf', 'pc', 'sdl2_ttf', 'text drawn with the Windows fonts'),
    ('libavformat', 'pc', 'ffmpeg', 'movies (ActiveMovie, Bink, Smacker) and Miles codecs'),
]


def cmd_doctor(a):
    missing, blocked = [], []
    mac = platform.system() == 'Darwin'
    say(f'{("macOS " + platform.mac_ver()[0]) if mac else platform.system()} on {platform.machine()}')
    if mac:
        ok = subprocess.run(['xcrun', '--find', 'clang'], capture_output=True).returncode == 0
        say(f'  {"ok" if ok else "NO"}  Xcode command line tools (clang)')
        if not ok:
            blocked.append('xcode-select --install')
        if not shutil.which('brew'):
            say('  NO  Homebrew')
            blocked.append('Homebrew, from https://brew.sh')
    for what, kind, formula, why in NEEDS:
        ver = ''
        if kind == 'cmd':
            ok = shutil.which(what) is not None
        else:
            ok = shutil.which('pkg-config') is not None and \
                subprocess.run(['pkg-config', '--exists', what]).returncode == 0
            if ok:
                ver = ' ' + subprocess.run(['pkg-config', '--modversion', what],
                                           capture_output=True, text=True).stdout.strip()
        say(f'  {"ok" if ok else "NO"}  {what}{ver}: {why}')
        if not ok:
            missing.append(formula)
    py_ok = os.path.exists(VENV_PY) and subprocess.run(
        [VENV_PY, '-c', 'import pefile, capstone'], capture_output=True).returncode == 0
    say(f'  {"ok" if py_ok else "NO"}  pcrecomp/.venv with pefile and capstone: the census, and lifting again')
    missing = list(dict.fromkeys(missing))
    if not missing and py_ok and not blocked:
        say('ready')
        return 0
    if blocked:
        say('first: ' + '; '.join(blocked))
        return 1
    if not a.fix:
        say('to fix it:')
        if missing:
            say('  brew install ' + ' '.join(missing))
        if not py_ok:
            say(f'  python3 -m venv {shq(os.path.dirname(os.path.dirname(VENV_PY)))} && '
                f'{shq(VENV_PY)} -m pip install -r {shq(REQUIREMENTS)}')
        say('(or: macport.py doctor --fix)')
        return 1
    if missing:
        check(['brew', 'install'] + missing)
    if not py_ok:
        if not os.path.exists(VENV_PY):
            check([sys.executable, '-m', 'venv', os.path.dirname(os.path.dirname(VENV_PY))])
        check([VENV_PY, '-m', 'pip', 'install', '-r', REQUIREMENTS])
    return 0


# ------------------------------------------------------------------ the project

def proj_dir(p):
    p = os.path.abspath(p or '.')
    if not os.path.exists(os.path.join(p, 'CMakeLists.txt')):
        die(f'{p}: no CMakeLists.txt: name a pcrecomp project folder')
    return p


def c_string(src, field):
    m = re.search(r'\.%s\s*=\s*"((?:[^"\\]|\\.)*)"' % field, src)
    return re.sub(r'\\(.)', r'\1', m.group(1)) if m else None


def port(proj):
    """What mac/port.c, CMakeLists.txt and mac/macport.json say about the game."""
    path = os.path.join(proj, 'mac', 'port.c')
    if not os.path.exists(path):
        die(f'{path}: not there yet: macport.py init {shq(proj)} --title ... --exe ...')
    src = open(path, encoding='utf-8', errors='replace').read()
    g: dict[str, Any] = {k: c_string(src, k) for k in ('title', 'id', 'exe')}
    if not g['exe']:
        die(f'{path}: no .exe = "..." in its apphost_game')
    g['id'] = g['id'] or 'game'
    g['title'] = g['title'] or g['id']
    cm = open(os.path.join(proj, 'CMakeLists.txt'), encoding='utf-8', errors='replace').read()
    m = re.search(r'pcrecomp_hle_executable\(\s*([^\s)]+)', cm)
    g['target'] = m.group(1) if m else g['id']
    cfg = os.path.join(proj, 'mac', 'macport.json')
    g['cfg'] = json.load(open(cfg, encoding='utf-8')) if os.path.exists(cfg) else {}
    return g


def where(proj, given, configured, default=None):
    """A folder from the command line, else mac/macport.json's (relative to the project)."""
    v = given if given is not None else configured if configured is not None else default
    return os.path.normpath(os.path.join(proj, os.path.expanduser(v))) if v else None


def places(proj, g, a):
    exe = os.path.join(proj, BUILD, g['target'])
    if not os.path.exists(exe):
        die(f'{exe}: not built yet: macport.py build {shq(proj)}')
    game = where(proj, getattr(a, 'game', None), g['cfg'].get('game'), 'game') or proj
    cd = where(proj, getattr(a, 'cd', None), g['cfg'].get('cd'))
    if not os.path.exists(os.path.join(game, g['exe'])):
        die(f'{os.path.join(game, g["exe"])}: not there. --game (or "game" in mac/macport.json) '
            "names the game's folder")
    if cd and not os.path.exists(os.path.join(cd, 'disc.json')):
        die(f'{cd}: no disc.json. macport.py disc makes the CD folder from the .cue/.bin')
    rebased = os.path.join(proj, 'work', 'rebased', g['exe'])
    if not os.path.exists(rebased):
        die(f"{rebased}: not there. The project's tools/rebase.py makes it (the exe mapped at its own base)")
    return exe, game, cd


# ------------------------------------------------------------------ init

PORT_C = r'''/*
 * {title}, natively on macOS (and Linux): the port's whole host, on
 * pcrecomp's win32hle (runtime/win32hle/apphost.h). Made by
 * tools/macport/macport.py init; pcrecomp/docs/MACOS.md says what goes here.
 *
 * C:\ is the game's folder (--game), D:\ its CD if it has one (--cd, a folder
 * macport.py disc made from the .cue/.bin).
 */
#include "apphost.h"

/* What the game's installer wrote to the registry, when the game reads it back
 * ($GAME is the game's folder as C:\, $CD the CD's root, "dword:N" a number).
 * The keys the exe names:{keys}
 */
static const apphost_reg registry[] = {{
    /* {{ APPHOST_HKLM, "SOFTWARE\\Company\\Game", "Path", "$GAME" }}, */
    {{ 0, NULL, NULL, NULL }},
}};

/* What the game needs set before it starts: a win32hle knob, the port's own
 * shims (apphost_game.shims), an option of its own (apphost_game.option). */
static void setup(int argc, char **argv) {{
    (void)argc, (void)argv;
}}

static const apphost_game game = {{
    .title = "{title_c}",
    .id = "{id}",
    .exe = "{exe_c}",
    .registry = registry,
    .setup = setup,
}};

int main(int argc, char **argv) {{ return apphost_main(&game, argc, argv); }}
'''

CMAKE_BRANCH = '''
if(NOT WIN32)
  # macOS (Apple silicon or Intel) and Linux: the same lifted C on pcrecomp's
  # win32hle, no Windows and no Wine. mac/port.c is the whole host
  # (pcrecomp/docs/MACOS.md):
  #   python3 -I {rel}/tools/macport/macport.py build .
  set(PCRECOMP "{base}" CACHE PATH "pcrecomp checkout")
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  include(${{PCRECOMP}}/cmake/pcrecomp_hle.cmake)
  pcrecomp_hle_executable({target} SOURCES mac/port.c)
  return()
endif()
'''


def c_escape(s):
    return s.replace('\\', '\\\\').replace('"', '\\"')


def registry_keys(exe):
    """The registry paths an exe names (installers wrote them; games read them back)."""
    try:
        d = open(exe, 'rb').read()
    except OSError:
        return []
    keys = re.findall(rb'(?i)software\\[\x20-\x7e]{2,120}', d)
    return list(dict.fromkeys(k.decode('ascii') for k in keys))


def find_file(folder, name):
    """name in folder, its case as the folder has it (a CD's files are upper case)."""
    try:
        for f in os.listdir(folder):
            if f.lower() == name.lower():
                return os.path.join(folder, f)
    except OSError:
        pass
    return None


def cmd_init(a):
    proj = proj_dir(a.project)
    mac = os.path.join(proj, 'mac')
    path = os.path.join(mac, 'port.c')
    if os.path.exists(path) and not a.force:
        die(f'{path} is there already (--force to write it again)')
    gid = a.id or re.sub(r'[^a-z0-9]+', '', os.path.splitext(a.exe)[0].lower()) or 'game'
    target = a.target or gid
    game = where(proj, a.game, None, 'game') or proj
    exe = find_file(game, a.exe)
    keys = registry_keys(exe) if exe else []
    os.makedirs(mac, exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(PORT_C.format(
            title=a.title, title_c=c_escape(a.title), id=gid,
            exe_c=c_escape(os.path.basename(exe) if exe else a.exe),
            keys=''.join('\n *   ' + k for k in keys) if keys else '\n *   (none found: ' + (
                'the exe names no SOFTWARE\\ key)' if exe else 'the exe was not in --game)')))
    say(f'wrote {path}')

    cml = os.path.join(proj, 'CMakeLists.txt')
    cm = open(cml, encoding='utf-8').read()
    if 'pcrecomp_hle_executable' in cm:
        say('CMakeLists.txt has its Mac branch already')
    else:
        m = re.search(r'^\s*project\s*\([^)]*\)[^\n]*\n', cm, re.M | re.I)
        if not m:
            die(f'{cml}: no project() line to put the Mac branch after')
        rel = os.path.relpath(PCRECOMP, proj)
        if rel.split(os.sep).count('..') > 3:        # far apart: the path as it is
            rel = base = PCRECOMP
        else:
            base = '${CMAKE_SOURCE_DIR}/' + rel
        cm = cm[:m.end()] + CMAKE_BRANCH.format(rel=rel, base=base, target=target) + cm[m.end():]
        with open(cml, 'w', encoding='utf-8') as f:
            f.write(cm)
        say(f'CMakeLists.txt: the Mac branch is after project(): target {target}')

    cfg = os.path.join(mac, 'macport.json')
    if not os.path.exists(cfg):
        with open(cfg, 'w', encoding='utf-8') as f:
            json.dump({'game': os.path.relpath(game, proj),
                       'cd': os.path.relpath(os.path.abspath(a.cd), proj) if a.cd else None,
                       'smoke': {'seconds': 30, 'shots': [5, 15, 28], 'input': []}}, f, indent=2)
            f.write('\n')
        say(f'wrote {cfg}')

    lift = os.path.join(proj, 'run_lift.py')
    if os.path.exists(lift):
        body = open(lift, encoding='utf-8', errors='replace').read()
        m = re.search(r'^HOST_BODIES\s*=\s*(\{.*?^\})', body, re.M | re.S)
        if m and re.search(r'0x[0-9A-Fa-f]+', m.group(1)):
            say('NOTE: run_lift.py leaves functions out of the lift (HOST_BODIES): the Windows host writes '
                'them in src/runtime. The Mac port needs them too: in mac/, beside port.c, added to SOURCES.')
    if not exe:
        say(f'NOTE: {a.exe} is not in {game}: --game names the game\'s folder; .exe in port.c is its name')
    if keys:
        say('the exe names these registry keys (see port.c): ' + ', '.join(keys))
    say('next: macport.py census, then build, then smoke')
    return 0


# ------------------------------------------------------------------ build

def cmd_build(a):
    proj = proj_dir(a.project)
    gen = os.path.join(proj, 'src', 'recomp', 'gen')
    if not os.path.isdir(gen):
        die(f"{gen}: not there. The project's run_lift.py makes the C (with pcrecomp/.venv's Python)")
    bdir = os.path.join(proj, BUILD)
    kind = 'Debug' if a.debug else 'RelWithDebInfo'
    if a.reconfigure or a.debug or not os.path.exists(os.path.join(bdir, 'build.ninja')):
        check(['cmake', '-S', proj, '-B', bdir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=' + kind])
    t0 = time.time()
    check(['cmake', '--build', bdir])
    try:
        target = port(proj)['target']
        exe = os.path.join(bdir, target)
        say(f'built {exe}: {os.path.getsize(exe) / 1e6:.0f} MB, {time.time() - t0:.0f} s')
    except SystemExit:
        pass
    return 0


# ------------------------------------------------------------------ smoke

CLSIDS = {
    'D7B70EE0-4340-11CF-B063-0020AFC2CD35': 'DirectDraw',
    '47D4D946-62E8-11CF-93BC-444553540000': 'DirectSound',
    '25E609E4-B259-11CF-BFC7-444553540000': 'DirectInput',
    '49C47CE5-9BA4-11D0-8212-00C04FC32C45': 'ActiveMovie multimedia stream (amstream.dll)',
    'E436EBB3-524F-11CE-9F53-0020AF0BA770': 'DirectShow filter graph (quartz.dll)',
}


def png_read(path):
    """(width, height, bytes a pixel, rows) of an 8-bit RGB or RGBA PNG, else None."""
    try:
        d = open(path, 'rb').read()
    except OSError:
        return None
    if d[:8] != b'\x89PNG\r\n\x1a\n':
        return None
    pos, idat, hdr = 8, [], None
    while pos + 8 <= len(d):
        n, t = struct.unpack_from('>I4s', d, pos)
        if t == b'IHDR':
            hdr = struct.unpack_from('>IIBB', d, pos + 8)
        elif t == b'IDAT':
            idat.append(d[pos + 8:pos + 8 + n])
        elif t == b'IEND':
            break
        pos += 12 + n
    if not hdr or hdr[2] != 8 or hdr[3] not in (2, 6):
        return None
    w, h, bpp = hdr[0], hdr[1], 3 if hdr[3] == 2 else 4
    raw, stride = zlib.decompress(b''.join(idat)), w * (3 if hdr[3] == 2 else 4)
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride if f else 0):
            left = line[i - bpp] if i >= bpp else 0
            up, ul = prev[i], prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + left) & 255
            elif f == 2:
                line[i] = (line[i] + up) & 255
            elif f == 3:
                line[i] = (line[i] + (left + up) // 2) & 255
            elif f == 4:
                p = left + up - ul
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - ul)
                line[i] = (line[i] + (left if pa <= pb and pa <= pc else up if pb <= pc else ul)) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, bpp, rows


def picture(path):
    img = png_read(path)
    if not img:
        return 'none taken (the game had no frame yet, or had stopped)'
    w, h, bpp, rows = img
    colours = {row[x:x + 3] for row in rows[::4] for x in range(0, w * bpp, bpp * 4)}
    return f'{"BLANK" if len(colours) <= 4 else "a picture"}, {w}x{h}, {len(colours)} colours'


def wav_header(nbytes, rate, ch):
    return (b'RIFF' + struct.pack('<I', 36 + nbytes) + b'WAVEfmt ' +
            struct.pack('<IHHIIHH', 16, 1, ch, rate, rate * ch * 2, ch * 2, 16) + b'data' + struct.pack('<I', nbytes))


def sound(raw, wav, rate):
    """What came out of the sound device, a second at a time (S16 stereo)."""
    if not rate:
        return 'the game opened no sound device'
    try:
        d = open(raw, 'rb').read()
    except OSError:
        return 'nothing came out (no capture)'
    d = d[:len(d) // 4 * 4]
    with open(wav, 'wb') as f:
        f.write(wav_header(len(d), rate, 2))
        f.write(d)
    os.remove(raw)
    s = memoryview(d).cast('h')
    per = []
    for i in range(len(s) // (rate * 2)):
        c = s[i * rate * 2:(i + 1) * rate * 2:13]
        per.append(math.sqrt(sum(x * x for x in c) / max(1, len(c))))
    heard = [i for i, r in enumerate(per) if r > 100]
    if not heard:
        return f'silence ({len(per)} s captured)'
    top = max(range(len(per)), key=per.__getitem__)
    spans, start = [], heard[0]
    for k in range(1, len(heard) + 1):
        if k == len(heard) or heard[k] != heard[k - 1] + 1:
            spans.append(f'{start}-{heard[k - 1] + 1} s' if heard[k - 1] > start else f'{start} s')
            if k < len(heard):
                start = heard[k]
    return (f'sound in {len(heard)} of {len(per)} s ({", ".join(spans[:8])}{", ..." if len(spans) > 8 else ""}), '
            f'loudest {20 * math.log10(per[top] / 32768):.0f} dBFS at {top} s: {os.path.basename(wav)}')


def cmd_smoke(a):
    proj = proj_dir(a.project)
    g = port(proj)
    exe, game, cd = places(proj, g, a)
    cfg = g['cfg'].get('smoke', {})
    seconds = a.seconds or cfg.get('seconds', 30)
    shots = [int(x) for x in a.shots.split(',')] if a.shots else cfg.get('shots') or \
        [max(1, seconds // 6), seconds // 2, max(1, seconds - 2)]
    inputs = [str(x) for x in cfg.get('input', [])] if not a.no_input else []
    out = os.path.join(proj, BUILD, 'smoke')
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    base = [exe, '--game', game] + (['--cd', cd] if cd else []) + ['--data', os.path.join(out, 'data')]
    report = []

    def rep(s=''):
        report.append(s)
        say(s)

    rep(f'# {g["title"]}: smoke test, {time.strftime("%Y-%m-%d %H:%M")}')
    rep()
    r = subprocess.run(base + ['--dry'], cwd=proj, capture_output=True, text=True, timeout=300)
    unanswered = re.findall(r'^\[bind\] not answered: (.+)$', r.stderr, re.M)
    rep(f'- imports: {"all answered" if not unanswered else str(len(unanswered)) + " not answered: " + ", ".join(unanswered)}')

    raw = os.path.join(out, 'sound.raw')
    env = dict(os.environ, SDL_AUDIODRIVER='disk', SDL_DISKAUDIOFILE=raw, SDL_AUDIO_DRIVER='disk',
               SDL_AUDIO_DISK_OUTPUT_FILE=raw, HLE_FILETRACE='1')
    cmd = base + ['--headless', '--watchdog', str(seconds)]
    for t in shots:
        cmd += ['--shot', str(t), os.path.join(out, f'shot_{int(t):03d}s.png')]
    cmd += inputs + list(a.extra or [])
    say('$ ' + ' '.join(shq(c) for c in cmd))
    t0 = time.time()
    log_path = os.path.join(out, 'run.log')
    with open(log_path, 'w') as log:
        try:
            code = subprocess.run(cmd, cwd=proj, stdout=log, stderr=subprocess.STDOUT, env=env,
                                  timeout=seconds + 120).returncode
        except subprocess.TimeoutExpired:
            code = None
    took = time.time() - t0
    text = open(log_path, encoding='utf-8', errors='replace').read()

    if code == 4:
        ended = f'ran the whole {seconds} s'
        m = re.search(r'^\[watchdog\][^\n]*\n\s*(in [^\n]+)', text, re.M)
        if m:
            ended += f' (at the end: {m.group(1).strip()})'
    elif code == 3 or (code is not None and code < 0):
        ended = f'CRASHED after {took:.0f} s'
    elif code is None:
        ended = f'HUNG: still running {seconds + 120} s in, killed'
    else:
        ended = f'the game stopped by itself after {took:.0f} s, exit code {code}'
    rep(f'- run: {ended}')
    fatal = re.findall(r'^\[win32hle\] FATAL: (.+)$', text, re.M)
    for f in fatal:
        rep(f'- FATAL: {f}')
    crash = re.search(r'^=== .*?(?=^\s*\(written to|\Z)', text, re.M | re.S)
    if crash and code != 4:
        rep('- the crash:')
        rep('```')
        rep('\n'.join(crash.group(0).rstrip().splitlines()[:16]))
        rep('```')
    classes = list(dict.fromkeys(re.findall(r'CoCreateInstance\(\{?([0-9A-Fa-f-]{36})\}?\): no such class', text)))
    for c in classes:
        rep(f'- COM class not on this host: {{{c.upper()}}} {CLSIDS.get(c.upper(), "")}'.rstrip())
    procs = list(dict.fromkeys(re.findall(r'^\[module\] GetProcAddress\((.+?)\): not answered', text, re.M)))
    if procs:
        rep('- GetProcAddress not answered: ' + ', '.join(procs))
    missing = list(dict.fromkeys(re.findall(
        r'^\[file\] (?:CreateFileA|_lopen) "(.*?)" -> .* (?:No such file or directory)$', text, re.M) +
        re.findall(r'^\[file\] FindFirstFileA "(.*?)": not found$', text, re.M)))
    if missing:
        rep(f'- files it looked for and did not find ({len(missing)}; many are only probes): ' +
            ', '.join(missing[:12]) + (', ...' if len(missing) > 12 else ''))
    m = re.search(r'^\[dsound\] \w+, (\d+) Hz', text, re.M)
    rep(f'- sound: {sound(raw, os.path.join(out, "sound.wav"), int(m.group(1)) if m else 0)}')
    for t in shots:
        p = os.path.join(out, f'shot_{int(t):03d}s.png')
        rep(f'- picture at {t} s: {picture(p)}' + (f': {os.path.relpath(p, proj)}' if os.path.exists(p) else ''))
    rep()
    rep(f'log: {os.path.relpath(log_path, proj)}')
    with open(os.path.join(out, 'report.md'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(report) + '\n')
    say(f'report: {os.path.join(out, "report.md")}')
    return 0 if code == 4 and not fatal else 1


# ------------------------------------------------------------------ run

def cmd_run(a):
    proj = proj_dir(a.project)
    g = port(proj)
    exe, game, cd = places(proj, g, a)
    cmd = [exe, '--game', game] + (['--cd', cd] if cd else []) + list(a.extra or [])
    say('$ ' + ' '.join(shq(c) for c in cmd))
    return subprocess.run(cmd, cwd=proj).returncode


# ------------------------------------------------------------------ the .app

def dib_rgba(b):
    """An ICON resource (a DIB, its height doubled for the AND mask): (w, h, bits, RGBA)."""
    if len(b) < 40:
        return None
    hs, w, h2, _planes, bpp, comp = struct.unpack_from('<IiiHHI', b, 0)
    h = abs(h2) // 2
    if hs < 40 or comp != 0 or bpp not in (1, 4, 8, 24, 32) or not (0 < w <= 256 and 0 < h <= 256):
        return None
    used = struct.unpack_from('<I', b, 32)[0]
    ncol = (used or (1 << bpp)) if bpp <= 8 else 0
    pal = b[hs:hs + 4 * ncol]
    xo, xs = hs + 4 * ncol, (w * bpp + 31) // 32 * 4
    mo, ms = xo + xs * h, (w + 31) // 32 * 4
    if len(b) < mo:
        return None
    has_mask = len(b) >= mo + ms * h

    def masked(x, y):
        return has_mask and (b[mo + (h - 1 - y) * ms + x // 8] >> (7 - x % 8)) & 1

    px, alpha = bytearray(w * h * 4), False
    for y in range(h):
        row = xo + (h - 1 - y) * xs
        for x in range(w):
            if bpp == 32:
                bl, gr, rd, al = b[row + 4 * x:row + 4 * x + 4]
                alpha |= al != 0
            elif bpp == 24:
                bl, gr, rd = b[row + 3 * x:row + 3 * x + 3]
                al = 255
            else:
                bit = x * bpp
                v = (b[row + bit // 8] >> (8 - bpp - bit % 8)) & ((1 << bpp) - 1)
                bl, gr, rd = pal[4 * v:4 * v + 3] if 4 * v + 3 <= len(pal) else (0, 0, 0)
                al = 0 if masked(x, y) else 255
            px[(y * w + x) * 4:(y * w + x) * 4 + 4] = bytes((rd, gr, bl, al))
    if bpp >= 24 and not alpha:                      # no alpha of its own: the mask says what shows
        for y in range(h):
            for x in range(w):
                px[(y * w + x) * 4 + 3] = 0 if masked(x, y) else 255
    return w, h, bpp, bytes(px)


def png_bytes(w, h, rgba):
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b''.join(b'\0' + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def scaled(img, n):
    """img at n x n, nearest neighbour: a 32-pixel icon stays crisp at 1024."""
    w, h, _bpp, px = img
    cols = [(x * w // n) * 4 for x in range(n)]
    rows = {}
    out = []
    for y in range(n):
        sy = y * h // n
        if sy not in rows:
            src = px[sy * w * 4:(sy + 1) * w * 4]
            rows[sy] = b''.join(src[c:c + 4] for c in cols)
        out.append(rows[sy])
    return b''.join(out)


def make_icns(exe, icns, work):
    """The exe's own icon (its first icon group, every size in it) as a .icns."""
    try:
        res = rsrc.read(exe)
    except (OSError, ValueError, struct.error):
        return False
    icons = {p[1]: body for t, p, body in res if t == 'ICON' and len(p) > 1}
    groups = [body for t, p, body in res if t == 'GROUP_ICON']
    imgs = []
    for grp in groups[:1]:
        for i in range(struct.unpack_from('<H', grp, 4)[0] if len(grp) >= 6 else 0):
            if 6 + 14 * (i + 1) <= len(grp):
                img = dib_rgba(icons.get(struct.unpack_from('<H', grp, 6 + 14 * i + 12)[0], b''))
                if img:
                    imgs.append(img)
    if not imgs:
        return False
    iconset = work + '.iconset'
    shutil.rmtree(iconset, ignore_errors=True)
    os.makedirs(iconset)
    for base in (16, 32, 128, 256, 512):
        for n, suffix in ((base, ''), (base * 2, '@2x')):
            fit = [i for i in imgs if i[0] >= n]
            src = min(fit, key=lambda i: (i[0], -i[2])) if fit else max(imgs, key=lambda i: (i[0], i[2]))
            with open(os.path.join(iconset, f'icon_{base}x{base}{suffix}.png'), 'wb') as f:
                f.write(png_bytes(n, n, scaled(src, n)))
    ok = subprocess.run(['iconutil', '-c', 'icns', iconset, '-o', icns], capture_output=True).returncode == 0
    shutil.rmtree(iconset, ignore_errors=True)
    return ok


def clone(src, dst):
    """src (a file or a folder) to dst: an APFS clone where it can be, which takes no space."""
    src = os.path.realpath(src)
    if os.path.isdir(src):
        if subprocess.run(['cp', '-c', '-R', src + '/', dst], capture_output=True).returncode:
            shutil.rmtree(dst, ignore_errors=True)
            check(['cp', '-R', src + '/', dst])
    elif subprocess.run(['cp', '-c', src, dst], capture_output=True).returncode:
        shutil.copy2(src, dst)


def min_macos(binary):
    r = subprocess.run(['otool', '-l', binary], capture_output=True, text=True)
    m = re.search(r'LC_BUILD_VERSION.*?minos ([0-9.]+)', r.stdout, re.S)
    return m.group(1) if m else '11.0'


def cmd_app(a):
    proj = proj_dir(a.project)
    g = port(proj)
    exe, game, cd = places(proj, g, a)
    name = a.name or re.sub(r'\s*:\s*', ' - ', g['title']).strip()
    app = os.path.join(os.path.abspath(a.out) if a.out else os.path.join(proj, BUILD), name + '.app')
    if os.path.lexists(app):
        if not os.path.exists(os.path.join(app, 'Contents', 'MacOS', g['target'])):
            die(f"{app} is there and is not this port's .app: not touching it")
        shutil.rmtree(app)
    macos, res = os.path.join(app, 'Contents', 'MacOS'), os.path.join(app, 'Contents', 'Resources')
    os.makedirs(macos)
    os.makedirs(res)
    clone(exe, os.path.join(macos, g['target']))
    put = (lambda s, d: os.symlink(os.path.realpath(s), d)) if a.link else clone
    rg = os.path.realpath(game)
    rc = os.path.realpath(cd) if cd else None
    if cd:
        put(cd, os.path.join(res, 'disc'))
    if rc and not a.link and rg.startswith(rc + os.sep):
        os.symlink(os.path.join('disc', os.path.relpath(rg, rc)), os.path.join(res, 'game'))  # the CD's own folder
    else:
        put(game, os.path.join(res, 'game'))
    put(os.path.join(proj, 'work', 'rebased'), os.path.join(res, 'rebased'))
    icon = make_icns(os.path.join(game, g['exe']), os.path.join(res, g['target'] + '.icns'),
                     os.path.join(proj, BUILD, 'icon'))
    info = {
        'CFBundleName': name, 'CFBundleDisplayName': name, 'CFBundleExecutable': g['target'],
        'CFBundleIdentifier': 'local.pcrecomp.' + re.sub(r'[^A-Za-z0-9.-]', '-', g['id']),
        'CFBundlePackageType': 'APPL', 'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleShortVersionString': '1.0', 'CFBundleVersion': time.strftime('%Y%m%d.%H%M'),
        'LSMinimumSystemVersion': min_macos(exe), 'LSApplicationCategoryType': 'public.app-category.games',
        'NSHighResolutionCapable': True,
        'NSHumanReadableCopyright': 'Built from your own copy of the game, for you: not for sharing.',
    }
    if icon:
        info['CFBundleIconFile'] = g['target'] + '.icns'
    with open(os.path.join(app, 'Contents', 'Info.plist'), 'wb') as f:
        plistlib.dump(info, f)
    signed = subprocess.run(['codesign', '--force', '--sign', '-', app], capture_output=True, text=True)
    data = os.path.join('~/Library/Application Support', name)
    say(f'{app}')
    say(f'  the game {"linked from" if a.link else "inside it, cloned from"} {rg}' + (f', the CD from {rc}' if rc else ''))
    icon_note = "the exe's own" if icon else 'none (the exe has no icon group)'
    sign_note = 'ad hoc' if signed.returncode == 0 else 'no (' + signed.stderr.strip() + ')'
    say(f'  icon: {icon_note}; signed: {sign_note}')
    say(f'  its saves, settings and log: {data}')
    say('  it uses Homebrew\'s SDL2 and ffmpeg from /opt/homebrew, so it runs on a Mac that has them')
    say(f'  open it: open {shq(app)}')
    return 0


# ------------------------------------------------------------------ all

def cmd_all(a):
    proj = proj_dir(a.project)
    g = port(proj)
    exe = find_file(where(proj, a.game, g['cfg'].get('game'), 'game'), g['exe'])
    if exe and os.path.exists(VENV_PY):
        say(f'== census {exe}')
        subprocess.run([VENV_PY, '-I', os.path.join(HERE, 'census.py'), exe, '--shims',
                        os.path.join(proj, 'mac', 'port.c')])
    say('== build')
    cmd_build(a)
    say('== smoke')
    if cmd_smoke(a) != 0 and not a.anyway:
        die('the smoke test failed: no .app (--anyway makes it all the same)')
    say('== app')
    return cmd_app(a)


def main(argv):
    if argv and argv[0] in ('disc', 'census'):           # the tools themselves, their options as they are
        py = sys.executable if argv[0] == 'disc' else VENV_PY
        if not os.path.exists(py):
            die('no pcrecomp/.venv: macport.py doctor --fix makes it')
        return subprocess.run([py, '-I', os.path.join(HERE, argv[0] + '.py')] + argv[1:]).returncode
    ap = argparse.ArgumentParser(prog='macport.py', description=__doc__.split('\n')[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog='disc and census take their own options: macport.py disc --help')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('doctor', help='what the Mac needs')
    p.add_argument('--fix', action='store_true', help='install what is missing (Homebrew, pip)')
    sub.add_parser('disc', help='a CD image (.cue/.bin, .zip) as a folder for drive D:')
    sub.add_parser('census', help="what the game's exe asks of Windows")
    p = sub.add_parser('init', help='mac/port.c, the CMake branch and mac/macport.json')
    p.add_argument('project', nargs='?', default='.')
    p.add_argument('--title', required=True, help="the game's name, for the window and the .app")
    p.add_argument('--exe', required=True, help="the exe's file name in the game's folder")
    p.add_argument('--id', help='a short name for files (default: the exe\'s, lower case)')
    p.add_argument('--target', help="the program's name (default: the id)")
    p.add_argument('--game', help="the game's folder, relative to the project (default: game)")
    p.add_argument('--cd', help='the CD folder macport.py disc made')
    p.add_argument('--force', action='store_true', help='write mac/port.c again')

    def common(p, timed=False):
        p.add_argument('project', nargs='?', default='.')
        p.add_argument('--game', help="the game's folder (default: mac/macport.json's, else game)")
        p.add_argument('--cd', help="the CD folder (default: mac/macport.json's)")
        if timed:
            p.add_argument('--seconds', type=int, help='how long it runs (default: macport.json, else 30)')
            p.add_argument('--shots', help='screenshot times, as 5,15,28')
            p.add_argument('--no-input', action='store_true', help="without macport.json's keys and clicks")
            p.add_argument('extra', nargs='*', help='more options for the program, after --')

    p = sub.add_parser('build', help='build-mac/<target>')
    p.add_argument('project', nargs='?', default='.')
    p.add_argument('--debug', action='store_true', help='a Debug build')
    p.add_argument('--reconfigure', action='store_true', help='run CMake again first')
    common(sub.add_parser('smoke', help='a timed headless run, and what it showed'), timed=True)
    p = sub.add_parser('run', help='play it, in a window')
    common(p)
    p.add_argument('extra', nargs='*', help="the program's options, after --")
    p = sub.add_parser('app', help='build-mac/<Title>.app')
    common(p)
    p.add_argument('--name', help="the .app's name (default: the title)")
    p.add_argument('--out', help='where to put it (default: build-mac)')
    p.add_argument('--link', action='store_true', help="link the game's files instead of cloning them in")
    p = sub.add_parser('all', help='census, build, smoke, app')
    common(p, timed=True)
    p.add_argument('--debug', action='store_true')
    p.add_argument('--reconfigure', action='store_true')
    p.add_argument('--name')
    p.add_argument('--out')
    p.add_argument('--link', action='store_true')
    p.add_argument('--anyway', action='store_true', help='make the .app even if the smoke test fails')
    a = ap.parse_args(argv)
    return {'doctor': cmd_doctor, 'init': cmd_init, 'build': cmd_build, 'smoke': cmd_smoke,
            'run': cmd_run, 'app': cmd_app, 'all': cmd_all}[a.cmd](a)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
