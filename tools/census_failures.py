# census_failures.py — translates a dump from build/shader_fail/ WITHOUT opening the game (fix 27-A).
# Given the .bin of one stage (e.g. build/shader_fail/6f94cc1000_vs.bin) it looks for the _fs and the _c1 of the
# same code in the same folder, builds (once) tools/census_failures.c with the same translator the game uses and
# runs the translation with the same default keys as the census (tools/census_shaders.c): attrs/rts at 0,
# glsl=1, vs_out_mask full on FS. Prints the error as it comes.
# Usage: tools/venv/Scripts/python.exe tools/census_failures.py build/shader_fail/6f94cc1000_vs.bin
#      [--attrs 0,1,...(32)] [--rts 5,5,...(8)] [--flip_y 1] [--depth_minus_one 1] [--solo vs|fs]
import os, subprocess, sys, glob

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build", "tmp", "census_failures.exe")

def compila():
    if os.path.exists(EXE):
        return EXE
    os.makedirs(os.path.dirname(EXE), exist_ok=True)
    env = dict(os.environ, MSYSTEM="UCRT64")
    env["PATH"] = r"C:\msys64\ucrt64\bin;C:\msys64\usr\bin" + os.pathsep + env.get("PATH", "")
    cmd = [os.path.join(r"C:\msys64\ucrt64\bin", "clang.exe"), "-O1", "-Iruntime",
           "-o", EXE, "tools/census_failures.c", "runtime/nvn/maxwell/translate.c", "-lm"]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, env=env, timeout=180)
    if r.returncode != 0 or not os.path.exists(EXE):
        sys.exit("census_failures.exe did not build:\n" + (r.stderr or r.stdout)[-2000:])
    return EXE

def parejas(path):
    """the _fs/_c1 of the same code as <path> and the stage of each .bin by its suffix."""
    base = os.path.basename(path)
    dirn = os.path.dirname(path) or "."
    code = base.rsplit("_", 1)[0]
    out = []
    for suf, etapa in (("vs", "vs"), ("fs", "fs")):
        p = os.path.join(dirn, f"{code}_{suf}.bin")
        if os.path.exists(p):
            out.append((etapa, p))
    c1 = os.path.join(dirn, f"{code}_c1.bin")
    return out, (c1 if os.path.exists(c1) else None)

def main():
    if len(sys.argv) < 2:
        sys.exit("uso: census_failures.py <shader_fail/xxx_vs.bin|xxx_fs.bin> [--attrs ...] [--rts ...] "
                 "[--flip_y 1] [--depth_minus_one 1] [--solo vs|fs]")
    path = sys.argv[1]
    if not os.path.exists(path):
        sys.exit(f"no existe {path}")
    extras = sys.argv[2:]
    solo = None
    if "--solo" in extras:
        i = extras.index("--solo")
        solo = extras[i + 1] if i + 1 < len(extras) else None
    bins, c1 = parejas(path)
    if not bins:
        sys.exit("the file does not look like a dump (missing the _vs/_fs suffix)")
    exe = compila()
    rc = 0
    for etapa, p in bins:
        if solo and etapa != solo:
            continue
        cmd = [exe, etapa, p] + ([c1] if c1 else []) + extras
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        print(f"== {os.path.basename(p)} ({etapa}, {os.path.getsize(p)} B"
              f"{f', c1 {os.path.getsize(c1)} B' if c1 else ''}):")
        print((r.stdout or r.stderr or "(no output)").rstrip())
        if r.returncode not in (0, 1):
            rc = r.returncode
    return rc

if __name__ == "__main__":
    sys.exit(main())
