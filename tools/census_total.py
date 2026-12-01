#!/usr/bin/env python3
# REAL census (fix 29 B): walks EVERY file in extracted/romfs (decompresses the .zst in memory, inside
# census_total.c), looks for programs by the 0x12345678 header (aligned to 0x100, SPH at +0x30, stage nibble
# 1..5) and by 0x12345679 (compute), and translates them with the default keys (GLSL -> SPIR-V with shaderc,
# in parallel). Output: programs per file, failures grouped by instruction (13-bit opcode and its name) and a
# JSON with the failing ones.
# usage: census_total.py [raiz=extracted/romfs] [jobs=8]
import json, os, subprocess, sys, collections, concurrent.futures

ROOT = sys.argv[1] if len(sys.argv) > 1 else "extracted/romfs"
JOBS = int(sys.argv[2]) if len(sys.argv) > 2 else 8
EXE = "build_dev/census_total.exe"

files = []
for dirpath, _, names in os.walk(ROOT):
    for n in names:
        files.append(os.path.join(dirpath, n))
files.sort()
print(f"{len(files)} files under {ROOT}")

# small chunks: the Windows command line has a limit (~32 KB)
chunks = [files[i:i + 40] for i in range(0, len(files), 40)]

def run_batch(batch):
    p = subprocess.run([EXE] + batch, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return p.stdout, p.stderr

per_file = []   # (path, total, ok, fail)
fails = []      # {file, off, reason, op13, name}
op_tally = collections.Counter()   # (op13, name) -> number of programs failing on that instruction
reason_tally = collections.Counter()

with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as ex:
    for out, err in ex.map(run_batch, chunks):
        if err.strip():
            print("STDERR:", err.strip()[:500], file=sys.stderr)
        for ln in out.splitlines():
            if ln.startswith("SUMMARY\t"):
                _, path, js = ln.split("\t", 2)
                d = json.loads(js)
                per_file.append((path, d["total"], d["ok"], d["fail"]))
            elif ln.startswith("FILE\t"):
                _, path, js = ln.split("\t", 2)
                try:
                    flist = json.loads(js)
                except json.JSONDecodeError:
                    print(f"broken JSON from {path}: {js[:200]!r}", file=sys.stderr)
                    continue
                for f in flist:
                    f["file"] = path
                    fails.append(f)
                    op_tally[(f["op13"], f["name"] or f"op {f['op13']:03x}")] += 1
                    reason_tally[f["reason"].split(" op=")[0]] += 1

per_file.sort(key=lambda t: -t[1])
tot = sum(t for _, t, _, _ in per_file)
ok = sum(o for _, _, o, _ in per_file)
print(f"\n== TOTAL: {tot} programs, {ok} ok, {tot - ok} failures ==\n")
print("== files with the most programs ==")
for path, t, o, fl in per_file[:15]:
    if t or fl:
        print(f"{t:6} ok {o:6} FAIL {fl:4}  {path}")
print("\n== failures per instruction (13-bit opcode) ==")
for (op, nm), n in op_tally.most_common(20):
    print(f"{n:6}  op={op:03x} ({nm})")
print("\n== failures per reason ==")
for r, n in reason_tally.most_common(15):
    print(f"{n:6}  {r}")

with open("build_dev/census_failures.json", "w", encoding="utf-8") as f:
    json.dump({"total": tot, "ok": ok, "fail": tot - ok, "por_instruccion": [
        {"op13": op, "name": nm, "count": n} for (op, nm), n in op_tally.most_common()],
        "failures": fails}, f, ensure_ascii=False, indent=1)
print(f"\nJSON: build_dev/census_failures.json ({len(fails)} failures)")
