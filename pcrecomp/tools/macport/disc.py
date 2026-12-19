#!/usr/bin/env python3
"""macport disc: a CD image (.cue + .bin, or a .zip of them) -> a disc folder a host mounts.

    python3 -I tools/macport/disc.py "Game (Europe).zip" --out cd/disc
    python3 -I tools/macport/disc.py game.cue --out cd/disc

Writes, under --out:
  image/      the .cue and its .bin files (copied out of a .zip; a .cue on disk is
              referenced where it is). runtime/cdda plays the audio tracks from here.
  files/      every file of the first data track's ISO 9660 file system (Joliet names
              when the disc has them), with their dates.
  disc.json   the table of contents (each track's mode, start and length in disc
              sectors, LBA 0 = 00:02:00), the volume label and the serial number Windows
              would report for it, and the files that are not whole (below).

Copy protection of 1997-2001 often hangs a few files' extents over the end of the data
track: their directory entries claim hundreds of MB, running through the audio tracks
into a later data track, and the game reads single bytes far into them (Commandos'
.AFP decoys). An ISO copy of track 1 has none of that. Here each file is written at its
full size as a sparse file: a sector in any data track of the disc is copied, a sector
in an audio track, a gap or past the end stays a hole, which is what a drive would
fail to read anyway. Such files are listed in disc.json under "partial".

Pure Python, standard library only. Treat the image as untrusted: run with -I, and
give --out a new, empty folder.
"""
import argparse
import datetime
import json
import os
import re
import shutil
import struct
import sys
import zipfile

RAW = 2352
USER = 2048
MODES = {                      # mode -> (bytes per sector in the file, user data offset)
    'MODE1/2352': (2352, 16),
    'MODE2/2352': (2352, 24),  # XA form 1
    'MODE1/2048': (2048, 0),
    'MODE2/2336': (2336, 8),
    'AUDIO': (2352, None),
}


def msf(s):
    m, sec, f = (int(x) for x in s.split(':'))
    return (m * 60 + sec) * 75 + f


def parse_cue(path):
    """[{number, mode, file, index: {0: sector in file, 1: ...}, pregap}] in disc order."""
    tracks, cur_file = [], None
    for line in open(path, encoding='latin-1'):
        w = line.strip()
        if not w:
            continue
        m = re.match(r'FILE\s+"(.*)"\s+(\S+)', w) or re.match(r'FILE\s+(\S+)\s+(\S+)', w)
        if m:
            cur_file = m.group(1)
            continue
        m = re.match(r'TRACK\s+(\d+)\s+(\S+)', w)
        if m:
            mode = m.group(2).upper()
            if mode not in MODES:
                sys.exit('track %s: mode %s is not handled' % (m.group(1), mode))
            tracks.append({'number': int(m.group(1)), 'mode': mode, 'file': cur_file, 'index': {}, 'pregap': 0})
            continue
        m = re.match(r'INDEX\s+(\d+)\s+(\d+:\d+:\d+)', w)
        if m and tracks:
            tracks[-1]['index'][int(m.group(1))] = msf(m.group(2))
            continue
        m = re.match(r'PREGAP\s+(\d+:\d+:\d+)', w)
        if m and tracks:
            tracks[-1]['pregap'] = msf(m.group(1))   # not in the file: silence the drive makes up
    if not tracks:
        sys.exit('%s: no tracks' % path)
    return tracks


class Disc:
    """The disc as sectors: where each track starts and how to read a data sector."""

    def __init__(self, cue):
        self.cue = os.path.abspath(cue)
        here = os.path.dirname(self.cue)
        self.tracks = parse_cue(cue)
        # A file's sectors follow the previous file's; a PREGAP (silence that is in
        # no file) moves every later sector on.
        base, files, virtual = 0, {}, 0
        for t in self.tracks:
            f = os.path.join(here, os.path.basename(t['file']))
            if not os.path.exists(f):
                sys.exit('%s: missing (named in the .cue)' % f)
            per = MODES[t['mode']][0]
            if f not in files:
                files[f] = base
                base += os.path.getsize(f) // per
            virtual += t['pregap']
            first = t['index'].get(1, t['index'].get(0, 0))
            t['path'], t['per'], t['file_offset'] = f, per, first
            t['start'] = files[f] + first + virtual
        self.leadout = base + virtual
        for k, t in enumerate(self.tracks):
            t['length'] = (self.tracks[k + 1]['start'] if k + 1 < len(self.tracks) else self.leadout) - t['start']
        self._fh = {}

    def track_of(self, lba):
        for t in reversed(self.tracks):
            if lba >= t['start']:
                return t if lba < t['start'] + t['length'] else None
        return None

    def read(self, lba, count=1):
        """User data of `count` sectors from lba, as a list: bytes, or None where the
        sector is not data (audio, a gap, past the end)."""
        out = []
        while count > 0:
            t = self.track_of(lba)
            if not t or t['mode'] == 'AUDIO':
                out.append(None)
                lba, count = lba + 1, count - 1
                continue
            per, off = MODES[t['mode']]
            n = min(count, t['start'] + t['length'] - lba)
            rel = lba - t['start'] + t['file_offset']
            fh = self._fh.get(t['path']) or self._fh.setdefault(t['path'], open(t['path'], 'rb'))
            fh.seek(rel * per)
            raw = fh.read(n * per)
            got = len(raw) // per
            out.extend(raw[k * per + off:k * per + off + USER] for k in range(got))
            for _ in range(n - got):
                out.append(None)
            lba, count = lba + n, count - n
        return out


def dir_records(data):
    i = 0
    while i < len(data):
        n = data[i]
        if n == 0:                                   # padding to the next sector
            i = (i // USER + 1) * USER
            continue
        rec = data[i:i + n]
        if len(rec) < 34:
            break
        yield rec
        i += n


def iso_date(b):
    y, mo, d, h, mi, s, tz = struct.unpack('6Bb', b[:7])
    try:
        dt = datetime.datetime(1900 + y, mo, d, h, mi, s, tzinfo=datetime.timezone(datetime.timedelta(minutes=15 * tz)))
        return dt.timestamp()
    except ValueError:
        return None


def safe_name(name):
    name = name.replace('\x00', '').replace('/', '_').replace('\\', '_').strip()
    return None if name in ('', '.', '..') else name


class Iso:
    def __init__(self, disc, start):
        self.disc = disc
        self.start = start
        self.pvd = disc.read(start + 16)[0]
        if not self.pvd or self.pvd[1:6] != b'CD001':
            sys.exit('no ISO 9660 volume at sector %d' % (start + 16))
        self.joliet = None
        for k in range(17, 32):
            d = disc.read(start + k)[0]
            if not d or d[1:6] != b'CD001' or d[0] == 255:
                break
            if d[0] == 2 and d[88:91] in (b'%/@', b'%/C', b'%/E'):
                self.joliet = d
                break
        vd = self.joliet or self.pvd
        label = vd[40:72].decode('utf-16-be', 'replace') if self.joliet else vd[40:72].decode('latin-1')
        self.label = label.split('\x00')[0].strip()       # Joliet pads with NULs, ISO with spaces
        self.root = vd[156:156 + 34]

    def name_of(self, rec):
        raw = rec[33:33 + rec[32]]
        if self.joliet:
            name = raw.decode('utf-16-be', 'replace')
        else:
            name = raw.decode('latin-1')
        name = name.split(';')[0]
        if not self.joliet and name.endswith('.'):
            name = name[:-1]
        return name

    def read_extent(self, lba, size):
        n = (size + USER - 1) // USER
        return b''.join(s or b'\0' * USER for s in self.disc.read(lba, n))[:size]

    def walk(self, rec=None, path=''):
        rec = rec or self.root
        lba, size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        seen = set()
        for r in dir_records(self.read_extent(lba, size)):
            if r[33] in (0, 1) and r[32] == 1:       # . and ..
                continue
            name = safe_name(self.name_of(r))
            if not name or name.lower() in seen:
                continue
            seen.add(name.lower())
            rel = os.path.join(path, name)
            if r[25] & 0x02:
                yield rel, r, True
                yield from self.walk(r, rel)
            else:
                yield rel, r, False


def windows_serial(pvd):
    """The volume serial number Windows reports for a CD (as Wine computes it)."""
    s = [0, 0, 0, 0]
    for i in range(0, USER, 4):
        for k in range(4):
            s[3 - k] = (s[3 - k] + pvd[i + k]) & 0xFF
    return (s[0] << 24) | (s[1] << 16) | (s[2] << 8) | s[3]


def extract(disc, iso, out, full=False):
    """Every file into out/files. A file that runs past the file system's own track
    (a decoy) gets only the sectors that lie in the disc's other data tracks, the
    part an ISO copy lacks and a protection check reads; inside its own track it
    overlaps other files' data, left as holes unless full (some 500 MB a decoy)."""
    own = disc.track_of(iso.start)
    partial, nfiles, total = [], 0, 0
    files = os.path.join(out, 'files')
    os.makedirs(files, exist_ok=True)
    dates = []
    for rel, rec, is_dir in iso.walk():
        dest = os.path.join(files, rel)
        if not os.path.abspath(dest).startswith(os.path.abspath(files) + os.sep):
            continue
        when = iso_date(rec[18:25])
        if is_dir:
            os.makedirs(dest, exist_ok=True)
            if when:
                dates.append((dest, when))
            continue
        lba, size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        nsec = (size + USER - 1) // USER
        decoy = own is not None and lba + nsec > own['start'] + own['length']
        holes = elsewhere = 0
        with open(dest, 'wb') as f:
            left, at = size, lba
            while left > 0:
                n = min(512, (left + USER - 1) // USER)
                end = own['start'] + own['length'] if own else 0
                if at < end:
                    n = min(n, end - at)             # a chunk stays on one side of the track's end
                if decoy and not full and at < end:
                    secs = [None] * n                # inside its own track: other files' data
                else:
                    secs = disc.read(at, n)
                for j, s in enumerate(secs):
                    k = min(USER, left)
                    if s is None:
                        f.seek(k, 1)                 # a hole: never read on the real drive either
                        holes += 1
                    else:
                        if disc.track_of(at + j) is not own:
                            elsewhere += 1
                        f.write(s[:k])
                    left -= k
                at += n
            f.truncate(size)
        if decoy:
            partial.append({'path': rel.replace(os.sep, '/'), 'size': size, 'lba': lba,
                            'sectors_from_other_tracks': elsewhere, 'hole_sectors': holes})
        if when:
            os.utime(dest, (when, when))
        nfiles += 1
        total += size
    for d, when in reversed(dates):
        os.utime(d, (when, when))
    return nfiles, total, partial


def from_zip(zpath, out):
    """Copy the .cue and its .bin files out of a zip into out/image; the .cue's path."""
    img = os.path.join(out, 'image')
    os.makedirs(img, exist_ok=True)
    with zipfile.ZipFile(zpath) as z:
        cues = [m for m in z.namelist() if m.lower().endswith('.cue')]
        if len(cues) != 1:
            sys.exit('%s: %d .cue files inside; expected one' % (zpath, len(cues)))
        for m in z.infolist():
            base = os.path.basename(m.filename)
            if not base or not base.lower().endswith(('.cue', '.bin', '.img', '.iso')):
                continue
            dest = os.path.join(img, base)
            if os.path.exists(dest) and os.path.getsize(dest) == m.file_size:
                continue
            print('  unzip %s (%s bytes)' % (base, format(m.file_size, ',')), flush=True)
            with z.open(m) as src, open(dest, 'wb') as dst:
                shutil.copyfileobj(src, dst, 4 << 20)
        return os.path.join(img, os.path.basename(cues[0]))


def main():
    ap = argparse.ArgumentParser(description='a CD image -> a disc folder a host mounts')
    ap.add_argument('image', help='a .cue (its .bin files beside it) or a .zip holding them')
    ap.add_argument('--out', required=True, help='the disc folder to make')
    ap.add_argument('--no-files', action='store_true', help='only the image and disc.json')
    ap.add_argument('--full', action='store_true',
                    help="decoys get their own track's sectors too (other files' data; large)")
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    src = a.image
    if src.lower().endswith('.zip'):
        cue = from_zip(src, out)
    elif src.lower().endswith('.cue'):
        cue = src
    else:
        sys.exit('give a .cue or a .zip')
    disc = Disc(cue)
    print('%s: %d tracks, lead-out at %d' % (os.path.basename(cue), len(disc.tracks), disc.leadout))
    for t in disc.tracks:
        print('  track %02d %-10s start %6d  length %6d  (%d:%02d)' % (
            t['number'], t['mode'], t['start'], t['length'], t['length'] // 75 // 60, t['length'] // 75 % 60))
    data = [t for t in disc.tracks if t['mode'] != 'AUDIO']
    info = {
        'cue': os.path.relpath(os.path.abspath(cue), out),
        'leadout': disc.leadout,
        'tracks': [{'number': t['number'], 'mode': t['mode'], 'start': t['start'], 'length': t['length'],
                    'file': os.path.basename(t['path'])} for t in disc.tracks],
    }
    if data:
        iso = Iso(disc, data[0]['start'])
        info['label'] = iso.label
        info['serial'] = '%08X' % windows_serial(iso.pvd)
        info['joliet'] = bool(iso.joliet)
        print('  volume "%s", serial %s-%s%s' % (iso.label, info['serial'][:4], info['serial'][4:],
                                              ', Joliet names' if iso.joliet else ''))
        if not a.no_files:
            n, total, partial = extract(disc, iso, out, a.full)
            info['files'] = 'files'
            info['partial'] = partial
            print('  %d files, %s bytes, into %s' % (n, format(total, ','), os.path.join(out, 'files')))
            for p in partial:
                print('  decoy: %s claims %s bytes, past its track; %d sectors from other data tracks, the rest holes'
                      % (p['path'], format(p['size'], ','), p['sectors_from_other_tracks']))
    audio = [t for t in disc.tracks if t['mode'] == 'AUDIO']
    if audio:
        secs = sum(t['length'] for t in audio) // 75
        print('  %d audio tracks, %d:%02d of CD music (played from the image by runtime/cdda)'
              % (len(audio), secs // 60, secs % 60))
    with open(os.path.join(out, 'disc.json'), 'w') as f:
        json.dump(info, f, indent=1)
    print('wrote %s' % os.path.join(out, 'disc.json'))


if __name__ == '__main__':
    main()
