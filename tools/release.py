#!/usr/bin/env python3
"""release.py — keeps the record of every version, so that the repository can go public with its whole history of releases.

  release.py             register the version at the top of CHANGELOG.es.txt: annotated tag on HEAD, archive folder, RELEASES.md
  release.py --backfill  tag every old version on its last commit and rebuild docs/RELEASES.md (nothing is compiled)
  release.py --table     only rebuild docs/RELEASES.md

Sources: CHANGELOG.es.txt (Spanish), CHANGELOG.md (English, the one to publish). Archive (outside the repository, nothing
is pushed): ../releases/<version>/ = source zip (git archive), the player package (build/dist/PMTOK-Recomp-<version>-
windows-x64.zip), pmtok-recomp.exe (runtime only), notes.md (CHANGELOG section), notes.es.txt (CHANGELOG.es section) and
SHA256SUMS.txt. The game library (eowgame.dll) is the game's own code recompiled: it is NEVER archived here. Anything
that looks like a game file stops the script.
"""
import glob
import hashlib
import os
import re
import shutil
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(os.path.dirname(ROOT), "releases")
TABLE = os.path.join(ROOT, "docs", "RELEASES.md")
VER = re.compile(r"^v?(\d+\.\d+\.\d+)-(alfa|beta|alpha)\b")
# versions whose entry was not at the top of CHANGELOG.es.txt in their own commit (or that only exist in the commit subject)
OVERRIDE = {"0.0.1-alfa": "461d9c0", "0.1.0-alfa": "70edb2b", "0.1.1-alfa": "1a278ef", "0.1.2-alfa": "382a5a9",
            "0.1.3-alfa": "eded695", "0.1.4-alfa": "ba7eda0", "0.1.5-alfa": "e6a67fe", "0.4.1-alfa": "9102ae8",
            "0.4.2-alfa": "13e3636"}
FORBIDDEN = re.compile(r"(^|/)(extracted|input|generated[^/]*|save|cache)/|\.(nso|nro|nca|xci|nsp|keys|bfres|bntx|bfsha|bfstm|msbt|sarc|zs)$|romfs\.src", re.I)


def git(*a, check=True):
    p = subprocess.run(["git", *a], cwd=ROOT, capture_output=True)
    if check and p.returncode:
        sys.exit("git %s: %s" % (" ".join(a), p.stderr.decode("utf-8", "replace").strip()))
    return p.stdout.decode("utf-8", "replace")


def top_version(text):
    for line in text.splitlines():
        m = VER.match(line.strip())
        if m:
            return m.group(0).lstrip("v")
    return None


def english(v):
    return v.replace("-alfa", "-alpha")


def key(v):
    return [int(x) for x in v.split("-")[0].split(".")]


def section_es(v):
    out, on = [], False
    for line in open(os.path.join(ROOT, "CHANGELOG.es.txt"), encoding="utf-8").read().splitlines():
        m = VER.match(line)
        if m:
            on = m.group(0).lstrip("v") == v
        if on:
            out.append(line)
    return "\n".join(out).strip() + "\n" if out else ""


def section_en(v):
    p = os.path.join(ROOT, "CHANGELOG.md")
    text = open(p, encoding="utf-8").read() if os.path.exists(p) else ""
    m = re.search(r"^## \[%s\].*?(?=^## \[|\Z)" % re.escape(english(v)), text, re.M | re.S)
    return m.group(0).strip() + "\n" if m else ""


def commits():
    """version -> commit to tag: the last commit before the next version's entry appears."""
    last = {}
    for h in git("log", "--reverse", "--format=%h").split():
        v = top_version(git("show", h + ":CHANGELOG.es.txt", check=False))
        if v:
            last[v] = h
    last.update(OVERRIDE)
    return last


def sha(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def table():
    tags = [t for t in git("tag", "-l").split() if VER.match(t) and not t.startswith("v")]
    # Rows already in the file stay as they are: the versions before the public history have no tag in this
    # repository any more, and a release's row is written once, with the date and commit it was archived with
    old, order = {}, []
    if os.path.exists(TABLE):
        for line in open(TABLE, encoding="utf-8").read().splitlines():
            m = re.match(r"\| (\d+\.\d+\.\d+-(?:alfa|alpha|beta)) \|", line)
            if m:
                old[m.group(1)] = line
                order.append(m.group(1))
    rows = []
    seen = set()
    for v in sorted(tags, key=lambda t: (key(t), 0 if t.endswith("alfa") else 1), reverse=True):
        # (a version may carry two tags, the private `-alfa` of its history and the public `-alpha`:
        #  one row, the public tag's; the old tag stays in git without one)
        if english(v) in seen:
            continue
        seen.add(english(v))
        if english(v) in old:
            rows.append(old[english(v)])
            continue
        h, d = git("log", "-1", "--format=%h %ad", "--date=format:%Y-%m-%d", v).split()
        en = section_en(v)
        m = re.search(r"^\*\*(.+?)\*\*", en, re.M)
        es = (section_es(v).splitlines() or [""])[0]
        title = m.group(1) if m else es.split(" - ", 1)[-1]
        folder = os.path.join(OUT, v)
        sums = os.path.join(folder, "SHA256SUMS.txt")
        arch = "source only (tag)"
        if os.path.exists(sums):
            arch = "; ".join("%s `%s`" % (l.split()[1], l.split()[0][:12]) for l in open(sums))
        rows.append("| %s | %s | `%s` | %s | %s |" % (english(v), d, h, title[:110], arch))
    for v in order:  # (the versions no tag here names, in the order the file had them)
        if v not in seen:
            rows.append(old[v])
            seen.add(v)
    text = ("# Releases\n\nRecord of every version: what each one was built from and what it left behind. Written by `tools/release.py`;\n"
            "the notes are in `CHANGELOG.md` (English) and `CHANGELOG.es.txt` (Spanish). Tags keep the Spanish suffix of the\n"
            "private history (`0.8.10-alfa`) up to the first public version.\n\n"
            "The commits in the column, up to 0.12.0-alpha included, belong to the private development history, which is\n"
            "not published; the public history starts at the tag `0.12.0-alpha`.\n\n"
            "| Version | Date | Commit | Summary | Archived files (sha256) |\n|---|---|---|---|---|\n" + "\n".join(rows) + "\n")
    open(TABLE, "w", encoding="utf-8", newline="\n").write(text)
    print("docs/RELEASES.md: %d versions" % len(rows))


def tag(v, h):
    cur = git("rev-parse", "--short", v + "^{commit}", check=False).strip()
    if cur:
        if cur != git("rev-parse", "--short", h).strip():
            print("tag %s already on %s (wanted %s): left as it is" % (v, cur, h))
        return
    title = (section_es(v).splitlines() or [v])[0]
    git("tag", "-a", v, h, "-m", title[:300])


def archive(v):
    folder = os.path.join(OUT, v)
    os.makedirs(folder, exist_ok=True)
    src = os.path.join(folder, "pmtok-recomp-%s-source.zip" % english(v))
    git("archive", "--format=zip", "--prefix=pmtok-recomp-%s/" % english(v), "-o", src, v)
    bad = [n for n in zipfile.ZipFile(src).namelist() if FORBIDDEN.search(n.split("/", 1)[-1])]
    if bad:
        os.remove(src)
        sys.exit("game-like files in the source archive: %s" % bad[:5])
    dist = os.path.join(ROOT, "build", "dist")
    zips = sorted(glob.glob(os.path.join(dist, "PMTOK-Recomp-*-Windows-x64.zip"))) if os.path.isdir(dist) else []
    if not zips:
        sys.exit("no player package in build/dist: run make dist first")
    pkg = zips[-1]  # (the player package's exe is the release's exe: the dev build of build/pmtok-recomp.exe
                     #  may be from an older run and say something else)
    shutil.copy2(pkg, os.path.join(folder, os.path.basename(pkg)))
    with zipfile.ZipFile(pkg) as z:
        members = [n for n in z.namelist() if n.split("/")[-1] == "pmtok-recomp.exe"]
        if len(members) != 1:
            sys.exit("the player package has no single pmtok-recomp.exe: %s" % members)
        # recomplauncher.json ships at the top of the package, next to the executable: it has to be the one in the
        # repository, or players get a manifest that doesn't match this build
        man = [n for n in z.namelist() if n.split("/")[-1] == "recomplauncher.json"]
        if len(man) != 1:
            sys.exit("the player package has no single recomplauncher.json: %s" % man)
        if hashlib.sha256(z.read(man[0])).hexdigest() != sha(os.path.join(ROOT, "recomplauncher.json")):
            sys.exit("the player package's recomplauncher.json is not the repository's: run make dist again")
        want = hashlib.sha256(z.read(members[0])).hexdigest()
        with open(os.path.join(folder, "pmtok-recomp.exe"), "wb") as f:
            f.write(z.read(members[0]))
    if sha(os.path.join(folder, "pmtok-recomp.exe")) != want:
        sys.exit("pmtok-recomp.exe does not match the one inside the player package")
    open(os.path.join(folder, "notes.md"), "w", encoding="utf-8", newline="\n").write(section_en(v) or "(missing in CHANGELOG.md)\n")
    open(os.path.join(folder, "notes.es.txt"), "w", encoding="utf-8", newline="\n").write(section_es(v))
    names = sorted(n for n in os.listdir(folder) if n != "SHA256SUMS.txt")
    with open(os.path.join(folder, "SHA256SUMS.txt"), "w", newline="\n") as f:
        for n in names:
            f.write("%s  %s\n" % (sha(os.path.join(folder, n)), n))
    print("archived:", folder)


def main():
    if "--table" in sys.argv:
        return table()
    if "--backfill" in sys.argv:
        for v, h in sorted(commits().items(), key=lambda x: key(x[0])):
            tag(v, h)
        return table()
    v = top_version(open(os.path.join(ROOT, "CHANGELOG.es.txt"), encoding="utf-8").read())
    if git("status", "--porcelain", "-uno").strip():
        sys.exit("the tree has uncommitted changes: commit first")
    if not section_en(v):
        sys.exit("CHANGELOG.md has no section [%s]" % english(v))
    tag(v, "HEAD")
    archive(v)
    table()


if __name__ == "__main__":
    main()
