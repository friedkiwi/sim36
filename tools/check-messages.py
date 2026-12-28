#!/usr/bin/env python3
"""Check SIM/36's message strings against docs/messages.md.

The script reads every src/**/*.cpp and *.h, finds the string literals that
are passed to a message call (an error, a printed result, a trace channel),
and checks each against the rules:

  length     messages at most 100 characters, trace lines at most 120,
             counted per output line on the format string before fill-in
  reasoning  words that explain the emulator's reasoning (rule 3)
  citation   manual numbers, RFCs, "section n", "chapter n" (rule 4)
  caps       all-caps verdict words such as REFUSED or NOT (rule 5)
  plural     "(s)" plurals after a placeholder (rule 6)

Existing violations are listed in tools/message-baseline.txt as
path<TAB>rule<TAB>sha1(text)[:12].  The check fails on a violation that is
not in the baseline, and on a baseline line that no longer matches one, so
the baseline can only shrink.

usage: check-messages.py [--root DIR]            check (the ctest)
       check-messages.py --update                drop baseline lines that no longer match
       check-messages.py --init                  write the baseline from scratch (once, when it was created)
       check-messages.py --list [--all]          print violations (--all: baselined too)
       check-messages.py --dump                  print every extracted message with its kind
"""

import argparse
import hashlib
import os
import re
import sys

MESSAGE_LIMIT = 100
TRACE_LIMIT = 120

# --- call kinds --------------------------------------------------------------
# The kind of a literal is decided by the call it is passed to.  Wrappers
# (fmt::format, std::string, ...) are looked through to the call outside them.
WRAPPERS = {"format", "fmt::format", "std::format", "std::string", "string", "std::string_view"}
MESSAGE_CALLS = {
    "MonitorError", "runtime_error", "invalid_argument", "logic_error", "out_of_range",
    "std::runtime_error", "std::invalid_argument", "std::logic_error", "std::out_of_range",
    "storageError", "stackError", "arrayRangeError", "FirmwareError", "MediaError", "ZipError",
    "ImageDiskError", "TapeIoError", "ConfigError", "fatal", "fail", "invalid", "problem", "bad",
    "say", "log", "print", "fmt::print", "progress", "progress_", "warn", "warning", "error",
    "reportCheck", "failures.push_back", "setError", "printLine", "out", "emitLine",
}
TRACE_CALLS = {"refuse", "refuseText", "refuseWithoutNativeSvc", "event", "note"}
# Literals in these functions are data dumps or usage lines: exempt by call site.
EXEMPT_FUNCTION = re.compile(r"^(show|dump|describe|help|usage|render|list|status)([A-Z_]|$)", re.I)
# A message whose text is an indented dump line or a usage line is exempt too:
# "  field  value", "usage: ...", "break <hexaddr> [report] ...".
EXEMPT_TEXT = re.compile(r"^(usage:|  +\S|\s*$|[a-z][\w-]*( [a-z][\w-]*)*:? ?[\[<])")


def trace_call(name):
    # trace_.csp, trace_->ws, trace.diskIo, srcTrace_->line ...
    recv = re.split(r"\.|->", name)
    return len(recv) > 1 and "trace" in recv[-2].lower()


def kind_of(names):
    """names: the call frames around a literal, innermost first."""
    for n in names:
        if n is None:
            return None
        if n in WRAPPERS:
            continue
        last = re.split(r"\.|->|::", n)[-1]
        if trace_call(n):
            return "trace"
        if n in TRACE_CALLS or last in TRACE_CALLS:
            return "trace"
        if n in MESSAGE_CALLS or last in MESSAGE_CALLS:
            return "message"
        return None
    return None


# --- lexer -------------------------------------------------------------------
TOKEN = re.compile(r"""
    (?P<ws>\s+)
  | (?P<lc>//[^\n]*)
  | (?P<bc>/\*.*?\*/)
  | (?P<raw>(?:u8|u|U|L)?R"(?P<delim>[^()\\\s]{0,16})\((?P<rawbody>.*?)\)(?P=delim)")
  | (?P<str>(?:u8|u|U|L)?"(?P<body>(?:\\.|[^"\\\n])*)")
  | (?P<chr>(?:u8|u|U|L)?'(?:\\.|[^'\\\n])*')
  | (?P<num>\.?\d(?:[\w.']|[eEpP][+-])*)
  | (?P<id>[A-Za-z_]\w*)
  | (?P<op>::|->|<<|>>|[^\s\w])
""", re.S | re.X)

ESCAPES = {"n": "\n", "t": "\t", "\\": "\\", '"': '"', "'": "'", "0": "\0", "r": "\r", "a": "\a"}


def unescape(s):
    def rep(m):
        c = m.group(1)
        if c[0] in "xX":
            return chr(int(c[1:], 16)) if len(c) > 1 else ""
        if c[0] in "01234567" and len(c) > 1:
            return chr(int(c, 8))
        return ESCAPES.get(c, c)
    return re.sub(r"\\(x[0-9A-Fa-f]+|[0-7]{1,3}|.)", rep, s)


def lex(text):
    """Tokens as (kind, value, line); comments and preprocessor lines dropped."""
    out = []
    line = 1
    pos = 0
    at_line_start = True
    n = len(text)
    while pos < n:
        if at_line_start:
            m = re.match(r"[ \t]*#", text[pos:pos + 200])
            if m:  # a preprocessor directive, with its continuation lines
                end = pos
                while True:
                    nl = text.find("\n", end)
                    if nl < 0:
                        nl = n
                    if nl > 0 and text[nl - 1] == "\\":
                        end = nl + 1
                        continue
                    break
                line += text.count("\n", pos, nl)
                pos = nl
                continue
        m = TOKEN.match(text, pos)
        if not m:
            pos += 1
            continue
        k = next(g for g in ("ws", "lc", "bc", "raw", "str", "chr", "num", "id", "op") if m.group(g) is not None)
        v = m.group(0)
        if k == "raw":
            out.append(("str", m.group("rawbody"), line))
        elif k == "str":
            out.append(("str", unescape(m.group("body")), line))
        elif k in ("id", "op", "num", "chr"):
            out.append((k, v, line))
        line += v.count("\n")
        if k == "ws":
            at_line_start = at_line_start or "\n" in v
        else:
            at_line_start = False
        pos = m.end()
    return out


NOT_FUNCTIONS = {"if", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "alignof",
                 "static_assert", "noexcept", "requires"}
QUALIFIERS = {"const", "override", "final", "noexcept", "mutable", "volatile", "&", "&&"}


def call_name(toks, i):
    """The (qualified) name before the opener at toks[i], or None."""
    j = i - 1
    if j < 0:
        return None
    # skip template arguments: name<...>(
    if toks[j][1] == ">":
        depth = 0
        while j >= 0:
            if toks[j][1] == ">":
                depth += 1
            elif toks[j][1] == "<":
                depth -= 1
                if depth == 0:
                    j -= 1
                    break
            j -= 1
    if j < 0 or toks[j][0] != "id":
        return None
    parts = [toks[j][1]]
    while j >= 2 and toks[j - 1][1] in ("::", ".", "->") and toks[j - 2][0] == "id":
        parts.insert(0, toks[j - 1][1])
        parts.insert(0, toks[j - 2][1])
        j -= 2
    return "".join(parts)


def extract(path, text):
    """Messages in one file: (line, kind, function, text)."""
    toks = lex(text)
    frames = []      # [name, opener, argindex, pieces, gap, closer]
    funcs = []       # brace stack: function name or None
    match = {}       # index of ')' -> index of '('
    paren_stack = []
    results = []
    i = 0
    while i < len(toks):
        k, v, ln = toks[i]
        if k == "str":
            j = i
            s = ""
            while j < len(toks) and toks[j][0] == "str":
                s += toks[j][1]
                j += 1
            if frames:
                f = frames[-1]
                f[3].append([ln, s, f[2], f[4]])
                f[4] = False
            i = j
            continue
        if v in ("(", "{", "["):
            name = call_name(toks, i) if v != "[" else None
            if v == "{":
                fn = None
                # a function body: name(...) [qualifiers] {
                j = i - 1
                while j >= 0 and toks[j][1] in QUALIFIERS:
                    j -= 1
                if j >= 0 and toks[j][1] == ")" and j in match:
                    o = match[j]
                    cand = call_name(toks, o)
                    if cand and cand.split("::")[-1] not in NOT_FUNCTIONS and toks[o - 1][1] != "]":
                        fn = cand
                funcs.append(fn)
            if v == "(":
                paren_stack.append(i)
            frames.append([name, v, 0, [], False, {"(": ")", "{": "}", "[": "]"}[v]])
        elif v in (")", "}", "]"):
            if v == ")" and paren_stack:
                match[i] = paren_stack.pop()
            if v == "}" and funcs:
                funcs.pop()
            if frames:
                f = frames.pop()
                emit(results, f, frames, funcs)
        elif frames:
            f = frames[-1]
            if v == "," :
                f[2] += 1
                f[4] = False
            elif v == ";":
                # a statement end inside braces: flush what was collected
                emit(results, f, frames, funcs)
                f[3] = []
                f[2] = 0
            elif v in ("?", ":"):
                f[4] = "split"
            else:
                if f[4] != "split":
                    f[4] = True
        i += 1
    return results


def emit(results, f, frames, funcs):
    name, opener, _, pieces, _, _ = f
    if not pieces or opener == "[":
        return
    names = [name] + [fr[0] for fr in reversed(frames)]
    # a literal that is a fill-in argument of a format call is a value, not a message
    kind = kind_of(names)
    if kind is None:
        return
    fn = next((x for x in reversed(funcs) if x), "")
    # join pieces of the same argument; a gap between them is a placeholder
    groups = []
    first = pieces[0][2]
    for ln, s, arg, gap in pieces:
        if arg != first:
            continue  # a later argument is a fill-in value, not the message
        if groups and groups[-1][2] == arg and gap not in ("split", False):
            groups[-1][1] += "{}" + s
        elif groups and groups[-1][2] == arg and gap is False:
            groups[-1][1] += s
        else:
            groups.append([ln, s, arg])
    for ln, s, arg in groups:
        results.append((ln, kind, fn, s))


# --- rules -------------------------------------------------------------------
PLACEHOLDER = r"(\{[^{}]*\}|%[-+ #0-9.]*[a-zA-Z])"
REASONING = re.compile(
    r"\b(because|so that|which is why|rather than|faithful(ly)?|unfaithful|verbatim|"
    r"the A/36 host would|this emulator does not model|emulator decision)\b", re.I)
CITATION = re.compile(
    r"\b(S[ACY]21-\d|GA21-\d|SY21-\d|RFC ?\d+|section \d|chapter \d|§ ?\d)", re.I)
CAPS = re.compile(
    r"\b(REFUSED|UNFAITHFUL|EXPERIMENTAL|DIVERGES|PENDING|VERBATIM|FAITHFUL|NEVER|"
    r"EMULATOR DECISION)\b")
# NOT is also a mnemonic ("Boolean NOT", "(NOT TB)"): a verdict only next to a lowercase word.
CAPS_NOT = re.compile(r"\b[a-z]+[ -]+NOT\b|\bNOT[ -]+[a-z]+\b|\bNOT [A-Z]{4,}\b(?=.*\b[a-z]{3,} [a-z]{3,})")
PLURAL = re.compile(PLACEHOLDER + r"(?:[ -]+[\w'-]+){0,2}[ -]+[\w-]+\((s|es)\)")


def violations(kind, text, exempt=False):
    """Rules broken by one message.  An exempt dump or usage line skips only the length rule."""
    limit = MESSAGE_LIMIT if kind == "message" else TRACE_LIMIT
    found = []
    if not exempt and any(len(line) > limit for line in text.split("\n")):
        found.append("length")
    if REASONING.search(text):
        found.append("reasoning")
    if CITATION.search(text):
        found.append("citation")
    if CAPS.search(text) or CAPS_NOT.search(text):
        found.append("caps")
    if PLURAL.search(text):
        found.append("plural")
    return found


def digest(text):
    return hashlib.sha1(text.encode("utf-8", "surrogatepass")).hexdigest()[:12]


def scan(root):
    out = []
    src = os.path.join(root, "src")
    for dirpath, dirnames, filenames in os.walk(src):
        dirnames.sort()
        for fn in sorted(filenames):
            if not fn.endswith((".cpp", ".h")):
                continue
            p = os.path.join(dirpath, fn)
            rel = os.path.relpath(p, root).replace(os.sep, "/")
            with open(p, encoding="utf-8", errors="surrogateescape") as fh:
                text = fh.read()
            for ln, kind, func, s in extract(rel, text):
                exempt = bool(EXEMPT_FUNCTION.search(func.split("::")[-1] if func else "")) or \
                    (kind == "message" and EXEMPT_TEXT.match(s) is not None)
                out.append((rel, ln, kind, func, s, exempt))
    return out


def found_violations(root):
    v = []
    for rel, ln, kind, func, s, exempt in scan(root):
        for rule in violations(kind, s, exempt):
            v.append((rel, ln, rule, s, digest(s)))
    return v


def clip(s):
    s = s.replace("\n", "\\n")
    return s if len(s) <= 100 else s[:97] + "..."


def read_baseline(path):
    entries = []
    if os.path.exists(path):
        with open(path, encoding="utf-8") as fh:
            for line in fh:
                line = line.rstrip("\r\n")
                if line and not line.startswith("#"):
                    entries.append(tuple(line.split("\t")))
    return entries


HEADER = ("# Message-style violations that predate docs/messages.md: path<TAB>rule<TAB>sha1(text)[:12].\n"
          "# Fix a message, then run tools/check-messages.py --update; lines are only ever removed.\n")


def write_baseline(path, entries):
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(HEADER)
        for e in entries:
            fh.write("\t".join(e) + "\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap.add_argument("--baseline")
    ap.add_argument("--update", action="store_true")
    ap.add_argument("--init", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--dump", action="store_true")
    a = ap.parse_args()
    baseline = a.baseline or os.path.join(a.root, "tools", "message-baseline.txt")

    if a.dump:
        for rel, ln, kind, func, s, exempt in scan(a.root):
            print(f"{rel}:{ln}\t{kind}{' exempt' if exempt else ''}\t{func}\t{clip(s)}")
        return 0

    found = found_violations(a.root)
    keys = sorted({(rel, rule, h) for rel, ln, rule, s, h in found})

    if a.init:
        write_baseline(baseline, keys)
        print(f"message-style: baseline written with {len(keys)} entries")
        return 0

    old = read_baseline(baseline)
    oldset = set(old)
    keyset = set(keys)

    if a.update:
        kept = [e for e in old if e in keyset]
        write_baseline(baseline, kept)
        print(f"message-style: baseline {len(old)} -> {len(kept)} entries")
        new = [f for f in found if (f[0], f[2], f[4]) not in oldset]
        if new:
            print("message-style: --update only removes lines; these violations are new:")
            for rel, ln, rule, s, h in new:
                print(f"  {rel}:{ln}: {rule}: {clip(s)}")
            return 1
        return 0

    if a.list:
        for rel, ln, rule, s, h in found:
            if a.all or (rel, rule, h) not in oldset:
                print(f"{rel}:{ln}: {rule}: {clip(s)}")
        return 0

    bad = 0
    for rel, ln, rule, s, h in found:
        if (rel, rule, h) not in oldset:
            if not bad:
                print("message-style: messages that break docs/messages.md:")
            bad += 1
            print(f"  {rel}:{ln}: {rule}: {clip(s)}")
    stale = [e for e in old if e not in keyset]
    if stale:
        print("message-style: baseline lines that no longer match a message "
              "(run tools/check-messages.py --update):")
        for e in stale:
            print("  " + "\t".join(e))
    if bad or stale:
        return 1
    print(f"message-style: ok ({len(old)} baselined violations left)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
