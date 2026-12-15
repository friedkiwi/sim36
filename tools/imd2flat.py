#!/usr/bin/env python3
"""imd2flat.py - convert ImageDisk (.IMD) diskette captures to the flat images
SIM/36's diskette drive attaches.

    tools/imd2flat.py [--allow-bad] [-o DIR] FILE.IMD ...

The flat layout is the byte-exact physical sector image in cylinder/head
order, which is what `attach diskette0` and `diskette insert` read (the
drive probes the VOL1 label on cylinder 0 to learn the geometry):

1. tracks in ascending (cylinder, head) order; a track the container does
   not hold is absent, a track with zero sectors contributes nothing;
2. within a track, sectors in ascending recorded sector id (never in the
   order the container stores them: some captures interleave cylinder 0);
3. every sector contributes its own track's sector size, so cylinder 0 may
   have a 128-byte-sector label track and a 256-byte-sector head 1;
4. sector ids must be exactly 1..n; a gap or a repeated id is a damaged
   capture;
5. cylinders run 0..n with none missing and none repeated, and every
   cylinder holds the same heads.

An unreadable sector (record type 0) or one ImageDisk recorded with a data
error (types 5-8) stops the conversion unless --allow-bad is given, in which
case an unreadable sector is zero-filled, a data-error sector keeps the
bytes that were read, and both are reported: an invented or damaged sector
looks exactly like a real one, so the default is to refuse.  A deleted-data
address mark (types 3, 4, 7, 8) is converted as data and reported, because
the flat image cannot carry the mark.

ImageDisk format (Dave Dunfield): an ASCII comment ended by 0x1A, then per
track a 5-byte header (mode, cylinder, head, sector count, sector-size
code), the sector-id map, an optional cylinder map (head bit 7) and head
map (head bit 6), and one record per sector: 0 = unavailable, 1/3/5/7 =
stored in full, 2/4/6/8 = one byte repeated for the whole sector; 3/4 and
7/8 carry a deleted-data mark, 5-8 a data error.
"""
import argparse
import os
import sys

SECTOR_SIZES = {0: 128, 1: 256, 2: 512, 3: 1024, 4: 2048, 5: 4096, 6: 8192}


class BadCapture(Exception):
    pass


DELETED_DATA = (3, 4, 7, 8)
DATA_ERROR = (5, 6, 7, 8)


class Sector(object):
    """One sector record: its bytes (None when unavailable) and its marks."""

    def __init__(self, body, kind):
        self.body = body
        self.kind = kind

    @property
    def deleted(self):
        return self.kind in DELETED_DATA

    @property
    def data_error(self):
        return self.kind in DATA_ERROR


def read_imd(path):
    """Return (comment, tracks); a track is (cylinder, head, sector_size,
    {sector id: Sector})."""
    with open(path, 'rb') as f:
        data = f.read()
    end = data.find(b'\x1a')
    if end < 0:
        raise BadCapture('no 0x1A comment terminator: not an ImageDisk file')
    comment = data[:end].decode('latin-1')
    p = end + 1
    tracks = []
    while p < len(data):
        if p + 5 > len(data):
            raise BadCapture('truncated track header at %d' % p)
        mode, cyl, head, nsec, code = data[p:p + 5]
        p += 5
        if code not in SECTOR_SIZES:
            raise BadCapture('bad sector-size code %d at %d' % (code, p))
        size = SECTOR_SIZES[code]
        maps = 1 + (1 if head & 0x80 else 0) + (1 if head & 0x40 else 0)
        if p + maps * nsec > len(data):
            raise BadCapture('cylinder %d head %d: truncated sector map at %d (%d sector(s) declared, '
                             '%d byte(s) left)' % (cyl, head & 0x3f, p, nsec, len(data) - p))
        ids = list(data[p:p + nsec])
        p += nsec
        if head & 0x80:
            p += nsec
        if head & 0x40:
            p += nsec
        head &= 0x3f
        seen = set()
        for sid in ids:
            if sid in seen:
                raise BadCapture('cylinder %d head %d records sector id %d twice' % (cyl, head, sid))
            seen.add(sid)
        sectors = {}
        for sid in ids:
            if p >= len(data):
                raise BadCapture('truncated sector record at %d' % p)
            kind = data[p]
            p += 1
            if kind == 0:
                sectors[sid] = Sector(None, kind)
            elif kind in (1, 3, 5, 7):
                if p + size > len(data):
                    raise BadCapture('cylinder %d head %d sector %d: truncated sector data at %d'
                                     % (cyl, head, sid, p))
                sectors[sid] = Sector(data[p:p + size], kind)
                p += size
            elif kind in (2, 4, 6, 8):
                if p >= len(data):
                    raise BadCapture('cylinder %d head %d sector %d: truncated sector data at %d'
                                     % (cyl, head, sid, p))
                sectors[sid] = Sector(bytes([data[p]]) * size, kind)
                p += 1
            else:
                raise BadCapture('unknown sector record type %d at %d' % (kind, p))
        tracks.append((cyl, head, size, sectors))
    return comment, tracks


def check_layout(tracks):
    """Refuse a capture whose tracks do not form one complete C/H grid."""
    if not tracks:
        raise BadCapture('the capture holds no tracks')
    seen = set()
    for cyl, head, _, _ in tracks:
        if (cyl, head) in seen:
            raise BadCapture('cylinder %d head %d appears twice' % (cyl, head))
        seen.add((cyl, head))
    cylinders = sorted(set(c for c, _ in seen))
    heads = sorted(set(h for _, h in seen))
    expected = list(range(0, cylinders[-1] + 1))
    if cylinders != expected:
        missing = sorted(set(expected) - set(cylinders))
        raise BadCapture('cylinders are not contiguous from 0: missing %s'
                         % ', '.join(str(c) for c in missing))
    for cyl in cylinders:
        for head in heads:
            if (cyl, head) not in seen:
                raise BadCapture('cylinder %d head %d is missing (other cylinders have head %d)'
                                 % (cyl, head, head))


def flatten(tracks, allow_bad=False):
    """Return (image bytes, complaints).  Complaints are reports the operator
    must see: sectors converted under --allow-bad and deleted-data marks."""
    check_layout(tracks)
    out = bytearray()
    complaints = []
    for cyl, head, size, sectors in sorted(tracks, key=lambda t: (t[0], t[1])):
        if not sectors:
            continue
        ids = sorted(sectors)
        if ids != list(range(1, len(ids) + 1)):
            raise BadCapture('cylinder %d head %d has sector ids %s, not 1..%d'
                             % (cyl, head, ids, len(ids)))
        for sid in ids:
            sector = sectors[sid]
            body = sector.body
            if body is None:
                if not allow_bad:
                    raise BadCapture('cylinder %d head %d sector %d is unreadable'
                                     % (cyl, head, sid))
                complaints.append('%d/%d/%d unreadable - zero filled' % (cyl, head, sid))
                body = bytes(size)
            elif sector.data_error:
                if not allow_bad:
                    raise BadCapture('cylinder %d head %d sector %d was read with a data error '
                                     '(record type %d); --allow-bad keeps the bytes read'
                                     % (cyl, head, sid, sector.kind))
                complaints.append('%d/%d/%d data error - kept as read' % (cyl, head, sid))
            if sector.deleted:
                complaints.append('%d/%d/%d has a deleted-data mark - converted as data, the mark is lost'
                                  % (cyl, head, sid))
            if len(body) != size:
                raise BadCapture('cylinder %d head %d sector %d is %d bytes, not %d'
                                 % (cyl, head, sid, len(body), size))
            out += body
    return bytes(out), complaints


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('images', nargs='+', help='ImageDisk .IMD files')
    ap.add_argument('-o', '--out', metavar='DIR', default='.',
                    help='directory for the .img files (default: current)')
    ap.add_argument('--allow-bad', action='store_true',
                    help='convert unreadable (zero-filled) and data-error sectors instead of refusing')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    status = 0
    for path in args.images:
        stem = os.path.splitext(os.path.basename(path))[0]
        target = os.path.join(args.out, stem + '.img')
        try:
            comment, tracks = read_imd(path)
            image, complaints = flatten(tracks, args.allow_bad)
        except (BadCapture, OSError) as e:
            print('%s: %s' % (path, e), file=sys.stderr)
            status = 1
            continue
        with open(target, 'wb') as f:
            f.write(image)
        first = comment.replace('\r\n', ' | ').replace('\n', ' | ').strip()
        print('%s -> %s  %d bytes, %d track(s)  [%s]' % (path, target, len(image), len(tracks), first))
        for c in complaints:
            print('%s: warning: %s' % (path, c), file=sys.stderr)
    return status


if __name__ == '__main__':
    sys.exit(main())
