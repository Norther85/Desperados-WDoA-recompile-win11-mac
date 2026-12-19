#!/usr/bin/env python3
"""macport census: what a Win32 game asks of Windows, against what win32hle answers.

    .venv/bin/python -I tools/macport/census.py game/Comandos.exe
    .venv/bin/python -I tools/macport/census.py game/Comandos.exe --shims mac/port.c --md census.md

Reads the exe's import table and, recursively, those of the DLLs it takes from its
own folder; scans the images for the COM interfaces they name (DirectDraw, DirectSound,
DirectShow, ...) and for DLLs loaded by name at run time. Every import is checked
against the names win32hle registers (runtime/win32hle/*.c, the tables a host passes to
win32hle_register) plus any host shim files given with --shims. The report says, per
DLL, what is answered and what is missing, and which middleware the game brings (Miles,
Bink, Smacker, Indeo, DirectPlay, a DLL C runtime), so the work of a port is known
before it starts. Exit status 0; --strict makes it 1 when anything is missing.

Needs pefile (pcrecomp/.venv, made by tools/macport/macport.py doctor --fix). The images are
untrusted data: run with -I.
"""
import argparse
import glob
import json
import os
import re
import sys

import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
HLE = os.path.normpath(os.path.join(HERE, '..', '..', 'runtime', 'win32hle'))

# DLLs that are Windows' own: answered by win32hle shims, never lifted.
SYSTEM = {
    'kernel32.dll', 'user32.dll', 'gdi32.dll', 'advapi32.dll', 'winmm.dll', 'ole32.dll', 'oleaut32.dll',
    'shell32.dll', 'comctl32.dll', 'comdlg32.dll', 'version.dll', 'lz32.dll', 'wsock32.dll', 'ws2_32.dll',
    'ddraw.dll', 'dsound.dll', 'dinput.dll', 'dinput8.dll', 'd3d8.dll', 'd3d9.dll', 'd3drm.dll', 'dplayx.dll',
    'dplay.dll', 'dsetup.dll', 'imm32.dll', 'msacm32.dll', 'msvfw32.dll', 'avifil32.dll', 'mpr.dll',
    'rpcrt4.dll', 'shlwapi.dll', 'wininet.dll', 'winspool.drv', 'ntdll.dll', 'glu32.dll', 'opengl32.dll',
    'dciman32.dll', 'tapi32.dll', 'rasapi32.dll', 'olepro32.dll', 'mapi32.dll', 'netapi32.dll', 'quartz.dll',
    'amstream.dll', 'dbghelp.dll', 'psapi.dll', 'setupapi.dll', 'iphlpapi.dll', 'crypt32.dll', 'secur32.dll',
}
# Middleware a game ships in its folder, and what the toolkit has for it.
MIDDLEWARE = {
    'mss32.dll': ('Miles Sound System', 'win32hle/mss.c: the digital driver, samples and streams (PCM, IMA '
                  'ADPCM; a stream from an open file handle too), CD audio, the MP3 ASI codec. Not yet: MIDI/XMIDI '
                  "sequences, 3D providers. A game that reaches into Miles' own DirectSound structures runs with "
                  'hle_mss_waveout_only = 1 in its port (Commandos does)'),
    'mss16.dll': ('Miles Sound System (16-bit thunk)', 'not needed: the 32-bit side is what runs'),
    'binkw32.dll': ('Bink video', 'win32hle/bink.c on ffmpeg (HLE_WITH_FFMPEG)'),
    'smackw32.dll': ('Smacker video', 'not in win32hle yet (ffmpeg decodes Smacker)'),
    'ir50_32.dll': ('Indeo 5 codec', 'a VfW codec: ffmpeg decodes Indeo 5'),
    'ir41_32.dll': ('Indeo 4 codec', 'a VfW codec: ffmpeg decodes Indeo 4'),
    'ir32_32.dll': ('Indeo 3 codec', 'a VfW codec: ffmpeg decodes Indeo 3'),
    'msvcrt.dll': ('the MSVC C runtime, as a DLL', 'not in win32hle: lift msvcrt.dll with the game, or answer the CRT'),
    'msvcrt20.dll': ('the MSVC 2.0 C runtime', 'not in win32hle'),
    'msvcp60.dll': ('the MSVC C++ library', 'not in win32hle: lift it with the game'),
    'mfc42.dll': ('MFC 4.2', 'not in win32hle: lift it with the game'),
    'glide2x.dll': ('3dfx Glide 2', 'not in win32hle'),
    'glide3x.dll': ('3dfx Glide 3', 'not in win32hle'),
    'dplayx.dll': ('DirectPlay', 'not in win32hle'),
    'dplay.dll': ('DirectPlay 1', 'not in win32hle'),
}
WINSOCK = {'wsock32.dll': 'wsock32', 'ws2_32.dll': 'wsock32'}

# COM classes and interfaces worth knowing a game names. (guid, name, area)
GUIDS = [
    ('D7B70EE0-4340-11CF-B063-0020AFC2CD35', 'CLSID_DirectDraw', 'DirectDraw'),
    ('6C14DB80-A733-11CE-A521-0020AF0BE560', 'IID_IDirectDraw', 'DirectDraw'),
    ('B3A6F3E0-2B43-11CF-A2DE-00AA00B93356', 'IID_IDirectDraw2', 'DirectDraw'),
    ('9C59509A-39BD-11D1-8C4A-00C04FD930C5', 'IID_IDirectDraw4', 'DirectDraw'),
    ('15E65EC0-3B9C-11D2-B92F-00609797EA5B', 'IID_IDirectDraw7', 'DirectDraw 7 (not in win32hle)'),
    ('6C14DB81-A733-11CE-A521-0020AF0BE560', 'IID_IDirectDrawSurface', 'DirectDraw'),
    ('57805885-6EEC-11CF-9441-A82303C10E27', 'IID_IDirectDrawSurface2', 'DirectDraw'),
    ('DA044E00-69B2-11D0-A1D5-00AA00B8DFBB', 'IID_IDirectDrawSurface3', 'DirectDraw'),
    ('0B2B8630-AD35-11D0-8EA6-00609797EA5B', 'IID_IDirectDrawSurface4', 'DirectDraw'),
    ('06675A80-3B9B-11D2-B92F-00609797EA5B', 'IID_IDirectDrawSurface7', 'DirectDraw 7 (not in win32hle)'),
    ('47D4D946-62E8-11CF-93BC-444553540000', 'CLSID_DirectSound', 'DirectSound'),
    ('279AFA83-4981-11CE-A521-0020AF0BE560', 'IID_IDirectSound', 'DirectSound'),
    ('279AFA85-4981-11CE-A521-0020AF0BE560', 'IID_IDirectSoundBuffer', 'DirectSound'),
    ('279AFA84-4981-11CE-A521-0020AF0BE560', 'IID_IDirectSound3DListener', 'DirectSound 3D'),
    ('279AFA86-4981-11CE-A521-0020AF0BE560', 'IID_IDirectSound3DBuffer', 'DirectSound 3D'),
    ('89521360-AA8A-11CF-BFC7-444553540000', 'IID_IDirectInputA', 'DirectInput'),
    ('5944E662-AA8A-11CF-BFC7-444553540000', 'IID_IDirectInput2A', 'DirectInput'),
    ('6F1D2B60-D5A0-11CF-BFC7-444553540000', 'GUID_SysMouse', 'DirectInput'),
    ('6F1D2B61-D5A0-11CF-BFC7-444553540000', 'GUID_SysKeyboard', 'DirectInput'),
    ('3BBA0080-2421-11CF-A31A-00AA00B93356', 'IID_IDirect3D', 'Direct3D (DX3/5: not in win32hle)'),
    ('6AAE1EC1-662A-11D0-889D-00AA00BBB76A', 'IID_IDirect3D2', 'Direct3D (DX5: not in win32hle)'),
    ('BB223240-E72B-11D0-A9B4-00AA00C0993E', 'IID_IDirect3D3', 'Direct3D 6'),
    ('F5049E77-4861-11D2-A407-00A0C90629A8', 'IID_IDirect3D7', 'Direct3D 7 (not in win32hle)'),
    ('E436EBB3-524F-11CE-9F53-0020AF0BA770', 'CLSID_FilterGraph', 'DirectShow'),
    ('56A868A9-0AD4-11CE-B03A-0020AF0BA770', 'IID_IGraphBuilder', 'DirectShow'),
    ('56A868B1-0AD4-11CE-B03A-0020AF0BA770', 'IID_IMediaControl', 'DirectShow'),
    ('56A868B6-0AD4-11CE-B03A-0020AF0BA770', 'IID_IMediaEvent', 'DirectShow'),
    ('56A868C0-0AD4-11CE-B03A-0020AF0BA770', 'IID_IMediaEventEx', 'DirectShow'),
    ('56A868B2-0AD4-11CE-B03A-0020AF0BA770', 'IID_IMediaPosition', 'DirectShow'),
    ('56A868B3-0AD4-11CE-B03A-0020AF0BA770', 'IID_IBasicAudio', 'DirectShow'),
    ('56A868B4-0AD4-11CE-B03A-0020AF0BA770', 'IID_IVideoWindow', 'DirectShow'),
    ('56A868B5-0AD4-11CE-B03A-0020AF0BA770', 'IID_IBasicVideo', 'DirectShow'),
    ('36B73880-C2C8-11CF-8B46-00805F6CEF60', 'IID_IMediaSeeking', 'DirectShow'),
    ('49C47CE5-9BA4-11D0-8212-00C04FC32C45', 'CLSID_AMMultiMediaStream', 'DirectShow streams'),
    ('BEBE595C-9A6F-11D0-8FDE-00C04FD9189D', 'IID_IAMMultiMediaStream', 'DirectShow streams'),
    ('B502D1BC-9A57-11D0-8FDE-00C04FD9189D', 'IID_IMultiMediaStream', 'DirectShow streams'),
    ('F4104FCE-9A70-11D0-8FDE-00C04FD9189D', 'IID_IDirectDrawMediaStream', 'DirectShow streams'),
    ('F4104FCF-9A70-11D0-8FDE-00C04FD9189D', 'IID_IDirectDrawStreamSample', 'DirectShow streams'),
    ('A35FF56A-9FDA-11D0-8FDF-00C04FD9189D', 'MSPID_PrimaryVideo', 'DirectShow streams'),
    ('A35FF56B-9FDA-11D0-8FDF-00C04FD9189D', 'MSPID_PrimaryAudio', 'DirectShow streams'),
    ('D2AC2881-B39B-11D1-8704-00600893B1BD', 'CLSID_DirectMusicPerformance', 'DirectMusic (not in win32hle)'),
    ('D2AC2892-B39B-11D1-8704-00600893B1BD', 'CLSID_DirectMusicLoader', 'DirectMusic (not in win32hle)'),
    ('D1EB6D20-8923-11D0-9D97-00A0C90A43CB', 'CLSID_DirectPlay', 'DirectPlay (not in win32hle)'),
]
# Areas win32hle serves; the rest are gaps.
SERVED = {'DirectDraw', 'DirectSound', 'DirectSound 3D', 'DirectInput', 'Direct3D 6', 'DirectShow streams'}


def guid_bytes(s):
    p = s.split('-')
    d1, d2, d3 = int(p[0], 16), int(p[1], 16), int(p[2], 16)
    return d1.to_bytes(4, 'little') + d2.to_bytes(2, 'little') + d3.to_bytes(2, 'little') + bytes.fromhex(p[3] + p[4])


def shim_names(files):
    """{name} a host can answer: every entry of the win32hle_* tables (what
    recomp_host_init registers) and of any extra shim files."""
    names, ordinals = set(), {}
    head = re.compile(r'win32hle_shim\s+(\w+)\s*\[\s*\]\s*=\s*\{')
    for path in files:
        src = open(path, encoding='latin-1').read()
        for m in head.finditer(src):
            tname = m.group(1)
            if path.startswith(HLE) and not tname.startswith('win32hle_'):
                continue                              # a COM vtable or a module-private table
            depth, i, quote = 1, m.end(), False       # the table's body: to its matching brace
            while i < len(src) and depth:
                c = src[i]
                if quote:
                    if c == '\\':
                        i += 1
                    elif c == '"':
                        quote = False
                elif c == '"':
                    quote = True
                elif c == '{':
                    depth += 1
                elif c == '}':
                    depth -= 1
                i += 1
            body = src[m.end():i]
            for e in re.finditer(r'SHIM2\(\s*(\d+)\s*,\s*"([^"]+)"', body):
                ordinals[int(e.group(1))] = e.group(2)
                names.add(e.group(2))
            for e in re.finditer(r'\{\s*"([^"]+)"\s*,\s*[A-Za-z_]\w*', body):
                names.add(e.group(1))
    return names, ordinals


def find_in(folder, name):
    for f in os.listdir(folder):
        if f.lower() == name.lower():
            return os.path.join(folder, f)
    return None


def strings_dlls(data):
    out = set()
    for m in re.finditer(rb'([A-Za-z0-9_\-.]{2,40}\.(?:dll|DLL|Dll|drv|DRV|ax|AX|asi|ASI|m3d|M3D|flt|FLT))\x00', data):
        out.add(m.group(1).decode('latin-1').lower())
    return out


def scan(exe, extra_shims):
    names, ordinals = shim_names(sorted(glob.glob(os.path.join(HLE, '*.c'))) + list(extra_shims))
    folder = os.path.dirname(os.path.abspath(exe))
    modules, todo, seen = [], [exe], set()
    while todo:
        path = todo.pop(0)
        key = os.path.basename(path).lower()
        if key in seen:
            continue
        seen.add(key)
        pe = pefile.PE(path, fast_load=True)
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
        mod = {'name': os.path.basename(path), 'path': path, 'base': pe.OPTIONAL_HEADER.ImageBase,
               'size': pe.OPTIONAL_HEADER.SizeOfImage,
               'linker': '%d.%02d' % (pe.OPTIONAL_HEADER.MajorLinkerVersion, pe.OPTIONAL_HEADER.MinorLinkerVersion),
               'timestamp': pe.FILE_HEADER.TimeDateStamp, 'imports': {}, 'guids': [], 'dynamic': []}
        data = pe.__data__[:]                         # bytes: `in` on the mmap pefile keeps tests single bytes
        for dll in getattr(pe, 'DIRECTORY_ENTRY_IMPORT', []):
            dname = dll.dll.decode('latin-1')
            low = dname.lower()
            entries = []
            for imp in dll.imports:
                if imp.name:
                    n = imp.name.decode('latin-1')
                else:
                    n = ordinals.get(imp.ordinal, '#%d' % imp.ordinal) if low in WINSOCK else '#%d' % imp.ordinal
                entries.append({'name': n, 'answered': n in names})
            mod['imports'][dname] = entries
            if low not in SYSTEM:
                local = find_in(folder, dname)
                if local and low not in MIDDLEWARE:
                    todo.append(local)                 # the game's own DLL: lifted with it, so read its imports
        found = {}
        for g, gname, area in GUIDS:
            if guid_bytes(g) in data:
                found[gname] = area
        mod['guids'] = sorted(found.items(), key=lambda kv: (kv[1], kv[0]))
        imported = {d.lower() for d in mod['imports']}
        mod['dynamic'] = sorted(d for d in strings_dlls(data) if d not in imported and d != key)
        text = data
        mod['cxx_eh'] = bool(re.search(rb'\.\?AVexception@@|_CxxThrowException|__CxxFrameHandler', text))
        modules.append(mod)
    return modules, folder


def report(modules, folder):
    lines = []
    w = lines.append
    exe = modules[0]
    w('# Census: %s' % exe['name'])
    w('')
    w('Folder: `%s`' % folder)
    w('')
    w('| Module | Base | Size | Linker | Role |')
    w('|---|---|---|---|---|')
    for k, m in enumerate(modules):
        w('| %s | 0x%08X | 0x%X | %s | %s |' % (m['name'], m['base'], m['size'], m['linker'],
                                              'the exe: lifted' if k == 0 else 'game DLL: lift it with the exe'))
    w('')
    gaps = {}
    for m in modules:
        w('## %s' % m['name'])
        w('')
        w('| DLL | Imports | Answered | Missing |')
        w('|---|---|---|---|')
        for dname, entries in sorted(m['imports'].items(), key=lambda kv: kv[0].lower()):
            low = dname.lower()
            miss = [e['name'] for e in entries if not e['answered']]
            lifted = any(x['name'].lower() == low for x in modules)
            if lifted:
                w('| %s | %d | lifted | - |' % (dname, len(entries)))
                continue
            w('| %s | %d | %d | %s |' % (dname, len(entries), len(entries) - len(miss),
                                         ', '.join(miss[:12]) + (' ... (+%d)' % (len(miss) - 12) if len(miss) > 12 else '')
                                         if miss else '-'))
            if miss:
                gaps.setdefault(dname, []).extend(miss)
        w('')
        if m['guids']:
            areas = {}
            for gname, area in m['guids']:
                areas.setdefault(area, []).append(gname)
            w('COM named in the image:')
            w('')
            for area, gl in sorted(areas.items()):
                mark = 'served' if area in SERVED else '**gap**'
                w('- %s (%s): %s' % (area, mark, ', '.join(gl)))
            w('')
        if m['dynamic']:
            w('Loaded by name at run time (strings in the image): ' + ', '.join('`%s`' % d for d in m['dynamic']))
            w('')
        if m['cxx_eh']:
            w('C++ exceptions may be thrown (the image names them); win32hle ends the run on RaiseException.')
            w('')
    w('## What a port needs')
    w('')
    middle = sorted({d for m in modules for d in m['imports'] if d.lower() in MIDDLEWARE} |
                    {d for m in modules for d in m['dynamic'] if d in MIDDLEWARE})
    for d in middle:
        what, status = MIDDLEWARE[d.lower()]
        w('- **%s** (%s): %s' % (what, d, status))
    com_gaps = sorted({area for m in modules for _, area in m['guids'] if area not in SERVED})
    for area in com_gaps:
        w('- **%s**: named by the game; win32hle has no answer yet' % area)
    for dname, miss in sorted(gaps.items(), key=lambda kv: kv[0].lower()):
        if dname.lower() in MIDDLEWARE:
            continue
        w('- %s: %d imports to write: %s' % (dname, len(set(miss)), ', '.join(sorted(set(miss)))))
    if not middle and not com_gaps and not gaps:
        w('- nothing: every import is answered')
    w('')
    total = sum(len(e) for m in modules for d, e in m['imports'].items()
                if not any(x['name'].lower() == d.lower() for x in modules))
    missing = sum(len(v) for v in gaps.values())
    w('%d imports in all, %d answered, %d missing.' % (total, total - missing, missing))
    return '\n'.join(lines) + '\n', missing


def main():
    ap = argparse.ArgumentParser(description='what a Win32 game asks of Windows, against win32hle')
    ap.add_argument('exe')
    ap.add_argument('--shims', nargs='*', default=[], help="a host's own shim sources (their tables count as answers)")
    ap.add_argument('--md', help='write the report here too')
    ap.add_argument('--json', help='the raw census as JSON')
    ap.add_argument('--strict', action='store_true', help='exit 1 when an import is missing')
    a = ap.parse_args()
    modules, folder = scan(a.exe, a.shims)
    text, missing = report(modules, folder)
    sys.stdout.write(text)
    if a.md:
        open(a.md, 'w').write(text)
    if a.json:
        json.dump(modules, open(a.json, 'w'), indent=1)
    return 1 if a.strict and missing else 0


if __name__ == '__main__':
    sys.exit(main())
