#!/usr/bin/env python3
"""The first packets of an .ogv/.ogg's Vorbis stream, for the host's --vorbis-test.

    py -3 tools/ogg_headers.py game/data/cinematics/spellbound.ogv work/vorbis.pkt [N]

Writes N packets (default 3: the three headers, then audio packets after them)
as: uint32 count, then for each uint32 length and the bytes.
"""
import struct, sys

def pages(data):
    i = 0
    while True:
        i = data.find(b'OggS', i)
        if i < 0: return
        nseg = data[i + 26]
        segs = data[i + 27:i + 27 + nseg]
        serial = struct.unpack_from('<I', data, i + 14)[0]
        body = i + 27 + nseg
        yield serial, list(segs), data[body:body + sum(segs)]
        i = body + sum(segs)

def main():
    src, out = sys.argv[1], sys.argv[2]
    want = int(sys.argv[3]) if len(sys.argv) > 3 else 3
    data = open(src, 'rb').read()
    vorbis, partial, pkts = None, {}, []
    for serial, segs, body in pages(data):
        off = 0
        for s in segs:
            piece = body[off:off + s]; off += s
            partial[serial] = partial.get(serial, b'') + piece
            if s < 255:
                pkt = partial.pop(serial)
                if vorbis is None and pkt[:7] == b'\x01vorbis':
                    vorbis = serial
                if serial == vorbis:
                    pkts.append(pkt)
                    if len(pkts) == want: break
        if len(pkts) == want: break
    if vorbis is None: sys.exit('no Vorbis stream in ' + src)
    with open(out, 'wb') as f:
        f.write(struct.pack('<I', len(pkts)))
        for p in pkts: f.write(struct.pack('<I', len(p)) + p)
    print('%s: Vorbis stream %08x, %d packets (%s bytes)' % (src, vorbis, len(pkts), ', '.join(str(len(p)) for p in pkts)))

main()
