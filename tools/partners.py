#!/usr/bin/env python3
"""partners.py [<id> ... | -] — looks at or changes the party members of the save (P_BOME = Bobby, P_KNPP = the professor, P_KPAO…).

Writes into the open game's memory (the one from LIVE_EXE / LIVE_DIR): save = *(main+0x184a078), count at +0x13b0 and
64-byte names from +0x13b4. It shows up on the next map load («MAP …»).
"""
import ctypes as C
import ctypes.wintypes as W
import os
import struct
import sys

sys.path.insert(0, os.environ.get("LIVE_TOOLS") or os.path.dirname(os.path.abspath(__file__)))
import live  # noqa: E402

K = C.WinDLL("kernel32", use_last_error=True)
K.OpenProcess.restype = W.HANDLE
SAVE = 0x7000000000 + 0x184A078


def _open():
    return K.OpenProcess(0x0438, False, live.my_pid())


def _read(h, a, n):
    b = (C.c_ubyte * n)()
    g = C.c_size_t()
    if not K.ReadProcessMemory(h, C.c_void_p(a), b, n, C.byref(g)):
        raise OSError("cannot read %x" % a)
    return bytes(b)


def _write(h, a, d):
    g = C.c_size_t()
    b = (C.c_ubyte * len(d)).from_buffer_copy(d)
    if not K.WriteProcessMemory(h, C.c_void_p(a), b, len(d), C.byref(g)):
        raise OSError("cannot write %x" % a)


def list_members():
    h = _open()
    g = struct.unpack("<Q", _read(h, SAVE, 8))[0]
    n = max(0, min(struct.unpack("<i", _read(h, g + 0x13B0, 4))[0], 8))
    return [_read(h, g + 0x13B4 + 64 * i, 64).split(b"\0")[0].decode("latin1") for i in range(n)]


def set_members(names):
    h = _open()
    g = struct.unpack("<Q", _read(h, SAVE, 8))[0]
    for i, s in enumerate(names):
        _write(h, g + 0x13B4 + 64 * i, s.encode().ljust(64, b"\0"))
    _write(h, g + 0x13B0, struct.pack("<i", len(names)))


if __name__ == "__main__":
    print("before:", list_members())
    if len(sys.argv) > 1:
        set_members([] if sys.argv[1] == "-" else sys.argv[1:])
        print("now:", list_members())
