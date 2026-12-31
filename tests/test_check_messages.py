#!/usr/bin/env python3
"""Tests of tools/check-messages.py: a string that breaks docs/messages.md is
found wherever it stands in the source, and plain text passes."""
import importlib.util
import os
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_spec = importlib.util.spec_from_file_location('check_messages', os.path.join(ROOT, 'tools', 'check-messages.py'))
check = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(check)

ASIDE = ' (an ImageDisk capture, mounted from memory: writes are not kept)'


def rules(source):
    found = set()
    for _line, kind, _function, text in check.extract('x.cpp', source):
        found.update(check.violations(kind, text))
    return found


class Placement(unittest.TestCase):
    """The same bad text in every place a string can stand."""

    PLACES = {
        'first argument': 'void f() { fmt::print("%s"); }',
        'fill-in value': 'void f() { fmt::print("drive: {}{}\\n", path, b ? "%s" : ""); }',
        'nested choice': 'void f() { fmt::print("{}{}", p, a ? (b ? "short" : "%s") : ""); }',
        'appended': 'void f() { out += "%s"; }',
        'appended after a choice': 'void f() { out += ro ? " (read-only)" : "%s"; }',
        'returned': 'std::string f() { return "%s"; }',
        'variable': 'void f() { const std::string s = "%s"; }',
        'table entry': 'const Row kRows[] = {{1, "%s"}, {2, "ok"}};',
        'unknown call': 'void f() { somethingNew(1, "%s"); }',
        'error': 'void f() { throw MonitorError(fmt::format("{}: {}", a, "%s")); }',
        'trace': 'void f() { trace_.csp(fmt::format("{}{}", a, "%s")); }',
        'raw string': 'const char* k = R"(%s)";',
        'split literal': 'void f() { out += "x " "%s"; }',
        'show function': 'void showThing() { fmt::print("  row  {}", b ? "%s" : ""); }',
    }

    def test_found_everywhere(self):
        for name, source in self.PLACES.items():
            with self.subTest(name):
                self.assertIn('aside', rules(source % ASIDE))


class PythonTools(unittest.TestCase):
    def test_strings_but_not_docstrings(self):
        found = check.python_strings('"""Doc (the drive, when it is there)."""\nprint("%d file(s) read" % n)\n')
        self.assertEqual([(2, '%d file(s) read')], found)


class Resources(unittest.TestCase):
    def test_shown_text_only(self):
        source = ('#include "resource.h"\nIDI_APP ICON "res/a b.ico"\n'
                  'MENUITEM "Save &As...\\tCtrl+S", 1\nIDS_X "%1 file(s) read"\n')
        self.assertEqual([(3, 'Save As...'), (4, '{} file(s) read')], check.resource_strings(source))
        self.assertIn('plural', check.violations('message', '{} file(s) read'))


class Rules(unittest.TestCase):
    def broken(self, text):
        return check.violations('message', text)

    def test_asides(self):
        for text in ('drive: empty (a normal machine state, a disk IPL never needs one)',
                     ' (read-only: the guest sees a write-protected diskette)',
                     "out (the drive's cable is in)",
                     'not booted - the CSP has no request block'):
            with self.subTest(text):
                self.assertIn('aside', self.broken(text))

    def test_plain_text_passes(self):
        for text in (' (read-only)', '  image type  ImageDisk', 'code {} - {}', '(unlabeled)',
                     'sector {} is beyond the end of the disk ({} sectors)', 'tape tape0: not ready; load a tape'):
            with self.subTest(text):
                self.assertEqual([], self.broken(text))

    def test_plurals_and_citations(self):
        for place in ('void f() { sink("{} byte(s)", n); }', 'void f() { out += "#IPLBOOT byte(s)"; }'):
            with self.subTest(place):
                self.assertIn('plural', rules(place))
        self.assertIn('citation', self.broken('see RFC-1205'))

    def test_ordinary_words_in_capitals(self):
        self.assertIn('caps', self.broken('diskette drive: EMPTY'))
        self.assertNotIn('caps', self.broken('no VOL1 label; use INIT with FORMAT'))


class ResourceIds(unittest.TestCase):
    def test_a_repeated_id_is_found(self):
        header = '#define IDS_A 10\n#define IDS_B 11\n#define IDC_A 10\n'
        self.assertEqual(check.repeated_resource_ids(header, '    IDS_A "x"\n    12 "y"\n'), [])
        self.assertEqual(check.repeated_resource_ids(header + '#define IDS_C 10\n', ''), [['IDS_A', 'IDS_C']])
        self.assertEqual(check.repeated_resource_ids(header, '    11 "y"\n'), [['IDS_B', '11']])


if __name__ == '__main__':
    unittest.main()
