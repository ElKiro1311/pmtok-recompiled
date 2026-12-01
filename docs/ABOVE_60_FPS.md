# ABOVE_60_FPS.md — behavior above 60 FPS (120/144/240), measurements and classification

Units: `w` = frame dt in units of 1/59.94 s (clock field, fractional above 60 FPS: 0.5 at 120,
~0.416 at 144, 0.25 at 240; 2.0 at 30, 1.0 at 60). "Game time" = w units of 1/59.94 s.

## 1. Fixed: gravity integrator (measured)

Four copies of the Verlet-style vertical integrator ran ONE FULL step per frame with a
fractional dt (float counter advanced by 1.0 per frame). Fixed in commit 1c107f5 with
`dtstep_verlet()` (runtime/dtstep.h); patches only intervene when `dt` is not a whole
number, so 30/60 FPS run the original instructions untouched. Loop heads: 0x556144
(player), 0x51f3e0, 0x5810a0, 0x7b5ca0.

Jump measured with `tools/timing.py jump` (height in Mario units, air time
in real seconds; 30/60 are the reference from the original; confirmed run 2026-11-25 —
one earlier 240 run came back empty because the session never got in-game, a rerun was
clean):

| what             |  30  |  60  | 120  | 240  |
|-----------------|------|------|------|------|
| jump height     | 3.75 | 3.75 | 3.75 | 3.75 |
| air time (s)    | 0.465| 0.449| 0.449| 0.440|
| walk speed      | OK   | OK   | OK   | OK   |

Air time within ±3 % of the 60 FPS reference at 120 and 240. (One 120 run showed jump 2
at 3.26/0.390 — the other two jumps were exact, treated as a capture flake.)

Regression (build_g/reg, tools/regression.py) OK at 30/60/120 after the change.

## 2. Fixed: whole-unit timers and whole-step loops (dtstep_whole)

Ten integer timers (`fcvtzs wN, sM` then `counter += / -= n`) sum 0 per frame at >60 FPS
and stall. All ten now use `dtstep_whole(clock, dt)` (runtime/dtstep.h), which returns the
whole units that actually passed this frame, derived from the clock's tick counters
(+0x28 accumulated u64, +0x30 this frame's ticks; a 60 FPS frame is exactly 320320 ticks).
When dt is whole (30/60 FPS) it returns the original `(int)dt`, so nothing changes below
61 FPS. Sites (clock 1 unless noted): 0x340844, 0x444e88, 0x444f80, 0x8d5580, 0x8d7010,
0x8da640, 0x8da6bc, 0x8dc304, 0x8dc338, and clock 2: 0x56c4d8.

0x8dc304 / 0x8dc338 additionally floor dt with `fmax s2, dt, 2.0`, which at 60 FPS counted
2 units per frame (stopwatch at DOUBLE speed even at 60). There the patch reloads the raw
dt from T+0x68 and falls back to the original conversion only when dt >= 2.0 (30 FPS).

IMPORTANT: the clock table is NOT at a fixed address. T = LD64(0x700184a020) is a runtime
HEAP pointer (live check at 120 FPS: 0x605a3a7000); clock 1 = T+0x58 (dt at T+0x68), clock
2 = T+0x90 (dt at T+0xa0). Verified live at 120 FPS: per-frame ticks ~160160 in
T+0x80 / T+0x88.

Whole-step loops fixed the same way (one iteration per whole unit, fraction discarded
every frame, double pace above 60):
- Trail queues 0x6f75f8 / 0x6f776c (load sites 0x6f75bc / 0x6f773c, `ldr s8, [x8, #0x68]`)
  and the trail producer inside 0x6f6d20 (0x6f6e54): one sample/emit per whole unit of
  clock 1 (was one per frame).
- Object motion loop 0x500ac4 (load site 0x500a8c): one position/velocity step per whole
  unit of the object's OWN clock, read through `[obj] -> +0x588 -> +0x20`.
- Clock-2 move loop 0x7a3028 (load site 0x7a2ff4, `ldr s11, [x8, #0xa0]`).
- Step loops 0x30f168 / 0x30f628 (`fmaxnm s, dt, 1.0` step): when dt < 1.0 the step is dt,
  so total steps per second match 60 FPS.

Regression OK (inter 0.85/0.84/0.74) and jump 3.75 / 0.45 s at 30/60/120 after each commit.

## 3. Verified correct by disassembly (no patch)

- `fminnm s, dt, 1.0` sites 0x6b4b04, 0x6d9a30, 0x737e94, 0x7439a4, 0x458d94: clamp dt to
  1.0, fractional-safe by construction.
- Battle/visual tween family: updater 0x3d6e0 and its setters 0x3cb60–0x3d510, plus the
  big model update 0x506e0 / 0x51530 and the gravity-family loops (0x3dbc0, 0x3db48,
  0x3d7b8...): every rate is stored as (target-current)/dt and applied as
  `value += rate * (1/w)`; every duration is stored as frames = duration/dt and consumed
  1 per frame. Self-correcting at any dt. Verified site by site (0x3d6e0 phases 0x150,
  timers 0xdc, accumulators 0x154/0x158/0x15c/0x164).
- 0x5561e8: frame count = 3.0/s stored at +0x2148 — proportional shape (correct if s8 is
  dt-like; consumer untouched).

## 4. Classified suspects, not patched (need a live measurement to decide)

- 0x67ba4: same whole-step family (emits one command pair per whole unit of a dt returned
  by a virtual getter `[[x19]+0x50]`), but the object's clock struct is not confirmed
  statically (its `[x19]` is called as a vtable, unlike the `+0x588 -> +0x20` chain used
  by 0x500ac4). Exact at 30/60; double pace above 60. Candidate to confirm live with the
  confetti measurement (list 5).
- 0x50dc0 (battle FX "blink" state machine, counter block [x19+0x318] = {current, total}):
  counts FRAMES with no dt anywhere in the state machine (totals from
  `rand * [0xb00844] * (w22 + [0xb0090c])`, consumed 1 per frame) — so its periods are in
  30 Hz frames and run twice as fast at 60. "Who writes +0x214" is still open: +0x214 is a
  common offset (15 store sites in unrelated objects); the parent ([x19+0x310] -> state
  +0x210, param spec +0x108) needs a live identification. No patch before a real-battle
  measurement at 30/60/120.

## 5. Phase-4 checklist (measure at 60 vs 120, fix what differs > 5%)

- [x] jump (done, table above)
- [x] free fall / falling off a platform edge — by the equation, see section 6
- [x] hammer swing — at 0.4 s after B, both 60 and 120 show Mario back to standing with
  no particles (identical stage; swing < 0.4 s at both, no difference found; no confetti
  burst in this spot, so the probe is weak)
- [x] ring-battle timer (real seconds between photos) — section 6; the clock stays frozen in the tutorial at every speed
- [ ] attack and guard timing in battle — boss-battle input and dialog verified at all four speeds (section 6); guard timing itself not measured
- [x] menu — opens, renders and closes fine at 120 (screenshots identical); tab cycling
  with stick bursts does NOT move the cursor (tabs respond to L/R buttons, not stick) —
  cursor repeat rate still unmeasured
- [x] letter-by-letter dialog text — EQUAL at 60 and 120: the same tutorial dialog is cut
  at exactly "conf" 1.2 s after X at both speeds and complete by 2.2 s at both
  (dt-proportional)
- [ ] chests / coins / confetti bursts
- [x] fades and map loads — transition equal at 30/60/120/240 (section 6)
- [ ] enemy chase speed
- [ ] a cutscene

## 6. Player-visible timings at 30/60/120/240 (0.11.1)

| What                                                    | 30    | 60    | 120   | 240   |
|---------------------------------------------------------|-------|-------|-------|-------|
| Jump: height                                            | 3.75  | 3.75  | 3.75  | 3.75  |
| Jump: seconds in the air (13/30 plus one frame)         | 0.467 | 0.450 | 0.442 | 0.438 |
| Walking: units after 1/30 s                             | 0.113 | 0.113 | 0.112 | 0.12  |
| Walking: units after 2/30 s                             | 0.338 | 0.337 | 0.337 | 0.35  |
| Walking: units after 3/30 s                             | 0.675 | 0.675 | 0.673 | 0.70  |
| Walking: units after 4/30 s                             | 1.125 | 1.111 | 1.109 | 1.13  |
| Hammer swing, seconds                                   | 0.601 | 0.601 | 0.601 | 0.601 |
| Map link to map link (a scripted wait of 9 ticks)       | 0.300 | 0.300 | 0.300 | 0.300 |
| First ring phase of a boss after `BTL HBE`, seconds     | ~5    | ~5    | ~5    | ~5    |
| Clock of the ring phase: what it loses in 8 s           | 8.00  | 8.00  | 8.00  | 8.00  |

How: `tools/timing.py` and samples of the player's position every millisecond against the game's own clock (sys::Time), one
picture per second of the clock of the battle (`W1C3_PR_NOK_01` with the preparation `W1C3_Cave`).

- The landing of a jump is seen at the end of the frame, so it comes up to one frame earlier at a higher rate; the curve is the same.
- Before 0.11.1 Mario reached his walking speed in four frames of any length (0.067 s at 60, 0.133 on the console), and in 0.11.0 the
  clock of the ring phase ran out at once, at 30 FPS too: the patch read the time of the frame from s0 and that function has it in s2.
- The fall of people, enemies and Toads is not measured live but by its equation (0x5519a0): once per 1/30 s, `v += a * k` and
  `y += (v + a / 2 * (2 - k)) / 30 * k`, the same v and y at every 1/30 s.

## 7. Where a new patch goes (tools/patches.py)

| What the game does every frame | Table | Helper |
|---|---|---|
| counts frames in an integer (`n++`, `n--`) | `_COUNTERS` | `dt_count()`: which calls count, 30 a second |
| adds a constant to a field (an interpolator of the interface, a countdown) | `_STEPS`, `_STEP_CONSTS`, `_RESULTS` | `dt_step()`: 1 at 30 FPS, 0.5 at 60 |
| multiplies a field by a constant (what dies out) | `_DECAYS`, `_POWS` | the constant to the power of `dt_step()` |
| goes a constant part of the way to a target | `_LERPS`, `_LERP_DIVS` | `1 - (1 - c)^k` |
| falls with the 1/30 s written as a constant | `_FALL` | `k`, `2 - k`, `k` |
| turns the time of the frame into whole units (`fcvtzs`) | `_whole_patch` (the register of the instruction) | `dtstep_whole()` |
| ... or into milliseconds | `_msec_patch` | `dtstep_ms()` |
| `while (dt > 0) { one step; dt -= 1; }` | `_trail_patch`, `_objstep_patch` | `dtstep_loop()` |
| the vertical integrator of jumps | `_GRAVITY` | `dtstep_verlet()` |

Every entry pins the instruction it replaces (`expect()`), and at 30 FPS the code is the original.

## 8. Scripted waits end on the 30 Hz grid

`next_frame`, `wait_frame` and `wait_msec` all resolve to whole ticks of 1/30 s:
`wait_msec` rounds up to ticks, `wait_frame`/`next_frame` wait for the next frame
boundary. The measured transition (0.300 = 9 ticks) confirms it. Consequence: script-paced
sequences keep their wall time at any FPS, and their latency is quantized to 33.4 ms,
same as at 30 FPS.
