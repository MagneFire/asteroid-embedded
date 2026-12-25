#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Check C string literals for printf specifiers outside src/lib/fmt.c's subset.
fmt.c implements flags '-' and '0', digit width, precision (digits or '*') on %s,
length modifiers h/hh/l/z (32-bit, ignored), and conversions c s d i u x X p %%.
GCC's -Wformat checks types against the full C standard, so this catches valid C
specifiers like %o, %f, %lld, %#x, or numeric precision that fmt.c does not handle."""

import pathlib, re, sys

TOKEN = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\[\s\S]|[^"\\])*"|\'(?:\\[\s\S]|[^\'\\])*\'')
# %l[ is a label in asm goto.
SPEC = re.compile(r"%(?!l\[)(?:%|(?P<body>[-+ #0'*0-9.$]*(?:hh|ll|[hljztL])*[a-zA-Z]))")
VALID = re.compile(
    r"^(?:-*[0-9]*(?:\.(?:\*|[0-9]*))?s|-*[0-9]*[cp]|[-0]*[0-9]*(?:hh|[hlz])?[diuxX])$"
)


def check_file(path):
    text = path.read_text(encoding="utf-8", errors="replace")
    errors = 0
    for m in TOKEN.finditer(text):
        tok = m.group(0)
        if not tok.startswith('"') or "%" not in tok:
            continue
        line = text.count("\n", 0, m.start()) + 1
        for sm in SPEC.finditer(tok[1:-1]):
            body = sm.group("body")
            if body is not None and not VALID.match(body):
                print(f"{path}:{line}: unsupported format specifier %{body}", file=sys.stderr)
                errors += 1
    return errors


def iter_sources(paths):
    for raw in paths:
        p = pathlib.Path(raw)
        if p.is_dir():
            for child in sorted(p.rglob("*.[ch]")):
                yield child
        else:
            yield p


def main():
    paths = sys.argv[1:] or ["src"]
    errors = sum(check_file(p) for p in iter_sources(paths))
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
