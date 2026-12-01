"""Per-instruction replacements applied by gen.py (guest address -> function(gen, addr) returning C code).

Every patch checks the original instruction word at its address before replacing it (expect()), so a wrong
address - or a different game build - fails generation loudly instead of miscompiling silently. Addresses are
absolute guest addresses (module base + offset) and valid only for the pinned build of the game (docs/STATUS.md).

Example:
    SITE = 0x7000123456

    def _site(gen, a):
        expect(gen, a, 0xbd400000)  # ldr s0, [x0]
        return '{ ... C replacing the instruction ... }'

    PATCHES[SITE] = _site
"""
import os
import struct

PATCHES = {}

def word_at(gen, a):
    return struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]


def expect(gen, a, want, mask=0xFFFFFFFF):
    """Assert the original instruction at guest address a (under mask) before patching it."""
    w = word_at(gen, a)
    assert (w & mask) == want, f'patch site {a:#x}: found {w:08x}, expected {want:08x} (mask {mask:08x})'
    return w


# --- per-frame counters (above 30 FPS) ---------------------------------------------------------
# The game advances almost everything by the time of the frame, but these timers count frames: "if (n == 0) ...; n--" in the update of a
# dialogue box, "if (++n > 20) ..." in the encounter with an enemy. At 60 FPS they ran out in half the time (dialogue boxes opened and
# turned the page 0.3 s earlier each; measured on the trip by kart, where the 30 FPS of the console take 31.1 s and 60 FPS took 29.0).
# dt_count() (tools/gamelib_entry.c) says which calls count, so that they run at 30 Hz at any frame rate, each from its own first call.
# The list comes from every "load, add or subtract 1, store in the same field" of main 1.0.0 (1205 of them, nearly all of them sizes of
# containers, reference counts and indices), keeping those with the shape of a timer, read one by one. A countdown is only held while
# it is above 0: at 0 the game goes on to what follows on every frame. Left out: equality tests ("if (++n == 10)", a held counter would
# do it twice), state numbers and character indices, and what counts frames of the renderer.
_COUNTERS = (
    # msg::Message (dialogue boxes: opening, closing, turning the page)
    (0x2ab358, 0x7100056b), (0x2af638, 0x51000508), (0x2afac8, 0x51000508), (0x2b0378, 0x51000508), (0x2b2d74, 0x71000529),
    (0x2b2da8, 0x71000508), (0x2b3ae4, 0x51000508), (0x2b448c, 0x71000508), (0x2b0b68, 0x1100056c),
    # ui::hud::Balloon, ui::hud::HP, ui layouts (kept alive for 3 frames)
    (0x43f094, 0x71000508), (0x442c10, 0x71000529), (0x4456bc, 0x71000508), (0x445780, 0x71000508), (0x4457ec, 0x71000508),
    # wld::fld: npc FindPlayer, Party (left behind), Player (Run, Walk...), npc RangeAction
    (0x541b7c, 0x71000508), (0x557328, 0x11000509), (0x557de0, 0x11000509), (0x559394, 0x11000508), (0x9493f4, 0x11000508),
    (0x5667cc, 0x11000529), (0x56769c, 0x11000529), (0x56c1a0, 0x51000529), (0x56d404, 0x11000509), (0x7b69b8, 0x11000509),
    # wld::fld: StateFieldEncount, hariko::Manager
    (0x590e98, 0x11000509), (0x797b4c, 0x1100052a), (0x797b80, 0x1100054b),
    # wld::btl::ui::Message
    (0x6ce0e0, 0x71000508),
    # waits of 900 and 24 frames of main+0x83b920
    (0x83bd50, 0x11000509), (0x83be3c, 0x11000509), (0x83c078, 0x11000509),
    # scene::scenes::B_Title
    (0x85eec8, 0x11000509), (0x85f1b0, 0x11000509),
    # ui::hud: Announce, NotificationItem and News, Timer, CountDown, SlidePuzzle, Caption, Selector, ShopSelector, SeaMap, QuizBoard,
    # ShopAmulet, BattleLabVS, Achieve
    (0x8850a4, 0x71000508), (0x8850b4, 0x71000508), (0x881408, 0x11000508), (0x8cc78c, 0x71000508), (0x8d55e8, 0x7100052a),
    (0x8d7e48, 0x71000508), (0x8d80d0, 0x71000529), (0x8db274, 0x71000508), (0x8dea38, 0x71000508), (0x8fc650, 0x71000508),
    (0x903850, 0x71000508), (0x9048bc, 0x71000529), (0x907548, 0x71000508), (0x909aa0, 0x71000508), (0x90a408, 0x71000508),
    (0x90d818, 0x71000508), (0x92e1fc, 0x71000508), (0x932d3c, 0x71000508), (0x932e04, 0x71000508), (0x938ed0, 0x51000508),
    (0x93dd84, 0x71000509), (0x93fee4, 0x51000508), (0x93fef0, 0x71000508),
    # ui::menu
    (0x911d3c, 0x71000508), (0x912e20, 0x11000508), (0x91c28c, 0x71000508),
    # ui::hud::ItemTimer
    (0x8dd950, 0x11000508),
    # wld::fld: Party and Navigator (the next step of the route), Item, Player (its input, the flicker, TearOff), item EntryWait
    (0x556970, 0x71000508), (0x53d6d0, 0x71000508), (0x51b9d8, 0x71000508), (0x567ad4, 0x71000529), (0x56beac, 0x11000509),
    (0x78125c, 0x51000508), (0x789cdc, 0x11000508), (0x78a008, 0x11000508), (0x78a0c8, 0x11000508), (0x78a0e0, 0x11000508), (0x78a504, 0x11000508),
    (0x78a6a4, 0x11000508), (0x78a9e4, 0x11000529),
)

def _counter_patch(want):
    down = (want & 0x5F000000) == 0x51000000  # sub / subs wD, wN, #1 (else add)
    def patch(gen, a):
        expect(gen, a, want)
        rd, rn = want & 31, (want >> 5) & 31
        for back in range(1, 17):  # the load of the counter: ldr wN, [xB, #off]
            w = word_at(gen, a - 4 * back)
            if w & 0xFFC0001F == 0xB9400000 | rn:
                break
        else:
            raise AssertionError(f'counter {a:#x}: no load of w{rn} before it')
        field = f'c->x[{(w >> 5) & 31}] + {((w >> 10) & 0xFFF) << 2:#x}ull'
        key = f'({a & 0xFFFFFF:#x}ull << 40 | (({field}) & 0xFFFFFFFFFFull))'
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        if down:  # held: one more before taking it off, so that the flags are those of a counter still running
            return (f'{{ extern int dt_count(uint64_t key); uint32_t n = (uint32_t)c->x[{rn}]; int held = (int32_t)n > 0 && !dt_count({key});\n'
                    f'    if (held) c->x[{rn}] = n + 1u;\n'
                    f'    {orig}\n' +
                    (f'    if (held) c->x[{rn}] = n;\n' if rn != rd else '') + '    }')
        return (f'{{ extern int dt_count(uint64_t key); uint32_t n = (uint32_t)c->x[{rn}];\n'
                f'    {orig}\n'
                f'    if (!dt_count({key})) c->x[{rd}] = n; }}')
    return patch

for _a, _w in _COUNTERS:
    PATCHES[0x7000000000 + _a] = _counter_patch(_w)

# Two counters with an equality test that a held counter must not meet again. The wait of 90 frames before the interface of a player who
# stands still appears (ui::hud::Coin: guides and name of the place): "if (n <= 89) { n++; if (the old n was 89) show }" at 0x4401e0, the
# counter stored through another register. And the dust of every 8th frame (0x560d00: "if ((n & 7) == 0) ...; n++"). On the frames
# between, the test sees another value and the sum is not made.
def _cmp_held(gen, a):
    expect(gen, a, 0x7101651f)  # cmp w8, #0x59
    orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
    return ('{ extern int dt_count(uint64_t key); uint64_t n = c->x[8];\n'
            '    if ((int32_t)n <= 0x59 && !dt_count(0x4401f0ull << 40 | ((c->x[19] + 0x2fcull) & 0xFFFFFFFFFFull))) c->x[8] = 0;\n'
            f'    {orig}\n'
            '    c->x[8] = n; }')

def _add_held(field):
    def patch(gen, a):
        expect(gen, a, 0x11000508)  # add w8, w8, #1
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        return (f'{{ extern int dt_count(uint64_t key); uint32_t n = (uint32_t)c->x[8];\n'
                f'    {orig}\n'
                f'    if (!dt_count({a & 0xFFFFFF:#x}ull << 40 | (({field}) & 0xFFFFFFFFFFull))) c->x[8] = n; }}')
    return patch

def _dust_held(gen, a):
    expect(gen, a, 0x39560268)  # ldrb w8, [x19, #0x580]
    orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
    return ('{ extern int dt_count(uint64_t key);\n'
            f'    {orig}\n'
            '    if (!dt_count(0x560d10ull << 40 | ((c->x[19] + 0x580ull) & 0xFFFFFFFFFFull))) c->x[8] |= 1; }')

PATCHES[0x70004401e8] = _cmp_held
PATCHES[0x70004401f0] = _add_held('c->x[19] + 0x2fcull')
PATCHES[0x7000560d00] = _dust_held
PATCHES[0x7000560d10] = _add_held('c->x[19] + 0x580ull')


# --- fixed steps per frame (above 30 FPS) ------------------------------------------------------
# The interpolators of the interface advance 1.0 per frame (one of 1/30 s: "cur = min(cur + 1.0, duration); value = ease(...)", inlined in
# every class that has one), and so do a few things of the battle camera, the arms and the player: at 60 FPS they all ran at double speed.
# The step is multiplied by dt_step() (tools/gamelib_entry.c): 0.5 at 60, and smooth. Found by the shape of the code: every
# "fcmp cur, duration; b.pl; fadd cur, 1.0" of main 1.0.0 whose step is a constant (the others take it from a clock), and every
# "load, add a constant, store in the same field". (address, word, register with the constant)
_STEPS = (
    # msg::Message (the text that scrolls when the page is turned), ui::hud::Coin, HP
    (0x2afb0c, 0x1e212800, 1), (0x2b3140, 0x1e212800, 1), (0x4405e0, 0x1e212800, 1), (0x4440ec, 0x1e212800, 1),
    # the layers of the menu (0x87fa90) and other interface without RTTI
    (0x880a30, 0x1e222800, 2), (0x880d98, 0x1e2a2920, 10), (0x880e04, 0x1e2a2800, 10), (0x880e54, 0x1e2a2800, 10),
    (0x886154, 0x1e212800, 1), (0x8d0fa4, 0x1e212800, 1), (0x8d0ffc, 0x1e212800, 1), (0x8d1248, 0x1e212800, 1),
    (0x8fe710, 0x1e222822, 2), (0x8fe75c, 0x1e212800, 1), (0x912434, 0x1e282800, 8), (0x912488, 0x1e282800, 8),
    (0x91446c, 0x1e292800, 9), (0x9144bc, 0x1e292800, 9), (0x914510, 0x1e292800, 9), (0x914580, 0x1e212800, 1),
    # ui::museum: SoundGallery, ArtGallery, CollectableGallery, EnemyGallery, KinopioGallery
    (0x895eb0, 0x1e212800, 1), (0x895f14, 0x1e212800, 1), (0x895f78, 0x1e212800, 1), (0x89f01c, 0x1e212800, 1),
    (0x89f07c, 0x1e212800, 1), (0x89f0d8, 0x1e212800, 1), (0x8a72d8, 0x1e212800, 1), (0x8a7338, 0x1e212800, 1),
    (0x8a7394, 0x1e212800, 1), (0x8af204, 0x1e212800, 1), (0x8af264, 0x1e212800, 1), (0x8af2c0, 0x1e212800, 1),
    (0x8bbad4, 0x1e212800, 1), (0x8bbb34, 0x1e212800, 1), (0x8bbb90, 0x1e212800, 1),
    # ui::hud: Announce, DiscSelect, NotificationNews, Kamipera, Timer, LaboTimer, ItemTimer, CountDown, SlidePuzzle, Bar, SeaMap,
    # HudEquip2, StampCard, ShopAmulet
    (0x8cbf00, 0x1e212800, 1), (0x8cc7ac, 0x1e212800, 1), (0x8d3f68, 0x1e212800, 1), (0x8d86a4, 0x1e212800, 1),
    (0x8d9cd8, 0x1e212800, 1), (0x8db22c, 0x1e212800, 1), (0x8dc3f0, 0x1e212800, 1), (0x8dde20, 0x1e212800, 1),
    (0x8debf4, 0x1e212800, 1), (0x902fc4, 0x1e212800, 1), (0x90301c, 0x1e212800, 1), (0x903074, 0x1e212800, 1),
    (0x904b54, 0x1e202980, 0), (0x904bb4, 0x1e2029c0, 0), (0x91698c, 0x1e212800, 1), (0x92e22c, 0x1e212800, 1),
    (0x92e284, 0x1e212800, 1), (0x92e2dc, 0x1e212800, 1), (0x93166c, 0x1e212800, 1), (0x934d6c, 0x1e212800, 1),
    (0x93908c, 0x1e212800, 1),
    # ui::menu: SheetStatus, SheetBook
    (0x91c024, 0x1e212800, 1), (0x91c2c0, 0x1e212800, 1), (0x92759c, 0x1e212800, 1),
    # battle: the camera (Enter; FitUnit, Overview, SugorokuSelectCmd and MoveDispose, which move back until all of it is in view) and what fades
    (0x451f2c, 0x1e212800, 1), (0x452de8, 0x1e212800, 1), (0x452df8, 0x1e222821, 2), (0x45a2f4, 0x1e212800, 1),
    (0x453ec4, 0x1e232821, 1), (0x453ec8, 0x1e242800, 0), (0x6a4c9c, 0x1e202820, 0), (0x6a4ca8, 0x1e202840, 0),
    (0x6c6ce0, 0x1e222800, 2), (0x6c6cec, 0x1e232820, 3),
    # sound, StateEnterField (countdowns)
    (0x436cf4, 0x1e212800, 1), (0x5932d4, 0x1e212800, 1), (0x593304, 0x1e212800, 1),
    # npc Fall, Player (Ototo, pipes)
    (0x5414ec, 0x1e212800, 1), (0x7b0208, 0x1e212800, 1), (0x942ae0, 0x1e212800, 1),
    # the 1000-Fold Arms
    (0x769e7c, 0x1e222821, 2), (0x84e338, 0x1e212801, 1), (0x8644a4, 0x1e232842, 3), (0x8c938c, 0x1e212801, 1),
    # the speed the player loses in the air without the stick (-0.02, not below 0), the six fades of the sound manager (its step in a field
    # of its own), the noise of gfx::InvisibleEffectRenderer
    (0x581350, 0x1e212800, 1), (0x436d90, 0x1e212802, 0), (0x436dd4, 0x1e212843, 2), (0x436e14, 0x1e212848, 2),
    (0x437068, 0x1e212802, 0), (0x4370ac, 0x1e212843, 2), (0x4370ec, 0x1e212848, 2), (0x6585b0, 0x1e2a2800, 10),
)
# "what is left -= 2.0" (and the same 2.0 as what this frame is worth) with the constant in a register of its own: (address, word, register).
# And what the stick turns the arms on a valve and on the submarine (hand CatchValve and Submarine: -0.05 a frame).
_STEP_CONSTS = ((0x56f5a4, 0x1e201001, 1), (0x56f5c8, 0x1e301001, 1), (0x7cf2fc, 0x1e201002, 2), (0x7cf320, 0x1e301001, 1),
                (0x8552f8, 0xbd498d01, 1), (0x86bec4, 0xbd498d01, 1),
                # the ship (player::state::Ship, 0x582660): the 4 degrees a frame that the stick turns where it is heading for
                (0x582914, 0xbd401a99, 25))
# the same with a vector (the area of gfx::InvisibleEffectRenderer grows to the whole screen in 20 frames)
_STEP_CONST4S = ((0x65852c, 0x3dc16d00, 0), (0x658548, 0x3dc0e501, 1))
# what is multiplied by a constant every frame (a shake that dies out; the turn of the camera): the constant to the power of the step
_DECAYS = ((0x769e90, 0x1e210800, 1), (0x56bd4c, 0x1e210800, 1), (0x8c5c08, 0x1e210800, 1), (0x86497c, 0x1e210803, 1),
           (0x893140, 0x1e210803, 1), (0x4e40bc, 0x1e220800, 2), (0x4e40c0, 0x1e220823, 2), (0x51f644, 0x1e2608a6, 6))
# the same with the factor loaded from a global (what the boots a player rides have left of a push, 0x7f4410)
_POWS = ((0x7f4404, 0xbd41d107, 7),)
# what goes a constant part of the way every frame, "x += (target - x) * 0.5" (ui::hud::HP, the camera of the victory, the player) or "/ 11" (the
# camera of seq MoveDispose), a doubled rate (the arms: 2 units a frame), and the fall of people, enemies and Toads (npc Fall, main+0x5519a0
# and Hariko): "v += a; y += (v + a / 2) / 30", with the 30 as a constant. In steps of k the same fall is v += a * k and
# y += (v + a / 2 * (2 - k)) / 30 * k: the same v and y every 1/30 s.
_LERPS = ((0x44425c, 0x1e230842, 3), (0x6dbae8, 0x1e2608a5, 6), (0x6dbb14, 0x1e250863, 5), (0x56fff8, 0x1e230821, 3), (0x57001c, 0x1e230883, 3),
          (0x442c7c, 0x1e220821, 2), (0x856698, 0x1e220821, 2), (0x86e0a4, 0x1e220821, 2), (0x873ae8, 0x1e2b0842, 11), (0x873b04, 0x1e2b0821, 11))
_LERP_DIVS = ((0x6c68b4, 0x1e221821, 2),)
# the same with the fraction loaded from a field (the ship: how much of the way it turns, sailing and at rest)
_LERP_LOADS = ((0x582c98, 0xbd401685, 5), (0x567298, 0xbd401503, 3))
# (0x5827a0: what the stick gives the ship without the engine, 0.01 a frame against a drag of 3 %, which does go by time: twice the speed at 60)
_RESULTS = ((0x767ff0, 0x1e202800, 0), (0x57d710, 0x1e211800, 0), (0x5827a0, 0x1e210801, 1))
_FALL = tuple((_a, _w, 1) for _t in ((0x54152c, 0x54153c, 0x541544), (0x551b48, 0x551b58, 0x551b60), (0x78e094, 0x78e0a4, 0x78e0ac))
              for _a, _w in zip(_t, (0x1e212800, 0x1e212800, 0x1e210800)))

def _step_patch30(site, want, reg, kind):
    def patch(gen, a):
        expect(gen, a, want)
        rd = want & 31
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        if kind == 'const':
            return f'{orig}\n    {{ extern float dt_step(int site); VSF32({reg}) *= dt_step({site}); }}'
        if kind == 'const4':
            return f'{orig}\n    {{ extern float dt_step(int site); float k = dt_step({site}); for (int i = 0; i < 4; i++) (&VSF32({reg}))[i] *= k; }}'
        if kind == 'lerpload':
            return (f'{orig}\n    {{ extern float dt_step(int site); float k = dt_step({site}); '
                    f'if (k < 1.0f) VSF32({reg}) = 1.0f - powf(1.0f - VSF32({reg}), k); }}')
        if kind == 'pow':
            return f'{orig}\n    {{ extern float dt_step(int site); float k = dt_step({site}); if (k < 1.0f) VSF32({reg}) = powf(VSF32({reg}), k); }}'
        scaled = {'add': f'VSF32({reg}) * k', 'mul': f'powf(VSF32({reg}), k)', 'lerp': f'1.0f - powf(1.0f - VSF32({reg}), k)',
                  'div': f'1.0f / (1.0f - powf(1.0f - 1.0f / VSF32({reg}), k))', 'fall': f'VSF32({reg}) * (2.0f - k)'}[kind]
        back = f' VSF32({reg}) = s;' if reg != rd else ''
        return (f'{{ extern float dt_step(int site); float k = dt_step({site}), s = VSF32({reg});\n'
                f'    if (k < 1.0f) VSF32({reg}) = {scaled};\n'
                f'    {orig}\n'
                f'    if (k < 1.0f) {{{back} }} }}')
    return patch

_i = 0
for _list, _kind in ((_STEPS, 'add'), (_STEP_CONSTS, 'const'), (_STEP_CONST4S, 'const4'), (_DECAYS, 'mul'), (_POWS, 'pow'), (_LERPS, 'lerp'),
                     (_LERP_DIVS, 'div'), (_LERP_LOADS, 'lerpload'), (_RESULTS, 'const'), (_FALL[0::3], 'add'), (_FALL[1::3], 'fall'), (_FALL[2::3], 'add')):
    for _a, _w, _r in _list:
        PATCHES[0x7000000000 + _a] = _step_patch30(_i, _w, _r, _kind)
        _i += 1
# The speed of the player (0x57d580: walking, running...) goes up to the one of the stick in N steps (4), one per frame, along a curve: at 60
# FPS in half the time (measured: 0.133 s at 30 FPS, 0.067 at 60). With the straight line, the curve of nearly every floor, the step is a
# fraction of one (the first a half step more: so he has gone as far as at 30 FPS at the end of every 1/30 s); with the others, and in the
# boots he rides (0x57d880, the same with the step counted), it is held at 30 Hz. The speed he loses in the boots is in _RESULTS.
def _speed_up(site):
    def patch(gen, a):
        expect(gen, a, 0xbd0122ec)  # str s12, [x23, #0x120] (s11: the speed it had, s8: the one it goes to, s10: N, w21: the curve)
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        return (f'{{ extern float dt_step(int site); extern int dt_count(uint64_t key); float k = dt_step({site});\n'
                '    if (k < 1.0f && (uint32_t)c->x[21] == 0) {\n'
                '        float d = VSF32(8) / VSF32(10), v = VSF32(11) + d * (VSF32(11) == 0.0f ? 0.5f + 0.5f * k : k);\n'
                '        VSF32(12) = VSF32(11) > VSF32(8) || v > VSF32(8) ? VSF32(8) : v;\n'
                '    } else if (k < 1.0f && !dt_count(0x57d8e4ull << 40 | (c->x[23] & 0xFFFFFFFFFFull))) VSF32(12) = VSF32(11);\n'
                f'    {orig} }}')
    return patch

def _speed_up_boots(gen, a):
    expect(gen, a, 0xbd0122e0)  # str s0, [x23, #0x120]; then the number of the step and the speed it goes to
    orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
    return ('{ extern int dt_count(uint64_t key);\n'
            '    if (!dt_count(0x57d880ull << 40 | (c->x[23] & 0xFFFFFFFFFFull))) goto L_700057d8f4;\n'
            f'    {orig} }}')

PATCHES[0x700057d8e4] = _speed_up(_i)
PATCHES[0x700057d880] = _speed_up_boots
_i += 1
assert _i <= 192  # (st[], dt_step in tools/gamelib_entry.c)

# The same with the number of the angle of those shakes (an integer), and two countdowns by 1.0 that the game compares with 0 exactly
# (wld::btl::seq::Cheer): held, as the counters.
for _a, _w in ((0x8c5c04, 0x11000508), (0x864974, 0x11000528), (0x89313c, 0x11000508)):
    PATCHES[0x7000000000 + _a] = _counter_patch(_w)

def _held_add(want):
    def patch(gen, a):
        expect(gen, a, want)
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        key = f'({a & 0xFFFFFF:#x}ull << 40 | ((c->x[19] + 0x60ull) & 0xFFFFFFFFFFull))'
        return (f'{{ extern int dt_count(uint64_t key); float n = VSF32(0);\n'
                f'    {orig}\n'
                f'    if (!dt_count({key})) VSF32(0) = n; }}')
    return patch

for _a in (0x71df98, 0x71e9cc):  # ldr s0, [x19, #0x60]; fmov s1, #-1.0; fadd s0, s0, s1
    PATCHES[0x7000000000 + _a] = _held_add(0x1e212800)

# The lean of the player (0x582bbc): a spring stepped once per frame, only if the frame took any time. At 30 Hz: on the frames in between
# the test finds none.
def _lean(gen, a):
    expect(gen, a, 0x1e202148)  # fcmp s10, #0.0
    orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
    return ('{ extern int dt_count(uint64_t key); float s = VSF32(10);\n'
            '    if (!dt_count(0x582bb4ull << 40 | (c->x[20] & 0xFFFFFFFFFFull))) VSF32(10) = 0.0f;\n'
            f'    {orig}\n'
            '    VSF32(10) = s; }')

PATCHES[0x7000582bb4] = _lean


# --- fractional-dt gravity loops (M7, >60 FPS) --------------------------------------------
# Four copies of the same Verlet-style vertical integrator loop (player, one helper and two
# enemies at 0x51f3e0/0x5810a0/0x7b5ca0). The original advances a float counter by one and
# does one full motion step per iteration, so with a fractional frame dt (120/144/240 FPS)
# every frame still did a full step: jumps reached 2.28 instead of 3.75 at 120 FPS (measured
# with the timing tool). The patch at the loop head (fadd s5, s5, s4 = cnt += 1.0) only
# intervenes when dt is NOT a whole number of steps (dt != (int)dt): 30/60 FPS keep the
# original instructions untouched. The fractional path runs the whole loop through
# dtstep_verlet() (runtime/dtstep.h, included from cpu.h), updates s1 (accum) and s5 (cnt)
# like the original loop would, replays the per-site post-loop epilogue in C and jumps to
# the existing post-loop label (each is a branch target, so the lifter emits it).
# Epilogues (main 1.0.0):
#   0x556194: str s5,[x19,0x804]; ldr x8,[x8,#0x20]; ldr s2,[x8,#0x10]; b 0x556208
#   0x51f430: str s5,[x19,0x804]; ldr x9,[x8];      ldr s2,[x9,#0x10]; b 0x51f444
#   0x5810f0: str s5,[x8, 0x804]; ldr x9,[x9,#0x20]; ldr s2,[x9,#0x10]; b 0x58110c
#   0x7b5cf0: str s5,[x1, 0x804]; ldr x10,[x9];    ldr s2,[x10,#0x10]; b 0x7b5d04
_GRAVITY = (
    # (loop-head addr, obj reg, epilogue C, post-loop label)
    (0x7000556144, 'x[19]',
     '{ ST32(c->x[19] + 0x804ull, VS32(5)); c->x[8] = LD64(c->x[8] + 0x20ull); c->v[2] = LD32(c->x[8] + 0x10ull); }',
     'L_7000556208'),
    (0x700051f3e0, 'x[19]',
     '{ ST32(c->x[19] + 0x804ull, VS32(5)); c->x[9] = LD64(c->x[8] + 0ull); c->v[2] = LD32(c->x[9] + 0x10ull); }',
     'L_700051f444'),
    (0x70005810a0, 'x[8]',
     '{ ST32(c->x[8] + 0x804ull, VS32(5)); c->x[9] = LD64(c->x[9] + 0x20ull); c->v[2] = LD32(c->x[9] + 0x10ull); }',
     'L_700058110c'),
    (0x70007b5ca0, 'x[1]',
     '{ ST32(c->x[1] + 0x804ull, VS32(5)); c->x[10] = LD64(c->x[9] + 0ull); c->v[2] = LD32(c->x[10] + 0x10ull); }',
     'L_70007b5d04'),
)

def _gravity_patch(head, objreg, epilogue, label):
    def patch(gen, a):
        expect(gen, a, 0x1e2428a5)  # fadd s5, s5, s4 (cnt += 1.0)
        obj = f'c->{objreg}'
        return (
            '{\n'
            '    float dt_g = VSF32(2);\n'
            f'    if (dt_g != (float)(int)dt_g && dt_above30()) {{  // fractional frame dt (>60 FPS): whole loop, fractional steps\n'
            f'        VSF32(1) = dtstep_verlet({obj}, &VSF32(5), dt_g, VSF32(3));\n'
            f'        {epilogue}\n'
            f'        goto {label};\n'
            '    }\n'
            '    fp_op_s(c, FOP_ADD, 5, 5, 4);  // original: cnt += 1.0 (whole-number dt: 30/60 FPS)\n'
            '}\n'
        )
    return patch

for _head, _reg, _epi, _label in _GRAVITY:
    PATCHES[_head] = _gravity_patch(_head, _reg, _epi, _label)

# --- integer-dt timers (clock tick counters, list B) -----------------------------------------
# Ten timers convert the frame dt to a whole number of 1/59.94 s units (fcvtzs wN, sM) and
# consume that many per frame (counter += n / counter -= n). At 30/60 FPS dt is whole
# (2.0/1.0) so the conversion is exact; at >60 FPS dt is fractional (0.5 at 120) so
# fcvtzs yields 0 and the timer stalls. dtstep_whole() (runtime/dtstep.h) derives the same
# whole-unit count from the clock's tick counters instead, and returns exactly the
# original conversion when dt is whole. The clock table lives at a runtime heap pointer
# T = LD64(0x700184a020) (NOT a fixed address): clock 1 at T+0x58 (dt at T+0x68), clock 2
# at T+0x90 (dt at T+0xa0) — verified live at 120 FPS: per-frame ticks ~160160.
def _clock1():
    return '(LD64(0x700184a020ull) + 0x58ull)'

def _clock2():
    return '(LD64(0x700184a020ull) + 0x90ull)'

# (The dt is in the register of the instruction: s2 in ui::hud::Timer, where s0 is the place of the clock on the screen. 0.11.0 took s0 in
# all of them, and the time to move the rings of a battle, which is that clock, ran out in its first frame.)
def _whole_patch(clock, want, wd):
    def patch(gen, a):
        expect(gen, a, want)  # fcvtzs wN, sM (dt of the clock this timer runs on)
        assert (want & 31) == wd
        return (
            '{\n'
            f'    c->x[{wd}] = dtstep_whole({clock}, VSF32({(want >> 5) & 31}));  // whole units this frame (original: (int)dt)\n'
            '}\n'
        )
    return patch

for _a, _w, _wd, _clk in (
    (0x7000340844, 0x1e380008, 8, _clock1()),  # w20 += n
    (0x7000444e88, 0x1e38000d, 13, _clock1()),  # w10 -= n
    (0x7000444f80, 0x1e380009, 9, _clock1()),
    (0x70008d5580, 0x1e380009, 9, _clock1()),
    (0x70008d7010, 0x1e380009, 9, _clock1()),
    (0x70008da640, 0x1e380048, 8, _clock1()),  # w8 += n (s2)
    (0x70008da6bc, 0x1e380048, 8, _clock1()),  # w8 -= n
    (0x700056c4d8, 0x1e380008, 8, _clock2()),  # clock 2's dt (T+0xa0)
):
    PATCHES[_a] = _whole_patch(_clk, _w, _wd)

# The boots a player rides (0x7f3020) push one sample of where they are per unit of the frame, rounded to the nearest: 1 at 120 FPS as at 60,
# none at 144 or more.
def _boots_samples(gen, a):
    expect(gen, a, 0x1e2400a9)  # fcvtas w9, s5 (dt of clock 2)
    orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
    return ('{ float dt_b = VSF32(5);\n'
            f'    {orig}\n'
            f'    if (dt_b != (float)(int)dt_b && dt_above30()) c->x[9] = dtstep_whole({_clock2()}, dt_b); }}')

PATCHES[0x70007f44b0] = _boots_samples

# What the scripts move, turn, scale... during so many milliseconds (four functions from 0x36af60 on) adds "(int)(dt * 16.6833)" a frame: 33 ms
# at 30 FPS (of 33.37), 16 at 60, 8 at 120, 6 at 144 (of 6.95) and 4 at 240. Above 30, what 30 FPS adds in the same time.
def _msec_patch(gen, a):
    expect(gen, a, 0x1e380108)  # fcvtzs w8, s8
    return f'c->x[8] = dtstep_ms({_clock2()}, VSF32(8));  // milliseconds of this frame'

for _a in (0x36b160, 0x36c410, 0x36d6c0, 0x36eca8):
    PATCHES[0x7000000000 + _a] = _msec_patch

# The stopwatch at 0x8dc2f8/0x8dc32c runs fmax(dt, 2.0) FIRST: at 60 FPS that floors it to
# 2.0 and the stopwatch counted at double speed EVEN AT 60. Above 30 FPS the
# patch uses dtstep_whole(clock1, dt) with the RAW dt (T+0x68); at 30 the original
# conversion of the floored value stays.
def _watch_patch(want, wd):
    def patch(gen, a):
        expect(gen, a, want)  # fcvtzs wN, s2 of fmax(dt, 2.0)
        return (
            '{\n'
            '    uint64_t t_w = LD64(0x700184a020ull);\n'
            '    float dt_raw = dt_fld(t_w + 0x68ull);  // clock 1 dt, before the fmax floor\n'
            '    if (dt_above30())\n'
            f'        c->x[{wd}] = dtstep_whole(t_w + 0x58ull, dt_raw);  // 60 FPS: 1, not 2\n'
            '    else\n'
            f'        c->x[{wd}] = (uint32_t)(int)VSF32(2);  // 30 FPS: original (int)fmax(dt, 2.0)\n'
            '}\n'
        )
    return patch

PATCHES[0x70008dc304] = _watch_patch(0x1e38004a, 10)
PATCHES[0x70008dc338] = _watch_patch(0x1e380049, 9)

# --- fmax(dt, 1.0) loop steps (0x30f168 / 0x30f628) -------------------------------------------
# Both loops step by fmaxnm(s_dt, 1.0) and subtract that step from dt: at 30/60 FPS the
# step equals dt (2.0/1.0), but at >60 FPS dt is fractional so the loop always steps a
# full 1.0 and runs at double speed. The floor of 1.0 is half of the units of a frame of
# 30 FPS: above 30 it is half of those of this frame (0.5 at 60, 0.25 at 120).
def _step_patch(want, dt_reg, dst_reg, one_reg):
    def patch(gen, a):
        expect(gen, a, want)  # fmaxnm sDst, sDt, sOne (the 1.0 constant)
        return (
            '{\n'
            f'    float dt_l = VSF32({dt_reg}), fl = 0.5f * dt_units();\n'
            '    if (dt_above30())\n'
            f'        VSF32({dst_reg}) = dt_l > fl ? dt_l : fl;  // step = dt, not 1.0\n'
            '    else\n'
            f'        fp_op_s(c, FOP_MAXNM, {dst_reg}, {dt_reg}, {one_reg});  // original\n'
            '}\n'
        )
    return patch

PATCHES[0x700030f168] = _step_patch(0x1e2a692b, 9, 11, 10)   # s9 dt, s10 = 1.0, dst s11
PATCHES[0x700030f628] = _step_patch(0x1e2b694d, 10, 13, 11)  # s10 dt, s11 = 1.0, dst s13

# --- trail queues (0x6f75f8 / 0x6f776c) --------------------------------------------------------
# Both trail loops push one sample per whole 1/59.94 s unit: s8 = [T+0x68] (dt), and while
# s8 > 0 they push and do s8 += -1.0 — so the per-frame sample count is (int)dt and the
# fraction is discarded every frame. At >60 FPS each frame still pushes one sample, i.e.
# twice (or more) the sample rate of 60. Feed the loop dtstep_whole() instead of raw dt so
# the carried tick fraction paces the pushes exactly like at 60.
def _trail_patch(want, reg=8):
    def patch(gen, a):
        expect(gen, a, want)  # ldr s<reg>, [x8, #0x68] (x8 = T, clock 1's dt)
        return (
            '{\n'
            '    uint64_t t_tr = LD64(0x700184a020ull);\n'
            f'    VSF32({reg}) = dtstep_loop(t_tr + 0x58ull, dt_fld(t_tr + 0x68ull));  // whole units this frame\n'
            '}\n'
        )
    return patch

PATCHES[0x70006f75bc] = _trail_patch(0xbd406908)
PATCHES[0x70006f773c] = _trail_patch(0xbd406908)

# Same family, found while classifying 0x500ac4: the producer inside 0x6f6d20 also loops
# one emit per whole unit of clock 1's dt (0x6f6e54: s8 = [T+0x68], while s8 > 0 emit).
PATCHES[0x70006f6e54] = _trail_patch(0xbd406908)

# Same loop inside the arms' Script state (f_6f6d20, 0x6fba50): while (dt > 0) x += (t - x) / 3;
# dt -= 1, with s5 = [T+0x68] feeding the loop and the step towards the target in [obj+0x190].
# Above 60 FPS the raw fractional dt still ran one whole step per frame: the arms moved twice
# as fast. Feed the loop dtstep_whole() like the rest of the family (x19 = the arms object).
# Verified 25/11: with the patch in, the title responds to A and the boss battle input
# (SETUP W1C3_BossArea + BTL HBE) advances the dialog; kept unconditionally.
PATCHES[0x70006fba50] = _trail_patch(0xbd406905, 5)

# --- 0x500ac4: per-object motion loop, one whole-unit step per iteration -----------------------
# x0 = object; the loop runs once per whole unit of the object's own clock dt, reading the
# clock through [obj] -> +0x588 -> +0x20 (the chain dtstep_whole expects) and stepping
# position/velocity fields by fixed per-unit amounts: at >60 FPS the discarded fraction
# doubles the pace. The instruction patching s8 already has the clock struct in x9.
def _objstep_patch(want):
    def patch(gen, a):
        expect(gen, a, want)  # ldr s8, [x9, #0x10] (x9 = the object's clock struct)
        return (
            '{\n'
            '    VSF32(8) = dtstep_loop(c->x[9], dt_fld(c->x[9] + 0x10ull));  // whole units this frame\n'
            '}\n'
        )
    return patch

PATCHES[0x7000500a8c] = _objstep_patch(0xbd401128)

# --- 0x7a3028: same family, clock 2 ------------------------------------------------------------
# s11 = [T+0xa0] (clock 2's dt), while (s11 > 0) { move object (bl 0x7adaa0); s11 -= 1 }.
def _clock2step_patch(want):
    def patch(gen, a):
        expect(gen, a, want)  # ldr s11, [x8, #0xa0] (x8 = T)
        return (
            '{\n'
            '    uint64_t t_c2 = LD64(0x700184a020ull);\n'
            '    VSF32(11) = dtstep_loop(t_c2 + 0x90ull, dt_fld(t_c2 + 0xa0ull));  // whole units this frame\n'
            '}\n'
        )
    return patch

PATCHES[0x70007a2ff4] = _clock2step_patch(0xbd40a10b)

# --- setjmp / longjmp --------------------------------------------------------------------------
# A longjmp goes back to the middle of a function that called setjmp: "br x30" to an address that is no function (FATAL). In sdk: the
# errors of libjpeg (nn::image), of another library and the exit of a thread. The one that matters is the picture of a saved game: the
# encoder says through it that the picture does not fit in its buffer, and the game tries again with less quality (the theater of Shogun
# Studios: every map of it crashed on entering, when it saves). The host's setjmp keeps the place (tools/gamelib_entry.c, lj_*).
def _setjmp_call(gen, a):
    w = expect(gen, a, 0x94000000, 0xFC000000)  # bl setjmp (the plt of 0x700a4d8c84)
    off = (w & 0x3FFFFFF) - ((w & 0x2000000) << 1)
    assert a + 4 * off == 0x700a522840, f'{a:#x}: not a call of setjmp'
    return ('{ extern void f_700a522840(Cpu *c), lj_land(Cpu *c); extern void *lj_slot(uint64_t jb);\n'
            '    void *h = lj_slot(c->x[0]);\n'
            f'    c->x[30] = {a + 4:#x}ull; f_700a522840(c);\n'
            '    if (GUEST_SETJMP(h)) lj_land(c); }')

def _longjmp(gen, a):
    expect(gen, a, 0xa9405013)  # ldp x19, x20, [x0]: its first instruction
    orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
    return '{ extern void lj_jump(Cpu *c); lj_jump(c); }\n    ' + orig

for _a in (0x700a0345fc, 0x700a034de8, 0x700a315f24, 0x700a51d1bc):
    PATCHES[_a] = _setjmp_call
PATCHES[0x700a4d8c44] = _longjmp


# --- the resolution the scene is drawn at ------------------------------------------------------------------------------------------------
# The game draws the scene at 1600 x 900 (docked; 1536 x 864 in the maps of a flag) and enlarges it to 1920 x 1080, where the interface
# goes. All of it hangs from these constants: the size its render targets are made with and the size in use (scene +0x3088 / +0x3090).
# Multiplied by the setting (res_scale in tools/gamelib_entry.c; 1 = the console's own).
def _res_set(fn, reg, lo=True, hi=False):
    """C: the low (lo) and/or high half of x<reg> through fn; untouched when fn leaves it as it was."""
    l = f'{fn}((uint32_t)v)' if lo else '(uint32_t)v'
    if not hi:
        return f'{{ extern uint32_t {fn}(uint32_t v); uint64_t v = c->x[{reg}]; uint32_t s = {l}; if (s != (uint32_t)v) c->x[{reg}] = s; }}'
    return (f'{{ extern uint32_t {fn}(uint32_t v); uint64_t v = c->x[{reg}]; '
            f'c->x[{reg}] = {l} | (uint64_t){fn}((uint32_t)(v >> 32)) << 32; }}')

def _res_after(want, reg, both=False):
    def patch(gen, a):
        expect(gen, a, want)
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        return f'{orig}\n    {_res_set("res_scale", reg, hi=both)}'
    return patch

def _res_before(want, reg):
    def patch(gen, a):
        expect(gen, a, want)
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        return f'{_res_set("res_scale", reg)}\n    {orig}'
    return patch

for _a, _r in ((0x5b9850, 8), (0x5ba8c0, 8), (0x5bae68, 8), (0x5baf60, 8), (0x5bb038, 8), (0x5f2cac, 8), (0x63db00, 8)):  # movk x, #900, lsl 32
    PATCHES[0x7000000000 + _a] = _res_after(0xf2c07080 | _r, _r, True)
for _a, _r in ((0x5f17fc, 2), (0x5f1858, 2), (0x5f18b4, 2), (0x605de4, 1), (0x62c798, 1), (0x959ccc, 1), (0x814f4c, 9)):    # mov w, #1600
    PATCHES[0x7000000000 + _a] = _res_after(0x5280c800 | _r, _r)
for _a, _r in ((0x5f1800, 3), (0x5f185c, 3), (0x5f18b8, 3), (0x605de8, 2), (0x62c79c, 2), (0x959cd0, 2), (0x814f6c, 10)):   # mov w, #900
    PATCHES[0x7000000000 + _a] = _res_after(0x52807080 | _r, _r)
for _a, _w, _r in ((0x5bf4ac, 0xb9309268, 8), (0x5bf4b8, 0xb9309669, 9), (0x5bf680, 0xb9309268, 8), (0x5bf684, 0xb9309669, 9)):  # str w, [x19, #0x3090 / 0x3094]
    PATCHES[0x7000000000 + _a] = _res_before(_w, _r)

# The picture itself (1920 x 1080): the engine has a 3840 x 2160 mode of its own, taken when the scene is that size (every "cmp #3840 /
# cmp #2160": viewports, the interface's scale, the crop of the window); only its textures are made for 1080 lines. res_out() doubles them.
def _out_after(want, reg, hi=False, lo=True):
    def patch(gen, a):
        expect(gen, a, want)
        orig = '\n    '.join(gen.render_single(gen.lift(a), a, None, set()))
        return f'{orig}\n    {_res_set("res_out", reg, lo, hi)}'
    return patch

PATCHES[0x70005baa3c] = _out_after(0xf2c0f009, 9, hi=True, lo=False)               # movk x9, #1920, lsl 32 (format in the low half)
PATCHES[0x70005baa4c] = _out_after(0x52808708, 8)                         # mov w8, #1080
PATCHES[0x70005bb184] = _out_after(0xf2c08708, 8, hi=True)       # movk x8, #1080, lsl 32
for _a, _w, _r in ((0x5f19c8, 0x52808703, 3), (0x5f19d4, 0x32190fe2, 2), (0x630110, 0x52808718, 24), (0x630118, 0x32190fe1, 1),
                   (0x630134, 0x32190fe1, 1)):
    PATCHES[0x7000000000 + _a] = _out_after(_w, _r)
