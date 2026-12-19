#!/usr/bin/env python3
"""Put every module Desperados runs at its fixed VA, in work/rebased/.

desperados.exe (Spellbound / THQ Nordic, GOG 1.0.2 build 22409, MSVC 2013,
SDL2 + OpenGL) is the only lifted module, and it stays at its linked base,
0x00400000, so nothing is relocated. The step is kept (and named) as in the
Commandos projects: it is where byte patches go, and catalog.py and
run_lift.py read MODULES from here. SDL2.dll and the VC++ 2013 runtime
(msvcr120/msvcp120) are not lifted: the 32-bit host loads them natively.
The image written here is also what the installed host maps at run time
(install.ps1 copies it beside the game as desperados.recomp.img).

    py -3 tools/rebase.py            # game/ -> work/rebased/
"""
import hashlib
import os
import sys
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# module -> base. Keep in step with src/runtime/host.c.
MODULES = {
    'desperados.exe': 0x00400000,   # linked base: unchanged
}
# The exe this project was made with: the GOG release of Desperados: Wanted
# Dead or Alive, setup_desperados_wanted_dead_or_alive_1.0.2-thqn_(22409).exe,
# desperados.exe linked 2018-07-19. Other versions need host.c checked.
KNOWN = {'desperados.exe': '30ca9b806318a3fee99b28529bd502f4a87b5699b7bc5f3422ffd6b0d9221b06'}
# Byte patches applied to the images, before lifting: (module, VA, the
# original bytes, the new ones). Each is checked against the original.
PATCHES = []


def rebase(raw, base):
    """The file's bytes with every HIGHLOW fixup applied for `base`."""
    pe = pefile.PE(data=raw)
    data = bytearray(pe.__data__)
    delta = (base - pe.OPTIONAL_HEADER.ImageBase) & 0xFFFFFFFF
    if delta:
        if not hasattr(pe, 'DIRECTORY_ENTRY_BASERELOC'):
            sys.exit('no relocations, cannot move to 0x%08X' % base)
        for blk in pe.DIRECTORY_ENTRY_BASERELOC:
            for e in blk.entries:
                if e.type == 3:                         # IMAGE_REL_BASED_HIGHLOW
                    off = pe.get_offset_from_rva(e.rva)
                    v = int.from_bytes(data[off:off + 4], 'little')
                    data[off:off + 4] = ((v + delta) & 0xFFFFFFFF).to_bytes(4, 'little')
                elif e.type != 0:
                    sys.exit('relocation type %d not handled' % e.type)
        off = pe.OPTIONAL_HEADER.get_file_offset() + 28  # ImageBase
        data[off:off + 4] = base.to_bytes(4, 'little')
    return bytes(data)


def find(game, name):
    for f in os.listdir(game):
        if f.lower() == name.lower():
            return os.path.join(game, f)
    sys.exit('%s not found in %s' % (name, game))


def main():
    game = os.environ.get('DESPERADOS_GAME') or os.path.join(ROOT, 'game')
    out = os.path.join(ROOT, 'work', 'rebased')
    os.makedirs(out, exist_ok=True)
    for name, base in MODULES.items():
        src = find(game, name)
        # An installed recomp: the original exe is kept beside it (install.ps1).
        orig = os.path.join(game, os.path.splitext(name)[0] + '.original.exe')
        if os.path.exists(orig):
            src = orig
        raw = open(src, 'rb').read()
        digest = hashlib.sha256(raw).hexdigest()
        if KNOWN.get(name) and digest != KNOWN[name]:
            print('warning: %s is not the known retail exe (sha256 %s); addresses may differ' % (name, digest))
        img = bytearray(rebase(raw, base))
        pe = pefile.PE(data=bytes(img))
        for mod, va, old, new in PATCHES:
            if mod != name:
                continue
            off = pe.get_offset_from_rva(va - base)
            if img[off:off + len(old)] != old:
                sys.exit('%s 0x%08X: expected %s, found %s' % (mod, va, old.hex(), img[off:off + len(old)].hex()))
            img[off:off + len(new)] = new
        open(os.path.join(out, name), 'wb').write(img)
        size = pefile.PE(data=bytes(img)).OPTIONAL_HEADER.SizeOfImage
        print('%-14s 0x%08X-0x%08X' % (name, base, base + size))


if __name__ == '__main__':
    main()
