"""Tests for tools/scan_package.py on invented folders (no real package needed).

Run: python -X utf8 tests/test_scan_package.py
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCAN_PY = ROOT / "tools" / "scan_package.py"
SCAN_SH = ROOT / "tools" / "scan_package.sh"
PACKAGE_WINDOWS = ROOT / "tools" / "package_windows.sh"

ACCOUNT = "account / machine name"
ABSOLUTE = "absolute paths (C:\\Users, D:)"
KEYS = "keys and packages"
ASSETS = "game asset names"
WARN = "development process"
LABELS = [ACCOUNT, ABSOLUTE, KEYS, ASSETS, WARN]


def run_scan(folder, local_scan):
    env = dict(os.environ)
    env["LOCAL_SCAN"] = str(local_scan)
    return subprocess.run(
        [sys.executable, "-X", "utf8", str(SCAN_PY), str(folder)],
        capture_output=True, text=True, encoding="utf-8", errors="replace", env=env)


def parse(proc):
    counts = {}
    sections = {}
    hits = []
    last_lines = proc.stdout.splitlines()
    for line in last_lines:
        m = re.match(r"^  (.+?)\s+(\d+) files$", line)
        if m and m.group(1).strip() in LABELS:
            label = m.group(1).strip()
            counts[label] = int(m.group(2))
            sections[label] = hits
            hits = []
        elif line.startswith("    "):
            hits.append(line.strip())
    return counts, sections, last_lines


def fresh(base, name, files, local_content=None):
    """An invented package folder plus the LOCAL_SCAN path to use for it."""
    folder = base / name / "pkg"
    folder.mkdir(parents=True)
    for rel, data in files.items():
        path = folder / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    if local_content is None:
        local_scan = base / (name + "-missing-local.scan")
    else:
        local_scan = base / (name + "-local.scan")
        local_scan.write_text(local_content, encoding="utf-8")
    return folder, local_scan


def check(base, name, files, label, filename, exit_code, local_content=None, count=1):
    folder, local_scan = fresh(base, name, files, local_content)
    proc = run_scan(folder, local_scan)
    counts, sections, _ = parse(proc)
    assert proc.returncode == exit_code, (
        "%s: exit %d, expected %d\n%s\n%s" % (name, proc.returncode, exit_code, proc.stdout, proc.stderr))
    assert counts.get(label) == count, (
        "%s: %r count %r, expected %d\n%s" % (name, label, counts.get(label), count, proc.stdout))
    if filename is not None:
        assert filename in sections.get(label, []), (
            "%s: %r not listed under %r: %r\n%s" % (name, filename, label, sections.get(label), proc.stdout))
    return proc, counts, sections


def as_text(needle):
    return ("before %s after\n" % needle).encode("utf-8")


def as_binary_ascii(needle):
    return b"\x00\xff\x01\x02\x03" + needle.encode("ascii") + b"\x00\xff\x01\x02"


def as_binary_utf16(needle):
    return b"\xff\x00\x01\x02\x03" + needle.encode("utf-16-le") + b"\x00\xff\x01\x02"


RULE_NEEDLES = [
    (ACCOUNT, "C:\\Users\\Somebody\\file.txt", 1),
    (ABSOLUTE, "D:\\ABCDE-file", 1),
    (KEYS, "prod.keys", 1),
    (ASSETS, "level.bfres", 1),
    (WARN, "player 1", 0),
]


def case_every_rule_every_encoding(base):
    for index, (label, needle, exit_code) in enumerate(RULE_NEEDLES):
        check(base, "rule%d-text" % index, {"case.txt": as_text(needle)},
              label, "case.txt", exit_code)
        check(base, "rule%d-ascii" % index, {"case.bin": as_binary_ascii(needle)},
              label, "case.bin", exit_code)
        check(base, "rule%d-utf16" % index, {"case.bin": as_binary_utf16(needle)},
              label, "case.bin", exit_code)


def case_exceptions(base):
    # Third-party strings proven harmless: they match a rule and its ignore pattern, so no count.
    proc, counts, _ = check(base, "exc-barney-text",
                            {"case.txt": as_text("C:\\Users\\Barney\\file.txt")},
                            ACCOUNT, None, 0, count=0)
    assert counts[ABSOLUTE] == 0, proc.stdout
    proc, counts, _ = check(base, "exc-barney-utf16",
                            {"case.bin": as_binary_utf16("C:\\Users\\Barney\\file.txt")},
                            ACCOUNT, None, 0, count=0)
    assert counts[ABSOLUTE] == 0, proc.stdout
    check(base, "exc-pyfile",
          {"case.txt": as_text("C:\\Users\\PyFile_OpenCode\\file.txt")},
          ACCOUNT, None, 1, count=0)
    check(base, "exc-ci-root",
          {"case.txt": as_text("D:\\a\\unicorn\\D:\\ABCDE")},
          ABSOLUTE, None, 0, count=0)
    check(base, "exc-mingw",
          {"case.txt": as_text("D:\\W\\B\\src\\mingw-w64 D:\\ABCDE")},
          ABSOLUTE, None, 0, count=0)
    check(base, "exc-ci-short",
          {"case.txt": as_text("D:\\a\\_work\\1\\s\\file")},
          ABSOLUTE, None, 0, count=0)


def case_warn_and_clean(base):
    proc, counts, _ = check(base, "warn-only",
                            {"case.txt": as_text("player 2 and the owner")},
                            WARN, "case.txt", 0, count=1)
    assert "scan: nothing to remove" in proc.stdout, proc.stdout

    folder, local_scan = fresh(base, "clean", {
        "hello.txt": b"hello world\nnothing to see here\n",
        "data.bin": b"\x00\x01\x02binary\x00\xffdata\x00",
        "data/pipe_keys3.bin": b"\x00" * 123,
    })
    proc = run_scan(folder, local_scan)
    counts, _, _ = parse(proc)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert all(counts.get(label) == 0 for label in LABELS), proc.stdout
    assert "  game folders (exefs/, romfs/)" in proc.stdout, proc.stdout
    assert re.search(r"data/pipe_keys3\.bin\s+123 bytes", proc.stdout), proc.stdout
    assert "(local.scan not found" in proc.stdout, proc.stdout
    assert proc.stdout.rstrip().endswith("scan: nothing to remove"), proc.stdout

    folder, local_scan = fresh(base, "empty", {})
    proc = run_scan(folder, local_scan)
    counts, _, _ = parse(proc)
    assert proc.returncode == 0 and all(counts.get(label) == 0 for label in LABELS), proc.stdout
    assert "(0 files dumped" in proc.stdout, proc.stdout


def case_block_boundaries(base):
    # Needles placed so they straddle the classic read-block sizes (4096, 65536).
    big_ascii = bytearray(b"\x00" * 9000)
    big_ascii[4093:4093 + 9] = b"prod.keys"
    big_utf16 = bytearray(b"\x00" * 70000)
    needle = "title.keys".encode("utf-16-le")
    big_utf16[65535:65535 + len(needle)] = needle
    check(base, "straddle", {
        "big-ascii.bin": bytes(big_ascii),
        "big-utf16.bin": bytes(big_utf16),
    }, KEYS, "big-ascii.bin", 1, count=2)


def case_split_needle(base):
    # A pattern cut by a non-printable byte is two strings, never one match.
    check(base, "split-ascii", {"case.bin": b"\x00prod\x00.keys\x00"},
          KEYS, None, 0, count=0)
    check(base, "split-utf16",
          {"case.bin": "prod".encode("utf-16-le") + b"\xff\xff" + ".keys".encode("utf-16-le")},
          KEYS, None, 0, count=0)


def case_game_folder(base):
    folder, local_scan = fresh(base, "game-folder", {
        "exefs/main.nso.txt": b"harmless words here\n",
        "clean.txt": b"harmless words here\n",
    })
    proc = run_scan(folder, local_scan)
    assert proc.returncode == 1, proc.stdout
    m = re.search(r"game folders \(exefs/, romfs/\)\s+(\d+)", proc.stdout)
    assert m and m.group(1) == "1", proc.stdout
    assert proc.stdout.rstrip().endswith("scan: SOMETHING MUST NOT BE THERE (see above)"), proc.stdout


def case_local_scan(base):
    local_content = (
        "# invented local patterns\n"
        "\n"
        "InventedName42\n"
        "  Invented   SpacedName   # trailing words are dropped\n"
    )
    proc, counts, sections = check(base, "local-invented", {
        "a.txt": as_text("InventedName42"),
        "b.bin": as_binary_utf16("Invented SpacedName"),
    }, ACCOUNT, "a.txt", 1, local_content=local_content, count=2)
    assert "b.bin" in sections[ACCOUNT], proc.stdout
    assert "local.scan not found" not in proc.stdout, proc.stdout
    for label in LABELS[1:]:
        assert counts.get(label) == 0, (label, proc.stdout)


def case_personal_only_first_rule(base):
    # Personal patterns ran only on the first rule in the old script; the same name
    # must not be counted by the other four (warn-only included).
    proc, counts, sections = check(base, "personal-first-only", {
        "a.txt": as_text("InventedName42"),
    }, ACCOUNT, "a.txt", 1, local_content="InventedName42\n", count=1)
    for label in LABELS[1:]:
        assert counts.get(label) == 0, (label, proc.stdout)
        assert "a.txt" not in sections.get(label, []), (label, proc.stdout)


def _load_scan_module():
    import importlib.util
    spec = importlib.util.spec_from_file_location("scan_package_under_test", SCAN_PY)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _run_scan_in_process(module, folder, local_scan, patch):
    import builtins
    import contextlib
    import io
    old_env = os.environ.get("LOCAL_SCAN")
    os.environ["LOCAL_SCAN"] = str(local_scan)
    real_open = builtins.open
    real_scandir = os.scandir
    builtins.open, os.scandir = patch(real_open, real_scandir)
    out = io.StringIO()
    try:
        with contextlib.redirect_stdout(out):
            code = module.main([str(folder)])
    finally:
        builtins.open = real_open
        os.scandir = real_scandir
        if old_env is None:
            os.environ.pop("LOCAL_SCAN", None)
        else:
            os.environ["LOCAL_SCAN"] = old_env
    return code, out.getvalue()


def case_unreadable(base):
    # What cannot be read is not clean: it gets its own "could not be read" line,
    # names the path and makes the scan fail.
    import builtins  # noqa: F401  (patch applied inside _run_scan_in_process)
    module = _load_scan_module()

    folder, local_scan = fresh(base, "unreadable-file", {
        "case.txt": as_text("hello world"),
        "ok.txt": b"harmless words here\n",
    })
    target = os.path.abspath(str(folder / "case.txt"))

    def patch_file_open(real_open, real_scandir):
        def failing_open(file, *args, **kwargs):
            if os.path.abspath(str(file)) == target:
                raise OSError("locked for test")
            return real_open(file, *args, **kwargs)
        return failing_open, real_scandir

    code, out = _run_scan_in_process(module, folder, local_scan, patch_file_open)
    assert code == 1, out
    assert "case.txt" in out, out
    assert re.search(r"could not be read\s+1 files", out), out
    assert "scan: nothing to remove" not in out, out

    folder, local_scan = fresh(base, "unreadable-dir", {
        "lockeddir/secret.txt": b"harmless words here\n",
        "ok.txt": b"harmless words here\n",
    })
    locked = os.path.abspath(str(folder / "lockeddir"))

    def patch_dir_scandir(real_open, real_scandir):
        def failing_scandir(path="."):
            if os.path.abspath(str(path)) == locked:
                raise OSError("locked for test")
            return real_scandir(path)
        return real_open, failing_scandir

    code, out = _run_scan_in_process(module, folder, local_scan, patch_dir_scandir)
    assert code == 1, out
    assert "lockeddir" in out, out
    assert re.search(r"could not be read\s+1 files", out), out
    assert "scan: nothing to remove" not in out, out


def case_root_target(base):
    # A single file handed over as the target is scanned by itself (as the old
    # find-based script did); a target that does not exist cannot be read.
    folder, local_scan = fresh(base, "root-file", {"one.txt": as_text("prod.keys")})
    proc = run_scan(folder / "one.txt", local_scan)
    counts, _, _ = parse(proc)
    assert proc.returncode == 1, proc.stdout
    assert counts.get(KEYS) == 1, proc.stdout

    proc = run_scan(base / "root-missing" / "nope", local_scan)
    assert proc.returncode == 1, proc.stdout
    assert re.search(r"could not be read\s+1 files", proc.stdout), proc.stdout
    assert "scan: nothing to remove" not in proc.stdout, proc.stdout


def case_sources(base):
    # The new scan opens no other program; the shell entry point only calls it.
    source = SCAN_PY.read_text(encoding="utf-8")
    for forbidden in ("subprocess", "os.system", "Popen"):
        assert forbidden not in source, "scan_package.py mentions %r" % forbidden
    wrapper = SCAN_SH.read_text(encoding="utf-8")
    assert "scan_package.py" in wrapper, wrapper
    for forbidden in ("strings", "grep"):
        assert forbidden not in wrapper, "scan_package.sh still uses %r" % forbidden
    # package_windows.sh fails (last line) when the scan finds something.
    lines = [line for line in PACKAGE_WINDOWS.read_text(encoding="utf-8").splitlines() if line.strip()]
    assert "scan_package.sh" in lines[-1] and "exit 1" in lines[-1], lines[-1]
    assert 'scan_package.sh "$STAGE" || true' not in PACKAGE_WINDOWS.read_text(encoding="utf-8")


def main():
    cases = [
        case_every_rule_every_encoding,
        case_exceptions,
        case_warn_and_clean,
        case_block_boundaries,
        case_split_needle,
        case_game_folder,
        case_local_scan,
        case_personal_only_first_rule,
        case_unreadable,
        case_root_target,
        case_sources,
    ]
    with tempfile.TemporaryDirectory(prefix="scan-package-") as td:
        base = Path(td)
        for case in cases:
            case(base)
            print("ok - %s" % case.__name__)
    print("test_scan_package: all %d cases passed" % len(cases))
    return 0


if __name__ == "__main__":
    sys.exit(main())
