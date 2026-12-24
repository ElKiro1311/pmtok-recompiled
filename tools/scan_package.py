#!/usr/bin/env python3
# tools/scan_package.py <folder>: checks what a package or an installed copy carries. Prints the number of matches
# for each pattern (personal data, keys, game files) and exits 1 if anything must not be there was found.
# tools/package_windows.sh runs it on the staged folder; run it by hand on an unzipped copy too.
# EVERY file is scanned, text and binary (.exe/.dll/.lib/.obj/.a/.pyd included), in ASCII and in UTF-16LE:
# compilers and linkers bake absolute paths of the build machine into object files (a real leak: the shipped
# zig toolchain's runtime libraries carried the build folder's paths inside), and an .exe/.dll
# allowlist does not see those. Each file is read whole, its strings (both encodings, 4 or more
# characters, as `strings -a` and `strings -a -e l` extract them) are taken once and every pattern
# reads them. Only the Python standard library is used. The only accepted exceptions are third-party
# strings whose content is proven harmless (below).
import os
import re
import sys

# Printable characters for both extractions: tab and printable ASCII (space to ~). This is the set
# the old pair of `strings` runs used: runs of 4 or more of these, in ASCII bytes for the first and
# in little-endian 16-bit units (the same character, then a zero byte) for the second.
_ASCII_RUN = re.compile(rb"[\x09\x20-\x7e]{4,}")
_UTF16LE_RUN = re.compile(rb"(?:[\x09\x20-\x7e]\x00){4,}")


def strings_of(data):
    """The file's strings, ASCII first and UTF-16LE second, each at least 4 characters long."""
    out = [m.group().decode("ascii") for m in _ASCII_RUN.finditer(data)]
    out += [m.group().decode("utf-16-le") for m in _UTF16LE_RUN.finditer(data)]
    return out


# Personal patterns (this account, this machine, private names) come from local.scan next to the
# repository root: it is not tracked (see .gitignore), so the public tree carries no one's names.
# local.scan.example documents the format. Generic patterns (C:\Users, @gmail, ...) live below.
def load_personal(path):
    """local.scan as the old script read it: one regex per line, comments dropped, runs of
    whitespace collapsed to one space, edges trimmed, empty lines dropped, joined with '|'."""
    entries = []
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return "", []
    for line in lines:
        line = line.split("#", 1)[0]
        line = re.sub(r"\s+", " ", line).strip()
        if line:
            entries.append(line)
    return "|".join(entries), entries


_POSIX_CLASSES = {
    "alpha": "A-Za-z",
    "digit": "0-9",
    "alnum": "A-Za-z0-9",
    "upper": "A-Z",
    "lower": "a-z",
    "xdigit": "A-Fa-f0-9",
    "space": r"\s",
    "blank": r" \t",
    "word": r"A-Za-z0-9_",
    "print": r"\x20-\x7e",
    "graph": r"\x21-\x7e",
}


def _translate_posix(pattern):
    # The old grep accepted POSIX classes ([[:alpha:]]); Python's re does not spell them that way.
    for name, replacement in _POSIX_CLASSES.items():
        pattern = pattern.replace("[:%s:]" % name, replacement)
    return pattern


def _compile(pattern):
    if not pattern:
        return None
    try:
        return re.compile(_translate_posix(pattern), re.ASCII)
    except re.error:
        return None


def _combine(personal, generic):
    # pat() in the old script: pattern = personal ones (if any) OR the generic one; never ends in |
    if generic and personal:
        return personal + "|" + generic
    return generic or personal


# Third-party strings proven to belong to the stock binaries, not to a build machine here:
#   C:\Users\Barney            python312.dll's pathlib doctest example
#   PyFile_OpenCode...         CPython's io module C API (python312.dll)
#   D:\a\_work\1\s, D:\a\1\    Microsoft's and python.org's CI roots (VCRUNTIME140*.dll, python312.dll, *.pyd)
#   D:\a\unicorn\              the unicorn PyPI sdist's CI root (unicorn.dll)
#   D:/W/B/src/mingw-w64       MSYS2's mingw-w64 CRT source root (libshaderc_shared.dll)
# The D: pattern requires a real path tail (a drive letter alone or code bytes like D:\:(L are not paths).
# Each entry: label, generic pattern, third-party pattern to ignore (or None), warn-only flag.
_GENERIC_CHECKS = [
    ("account / machine name",
     r"C:[\\/]+Users[\\/][A-Za-z0-9_-]+[\\/]|/c/Users/",
     r"PyFile_OpenCode|PyFile_SetOpenCodeHook|C:[/\\]+Users[/\\]+Barney", False),
    ("absolute paths (C:\\Users, D:)",
     r"C:[\\/]+Users[\\/]|D:[\\/][A-Za-z0-9_. -]{5,}|/c/Users/",
     r"C:[/\\]+Users[/\\]+Barney|D:[\\/]a[\\/](_work|1|unicorn)[\\/]|D:[\\/]W[\\/]B[\\/]src[\\/]mingw-w64", False),
    ("keys and packages",
     r"prod\.keys|title\.keys|\bkeys\.txt|\.nsp\b|\.xci\b|\.nca\b", None, False),
    ("game asset names",
     r"\.(bfres|bntx|bfstm|bfsha|msbt|sarc|bffnt)\b", None, False),
    ("development process",
     r"player [0-9]|the owner", None, True),
]


def _may_match_across_lines(pattern):
    # Patterns that could match a newline (or anchor to a line edge) must run line by line, as the
    # old per-file dumps did; the rest run over the joined strings with the same result per line.
    return any(token in pattern for token in (r"\s", r"\n", "[^", "^", "$", "(?s"))


class _Check:
    def __init__(self, label, pattern, ignore_pattern, warn, fallback_pattern):
        self.label = label
        self.warn = warn
        self.regex = _compile(pattern)
        if self.regex is None and fallback_pattern:
            self.regex = _compile(fallback_pattern)
        self.ignore = _compile(ignore_pattern) if ignore_pattern else None
        self.line_by_line = _may_match_across_lines(_translate_posix(pattern)) if pattern else False

    def hits(self, strings, text):
        if self.regex is None or not strings:
            return False
        if self.line_by_line:
            for line in strings:
                if self.regex.search(line) and not (self.ignore and self.ignore.search(line)):
                    return True
            return False
        for m in self.regex.finditer(text):
            if "\n" in m.group():
                continue
            start = text.rfind("\n", 0, m.start()) + 1
            end = text.find("\n", m.end())
            line = text[start:len(text) if end < 0 else end]
            if self.ignore and self.ignore.search(line):
                continue
            return True
        return False


def _build_checks(personal, entries):
    # The old script ran the personal patterns (pat ...) on the first rule only; the other
    # four rules carried their generic pattern alone, so a personal name was counted once.
    escaped = "|".join(re.escape(entry) for entry in entries)
    checks = []
    for index, (label, generic, ignore, warn) in enumerate(_GENERIC_CHECKS):
        if index == 0:
            pattern = _combine(personal, generic)
            fallback = _combine(escaped, generic) if escaped else generic
        else:
            pattern = generic
            fallback = generic
        checks.append(_Check(label, pattern, ignore, warn, fallback))
    return checks


def _windows_drive_path(path):
    # A path handed over in MSYS2 form (/d/folder) is understood by the drive form (D:/folder)
    # when the path as given does not exist here.
    if len(path) >= 2 and path[0] == "/" and path[1].isalpha() and not os.path.exists(path):
        converted = path[1].upper() + ":" + (path[2:] if len(path) > 2 else "/")
        if os.path.exists(converted):
            return converted
    return path


def _collect(root):
    """Every regular file under root (symlinks not followed), every directory in it, and every
    path that could not be read (a directory that cannot be listed, an entry that cannot be
    classified): unreadable is not clean, so those paths come back to fail the scan."""
    files = []
    dirs = []
    unreadable = []
    stack = [root]
    while stack:
        current = stack.pop()
        try:
            entries = list(os.scandir(current))
        except NotADirectoryError:
            # A single file handed over as the target is scanned by itself, as the
            # old find-based script scanned it; anything else not a directory is unreadable.
            if current == root and os.path.isfile(current):
                files.append(current)
            else:
                unreadable.append(current)
            continue
        except OSError:
            unreadable.append(current)
            continue
        for entry in entries:
            try:
                if entry.is_dir(follow_symlinks=False):
                    dirs.append(entry.path)
                    stack.append(entry.path)
                elif entry.is_file(follow_symlinks=False):
                    files.append(entry.path)
            except OSError:
                unreadable.append(entry.path)
    return files, dirs, unreadable


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if len(argv) != 1:
        print("usage: tools/scan_package.py <folder>", file=sys.stderr)
        return 2
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, ValueError):
        pass
    shown = argv[0]
    root = _windows_drive_path(argv[0])

    local = os.environ.get("LOCAL_SCAN") or os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "local.scan")
    local = _windows_drive_path(local)
    personal, entries = load_personal(local)
    checks = _build_checks(personal, entries)

    files, dirs, unreadable = _collect(root)

    def relative(path):
        if os.path.abspath(path) == os.path.abspath(root):
            return shown.replace(os.sep, "/")
        return os.path.relpath(path, root).replace(os.sep, "/")

    files.sort(key=relative)
    print("scan: %s (%d files dumped, ASCII + UTF-16LE)" % (shown, len(files)))

    hits_by_check = [[] for _ in checks]
    for path in files:
        try:
            with open(path, "rb") as f:
                data = f.read()
        except OSError:
            unreadable.append(path)
            continue
        strings = strings_of(data)
        if not strings:
            continue
        text = "\n".join(strings)
        rel = relative(path)
        for index, check in enumerate(checks):
            if check.hits(strings, text):
                hits_by_check[index].append(rel)

    if not personal:
        print("scan: (local.scan not found next to the repository: only the generic patterns run)")

    fail = False
    for check, hits in zip(checks, hits_by_check):
        for rel in hits:
            print("    %s" % rel)
        print("  %-34s %4d files" % (check.label, len(hits)))
        if hits and not check.warn:
            fail = True

    unreadable.sort(key=relative)
    for rel in [relative(path) for path in unreadable]:
        print("    %s" % rel)
    print("  %-34s %4d files" % ("could not be read", len(unreadable)))
    if unreadable:
        fail = True

    game_folders = sum(
        1 for d in dirs if os.path.basename(d) in ("exefs", "romfs"))
    root_name = os.path.basename(os.path.normpath(root))
    if root_name in ("exefs", "romfs") and os.path.isdir(root):
        game_folders += 1
    print("  %-34s %4d" % ("game folders (exefs/, romfs/)", game_folders))
    if game_folders > 0:
        fail = True

    try:
        size = os.path.getsize(os.path.join(root, "data", "pipe_keys3.bin"))
    except OSError:
        size = 0
    print("  %-34s %4d bytes (fingerprints, documented in the README)" % ("data/pipe_keys3.bin", size))

    if not fail:
        print("scan: nothing to remove")
        return 0
    print("scan: SOMETHING MUST NOT BE THERE (see above)")
    return 1


if __name__ == "__main__":
    sys.exit(main())
