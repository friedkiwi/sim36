#!/usr/bin/env python3
"""Black-box tests for tools/imd2flat.py over synthetic ImageDisk captures;
no diskette media is required."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "imd2flat.py"
SIZE = 128          # sector-size code 0
SECTORS = 4


def track(cyl, head, records, ids=None, truncate_map=False):
    """One IMD track: header, sector-id map and the given sector records."""
    ids = list(range(1, len(records) + 1)) if ids is None else ids
    header = bytes([0, cyl, head, len(ids), 0])
    id_map = bytes(ids)
    if truncate_map:
        return header + id_map[:-1]
    return header + id_map + b"".join(records)


def full(byte, kind=1):
    return bytes([kind]) + bytes([byte]) * SIZE


def compressed(byte, kind=2):
    return bytes([kind, byte])


def good_track(cyl, head):
    return track(cyl, head, [full((cyl * 16 + head * 8 + s) & 0xFF) for s in range(SECTORS)])


def capture(*tracks):
    return b"IMD 1.18: synthetic\r\n\x1a" + b"".join(tracks)


class Imd2FlatTests(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="sim36-imd2flat-test-"))

    def tearDown(self):
        shutil.rmtree(self.temp)

    def convert(self, data, *options, ok=True):
        source = self.temp / "disk.imd"
        source.write_bytes(data)
        out = self.temp / "out"
        result = subprocess.run([sys.executable, str(TOOL), "-o", str(out), *options, str(source)],
                                cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if ok and result.returncode != 0:
            self.fail("tool refused:\nstdout:\n%s\nstderr:\n%s" % (result.stdout, result.stderr))
        if not ok and result.returncode == 0:
            self.fail("tool unexpectedly accepted:\n%s" % result.stdout)
        image = out / "disk.img"
        return result, image.read_bytes() if image.exists() else None

    def test_good_capture_is_flattened_in_sector_id_order(self):
        interleaved = track(0, 0, [full(0xA2), full(0xA0), full(0xA3), full(0xA1)], ids=[3, 1, 4, 2])
        _, image = self.convert(capture(interleaved, good_track(1, 0)))
        self.assertEqual(len(image), 2 * SECTORS * SIZE)
        self.assertEqual(image[0], 0xA0)
        self.assertEqual(image[3 * SIZE], 0xA3)

    def test_data_error_is_refused_unless_allowed(self):
        bad = track(0, 0, [full(1), full(2, kind=5), full(3), compressed(4, kind=6)])
        result, image = self.convert(capture(bad, good_track(1, 0)), ok=False)
        self.assertIn("data error", result.stderr)
        self.assertIsNone(image)
        result, image = self.convert(capture(bad, good_track(1, 0)), "--allow-bad")
        self.assertIn("0/0/2 data error", result.stderr)
        self.assertEqual(image[SIZE], 2)          # the bytes read are kept

    def test_deleted_data_is_converted_with_a_warning(self):
        marked = track(0, 0, [full(1), full(2, kind=3), compressed(3, kind=4), full(4)])
        result, image = self.convert(capture(marked, good_track(1, 0)))
        self.assertIn("0/0/2 has a deleted-data mark", result.stderr)
        self.assertIn("0/0/3 has a deleted-data mark", result.stderr)
        self.assertEqual(image[2 * SIZE], 3)
        # A deleted-data sector that was ALSO read with an error is refused.
        both = track(0, 0, [full(1), full(2, kind=7), full(3), full(4)])
        self.convert(capture(both, good_track(1, 0)), ok=False)

    def test_truncated_sector_map_is_refused(self):
        result, _ = self.convert(capture(good_track(0, 0), track(1, 0, [], ids=[1, 2, 3], truncate_map=True)),
                                 ok=False)
        self.assertIn("truncated sector map", result.stderr)

    def test_duplicate_sector_id_is_refused(self):
        dup = track(0, 0, [full(1), full(2), full(3), full(4)], ids=[1, 2, 2, 3])
        result, _ = self.convert(capture(dup), ok=False)
        self.assertIn("sector id 2 twice", result.stderr)

    def test_duplicate_track_is_refused(self):
        result, _ = self.convert(capture(good_track(0, 0), good_track(1, 0), good_track(1, 0)), ok=False)
        self.assertIn("cylinder 1 head 0 appears twice", result.stderr)

    def test_missing_cylinder_is_refused(self):
        result, _ = self.convert(capture(good_track(0, 0), good_track(2, 0)), ok=False)
        self.assertIn("missing 1", result.stderr)

    def test_missing_head_is_refused(self):
        result, _ = self.convert(capture(good_track(0, 0), good_track(0, 1), good_track(1, 0)), ok=False)
        self.assertIn("cylinder 1 head 1 is missing", result.stderr)

    def test_unreadable_sector_is_refused_unless_allowed(self):
        hole = track(0, 0, [full(1), b"\x00", full(3), full(4)])
        self.convert(capture(hole), ok=False)
        result, image = self.convert(capture(hole), "--allow-bad")
        self.assertIn("0/0/2 unreadable", result.stderr)
        self.assertEqual(image[SIZE:2 * SIZE], bytes(SIZE))


if __name__ == "__main__":
    unittest.main()
