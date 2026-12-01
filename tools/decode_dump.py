# Classifies the dump of the failed compute program (lines "[compute]     +pc word").
import sys, collections
words = []
for line in sys.stdin:
    parts = line.strip().split()
    if len(parts) == 2:
        words.append((int(parts[0], 16), int(parts[1], 16)))
hist = collections.Counter(((w >> 56) & 0xFF) for _, w in words)
for k in sorted(hist):
    print('top byte %02x: %d' % (k, hist[k]))
print('total', len(words))
def bits(w, lo, n): return (w >> lo) & ((1 << n) - 1)
def sbits(w, lo, n):
    v = bits(w, lo, n)
    return v - (1 << n) if v >= (1 << (n - 1)) else v
for want in (0xEC, 0xEE, 0xEF, 0xF0, 0xF1, 0xF2, 0xEB, 0xE8, 0xE9):
    sel = [(pc, w) for pc, w in words if (w >> 56) & 0xFF == want]
    if not sel: continue
    print('=== top %02X (%d)' % (want, len(sel)))
    seen = set()
    for pc, w in sel:
        key = (w >> 48) & 0xFFFF
        tag = 'nib52-63=%04x' % key
        if want in (0xEC,):
            line = 'ATOMS off32-55=%#x a=%#x b=%#x d4-7=%#x nib20-23=%#x op16-18=%d op20-22=%d pred17-19=%#x' % (
                sbits(w, 32, 24), bits(w, 8, 8), bits(w, 0, 8), bits(w, 4, 4), bits(w, 20, 4), bits(w, 16, 3), bits(w, 20, 3), bits(w, 17, 3))
        elif want in (0xEF,):
            line = 'sz48-50=%d off20-43=%#x ra=%#x lo8=%#x d60-63=%#x' % (bits(w, 48, 3), sbits(w, 20, 24), bits(w, 8, 8), bits(w, 0, 8), bits(w, 60, 4))
        else:
            line = '%016x' % w
        if (tag, line) in seen: continue
        seen.add((tag, line))
        print('  +%04x %016x | %s | %s' % (pc, w, tag, line))
