"""tools/live.py measures the process that really is the game. When the game's address range is taken the program
starts itself again and the first process waits for it (runtime/platform/windows.c: plat_exec).

Windows only. A copy of cmd.exe named pmtok-recomp.exe, in a folder with a space and accents, starts a second one that
waits on its input: the same chain of two, without the game.
    python tests/test_live_pid.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools")
sys.path.insert(0, TOOLS)
sys.dont_write_bytecode = True


def main():
    folder = tempfile.mkdtemp(prefix="pmtok test ñá ")
    exe = os.path.join(folder, "pmtok-recomp.exe")
    shutil.copy(os.path.join(os.environ["SystemRoot"], "System32", "cmd.exe"), exe)
    os.environ["LIVE_EXE"], os.environ["LIVE_DIR"] = exe, folder
    import live

    fails = []

    def check(what, got, want):
        if got != want:
            fails.append("%s: got %r, want %r" % (what, got, want))

    # the chain walk on its own: no chain, two re-execs, a first process already gone, nothing alive, a stranger
    check("alone", live.real_pid(10, {10: 1}), 10)
    check("twice", live.real_pid(10, {10: 1, 30: 20, 20: 10}), 30)
    check("first one gone", live.real_pid(10, {20: 10}), 20)
    check("all gone", live.real_pid(10, {}), None)
    check("a stranger", live.real_pid(10, {99: 1}), None)

    p = subprocess.Popen('"%s" /d /s /c ""%s" /d /c pause"' % (exe, exe), stdin=subprocess.PIPE,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=0x08000000)  # no window
    try:
        end = time.time() + 20
        while len(live.game_procs()) < 2 and time.time() < end:
            time.sleep(0.1)
        procs = live.game_procs()
        check("processes of the folder (accents in its path)", len(procs), 2)
        game = live.real_pid(p.pid, procs)
        check("the game is not the first process", game is not None and game != p.pid, True)
        check("the game's parent", procs.get(game), p.pid)
        with open(live.PIDF, "w") as f:
            f.write(str(p.pid))
        check("my_pid()", live.my_pid(), game)
        # the shared picker used by tools/try_run.py, leak.py, pacing.py and memcmp.py
        pick = getattr(live, "game_pid", None)
        check("shared game_pid() exists", callable(pick), True)
        if callable(pick):
            check("game_pid() picks the second process", pick(p.pid, os.path.dirname(exe)), game)
            check("game_pid() is not the first process", pick(p.pid, os.path.dirname(exe)) != p.pid, True)
            check("game_pid() of another folder", pick(p.pid, os.path.join(folder, "nowhere")), None)
            # an older exe re-execs and exits: the start is gone but the folder still has its chain
            check("game_pid() with the start gone measures the last", pick(999999, os.path.dirname(exe)), game)
        # the chain forms a moment after the start: without waiting for it, the first process is picked
        delay_dir = os.path.join(folder, "delayed")
        os.makedirs(delay_dir)
        exe2 = os.path.join(delay_dir, "pmtok-recomp.exe")
        shutil.copy(os.path.join(os.environ["SystemRoot"], "System32", "cmd.exe"), exe2)
        p2 = subprocess.Popen('"%s" /d /s /c "ping -n 4 127.0.0.1 >nul & "%s" /d /c pause"' % (exe2, exe2),
                              stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                              creationflags=0x08000000)  # no window
        try:
            if callable(pick):
                got = pick(p2.pid, delay_dir, wait=5)
                end = time.time() + 10
                while len(live.game_procs(delay_dir)) < 2 and time.time() < end:
                    time.sleep(0.05)
                procs2 = live.game_procs(delay_dir)
                want2 = live.real_pid(p2.pid, procs2)
                check("delayed chain: game_pid() waits for the chain", got, want2)
                check("delayed chain: it really formed later", want2 is not None and want2 != p2.pid, True)
        finally:
            try:
                p2.stdin.write(b"\r\n")
                p2.stdin.close()
                p2.wait(20)
            except Exception:
                for pid in live.game_procs(delay_dir):
                    subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True)
    finally:
        try:
            p.stdin.write(b"\r\n")
            p.stdin.close()
            p.wait(20)
        except Exception:
            for pid in live.game_pids():
                subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True)
    time.sleep(0.5)
    check("nothing left", live.game_procs(), {})
    if callable(getattr(live, "game_pid", None)):
        check("game_pid() of nothing alive", live.game_pid(999999, os.path.dirname(exe)), None)
        check("game_pid() of the delayed folder with nothing left", live.game_pid(999999, delay_dir), None)
    shutil.rmtree(folder, ignore_errors=True)
    for f in fails:
        print("FAIL " + f)
    print("live_pid: %d failures" % len(fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
