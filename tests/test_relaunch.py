"""The program starts itself again when the game's address range is taken (runtime/platform/windows.c: plat_exec).
This forces that: the range is taken in the first process before it runs. Checked:
  * the first process ends with the second one's exit code, on its own or inside a job (the way a launcher runs it);
  * ending only the first process from outside leaves nothing running;
  * --ready <folder> (what play-with-options.cmd asks): 0 when ready, 3 when not.

Windows only; nothing is shown: every process runs on a desktop of its own.
    python tests/test_relaunch.py <pmtok-recomp.exe> --game <extracted game folder> [--ready <set up extracted folder>]
The game folder is only read (the setup step hard-links or copies from it into a temporary folder).
"""
import argparse
import ctypes as C
import ctypes.wintypes as W
import os
import shutil
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import live  # noqa: E402  (game_procs: the live processes of one folder)

GUEST_LO = 0x7000000000  # runtime/rt.h
k = C.WinDLL("kernel32", use_last_error=True)
u = C.WinDLL("user32", use_last_error=True)


class STARTUPINFO(C.Structure):
    _fields_ = [("cb", W.DWORD), ("r", W.LPWSTR), ("lpDesktop", W.LPWSTR), ("title", W.LPWSTR)] + \
               [(n, W.DWORD) for n in ("x", "y", "xs", "ys", "xc", "yc", "fa", "flags")] + \
               [("show", W.WORD), ("cr2", W.WORD), ("r2", C.c_void_p), ("inp", W.HANDLE), ("out", W.HANDLE),
                ("err", W.HANDLE)]


class PROCESS_INFORMATION(C.Structure):
    _fields_ = [("p", W.HANDLE), ("t", W.HANDLE), ("pid", W.DWORD), ("tid", W.DWORD)]


class BASIC_LIMIT(C.Structure):
    _fields_ = [("a", C.c_int64), ("b", C.c_int64), ("flags", W.DWORD), ("mn", C.c_size_t), ("mx", C.c_size_t),
                ("n", W.DWORD), ("af", C.c_size_t), ("pr", W.DWORD), ("sc", W.DWORD)]


class EXTENDED_LIMIT(C.Structure):
    _fields_ = [("basic", BASIC_LIMIT), ("io", C.c_uint64 * 6), ("pm", C.c_size_t), ("jm", C.c_size_t),
                ("pp", C.c_size_t), ("pj", C.c_size_t)]


class ACCOUNTING(C.Structure):
    _fields_ = [("t", C.c_int64 * 4), ("faults", W.DWORD), ("total", W.DWORD), ("active", W.DWORD),
                ("killed", W.DWORD)]


for name, res, args in (
        ("CreateJobObjectW", W.HANDLE, (C.c_void_p, W.LPCWSTR)),
        ("SetInformationJobObject", W.BOOL, (W.HANDLE, C.c_int, C.c_void_p, W.DWORD)),
        ("QueryInformationJobObject", W.BOOL, (W.HANDLE, C.c_int, C.c_void_p, W.DWORD, C.c_void_p)),
        ("AssignProcessToJobObject", W.BOOL, (W.HANDLE, W.HANDLE)),
        ("TerminateJobObject", W.BOOL, (W.HANDLE, W.UINT)),
        ("VirtualAllocEx", C.c_void_p, (W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD, W.DWORD)),
        ("ResumeThread", W.DWORD, (W.HANDLE,)), ("TerminateProcess", W.BOOL, (W.HANDLE, W.UINT)),
        ("WaitForSingleObject", W.DWORD, (W.HANDLE, W.DWORD)),
        ("GetExitCodeProcess", W.BOOL, (W.HANDLE, C.POINTER(W.DWORD))), ("CloseHandle", W.BOOL, (W.HANDLE,))):
    getattr(k, name).restype, getattr(k, name).argtypes = res, args
u.CreateDesktopW.restype = W.HANDLE


def job():
    """A job that ends everything in it when closed, and lets nothing leave it."""
    j = k.CreateJobObjectW(None, None)
    e = EXTENDED_LIMIT()
    e.basic.flags = 0x2000 | 0x400  # KILL_ON_JOB_CLOSE | DIE_ON_UNHANDLED_EXCEPTION
    assert k.SetInformationJobObject(j, 9, C.byref(e), C.sizeof(e))
    return j


class Run:
    def __init__(s, line, env, cwd, taken, outer):
        si = STARTUPINFO(cb=C.sizeof(STARTUPINFO), lpDesktop="WinSta0\\pmtok-test", flags=1, show=0)
        block = C.create_unicode_buffer("\0".join("%s=%s" % x for x in sorted(env.items())) + "\0\0")
        pi = PROCESS_INFORMATION()
        # suspended, unicode environment, no console window, below normal priority
        if not k.CreateProcessW(None, C.create_unicode_buffer(line), None, None, False,
                                0x4 | 0x400 | 0x08000000 | 0x4000, block, cwd, C.byref(si), C.byref(pi)):
            raise C.WinError(C.get_last_error())
        s.h, s.pid, s.job = pi.p, pi.pid, None
        if outer:
            s.job = job()
            assert k.AssignProcessToJobObject(s.job, pi.p)
        if taken and not k.VirtualAllocEx(pi.p, GUEST_LO, 0x10000, 0x2000, 0x01):  # MEM_RESERVE, PAGE_NOACCESS
            raise C.WinError(C.get_last_error())
        k.ResumeThread(pi.t)
        k.CloseHandle(pi.t)

    def wait(s, seconds):
        if k.WaitForSingleObject(s.h, int(seconds * 1000)):
            return None
        c = W.DWORD()
        k.GetExitCodeProcess(s.h, C.byref(c))
        return c.value

    def counts(s):
        a = ACCOUNTING()
        k.QueryInformationJobObject(s.job, 1, C.byref(a), C.sizeof(a), None)
        return a.total, a.active


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("--game", required=True)
    ap.add_argument("--ready")
    a = ap.parse_args()
    exe = os.path.abspath(a.exe)
    folder = os.path.dirname(exe)
    u.CreateDesktopW("pmtok-test", None, None, 0, 0x10000000, None)
    tmp = tempfile.mkdtemp(prefix="relaunch ñ ", dir=os.environ.get("TEST_TMP") or None)
    env = {n: os.environ[n] for n in ("SystemRoot", "SystemDrive", "windir", "ComSpec", "USERPROFILE", "APPDATA",
                                      "LOCALAPPDATA", "NUMBER_OF_PROCESSORS", "PROCESSOR_ARCHITECTURE")
           if n in os.environ}
    env.update(TEMP=tmp, TMP=tmp, PATH=r"C:\Windows\System32;C:\Windows", RECOMPLAUNCHER="1",
               RECOMPLAUNCHER_DATA=os.path.join(tmp, "data"), SDL_AUDIODRIVER="dummy")
    empty = os.path.join(tmp, "nothing")
    os.makedirs(empty)
    fails = []

    def check(what, got, want):
        print("  %-62s %r%s" % (what, got, "" if got == want else "  <- want %r" % (want,)), flush=True)
        if got != want:
            fails.append(what)

    def alive():
        return len(live.game_procs(folder))

    try:
        cases = [("--play, nothing there", '--play "%s"' % empty, 3),
                 ("--prepare, no such game folder", '--prepare --game="%s"' % os.path.join(tmp, "gone"), 1)]
        if a.ready:
            cases += [("--ready, nothing there", '--ready "%s"' % empty, 3),
                      ("--ready, set up", '--ready "%s"' % os.path.abspath(a.ready), 0)]
        for what, args, code in cases:
            for taken, outer in ((False, True), (True, True), (True, False)):
                r = Run('"%s" %s' % (exe, args), env, tmp, taken, outer)
                got = r.wait(120)
                tag = "%s%s%s" % (what, ", range taken" if taken else "", ", inside a job" if outer else "")
                check(tag + ": exit code", got, code)
                if outer:
                    check(tag + ": processes started", r.counts()[0], 2 if taken else 1)
                    k.CloseHandle(r.job)
                k.CloseHandle(r.h)
        for outer in (True, False):
            tag = "setting up, range taken%s" % (", inside a job" if outer else "")
            env["RECOMPLAUNCHER_DATA"] = os.path.join(tmp, "data %d" % outer)
            r = Run('"%s" --prepare --game="%s"' % (exe, os.path.abspath(a.game)), env, tmp, True, outer)
            end = time.time() + 30
            while alive() < 2 and time.time() < end:
                time.sleep(0.05)
            time.sleep(1.0)
            check(tag + ": processes while running", alive(), 2)
            k.TerminateProcess(r.h, 1)  # only the first one, as Task Manager does
            end = time.time() + 10
            while alive() and time.time() < end:
                time.sleep(0.1)
            check(tag + ": left after ending only the first", alive(), 0)
            for pid in live.game_procs(folder):  # (what a failure left behind: ours, by its folder and PID)
                os.system("taskkill /PID %d /F >nul 2>&1" % pid)
            if outer:
                k.CloseHandle(r.job)
            k.CloseHandle(r.h)
    finally:
        time.sleep(1.0)
        shutil.rmtree(tmp, ignore_errors=True)
    print("relaunch: %d failures" % len(fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
