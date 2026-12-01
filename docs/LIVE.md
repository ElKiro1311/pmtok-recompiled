# LIVE — play live with an external driver (fix 16)

Live control mode: a driver outside the game, with screenshots to look at, plays it without pre-written scripts. It
works with the game hidden and without audio, like the tests in `try_run.py`.

## Start and stop

```
tools/venv/Scripts/python.exe tools/live.py start [--seg 1800]   # hidden, no audio, PID in build/live.pid
tools/venv/Scripts/python.exe tools/live.py status               # t/fps/worst frame + whether it is alive
tools/venv/Scripts/python.exe tools/live.py stop                 # QUIT; if it does not end in 10 s, kills its PID
```

The game's log: `build/live.log`. Orders and screenshots folder: `build/live/`.

## Orders (`live.py cmd "…; …"` — run in order, waiting for each `done.txt`)

```
B <button> <ms>       # A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT (held ms, then released)
BH <button>           # press and HOLD the button; release it with BU (to tilt and press at the same time)
BU <button>           # release a button set with BH
S <x> <y> <ms>        # left stick, -100..100; y>0 = up (held ms, then released)
SH <x> <y>            # leaves the left stick at x,y; release it with SH 0 0
                      # HAMMER (B): the game picks the direction it hits from the stick at that instant; with no stick it
                      # hits to the side. To reach something on the back wall: SH 0 100; W 400; B B 120; W 200; SH 0 0
S2 <x> <y> <ms>       # RIGHT stick, -100..100 (it also feeds the gyro if gyro = stick)
S2H <x> <y>           # leaves the right stick at x,y; release it with S2H 0 0
G <pitch> <yaw> <roll> <ms>  # tilts the six-axis sensor, in DEGREES (thousand-fold arms);
                             # held ms then back to centre; it overrides the stick/real sensor
GH <pitch> <yaw> <roll>     # tilts and HOLDS while you play and press buttons: release with GH 0 0 0
                            # (it returns to centre on its ramp; GH commands until the next order)
SK <ms>               # shakes the controller for ms: 6 Hz wave with ±2.5 g on X/Z and ±1.5 turns/s
                      # on X (the orientation swings ±15 degrees); it does not block, it stops by itself
W <ms>                # wait
SHOT <name>           # screenshot of the presented frame, 640x360, into build/live/<name>.png
DBG                   # the next frame in detail, as F9: its passes as images (build/pass_*.png) and its draws in the log
MARK <text>           # "[live] text (t=… f=…)" line in the log
SETUP <id>            # the developers' preparation of data_setup_param.elf (GAMESTART, W1C1_Mountain, W3G2_Desert…):
                      # HP, confetti, coins, objects and companion of that point of the story (the scripts' native
                      # SetupEquipment); it is applied on the game thread once the map is running, before a jump enters
QUIT                  # closes the game
```

```
live.py cmd "B A 200; W 1000; B A 200"   # two As one second apart
live.py cmd "S 0 80 600"                 # walk up for half a second
live.py cmd "G 0 0 30 800"               # twist the controller 30º (roll) for 0.8 s: thousand-fold arms
live.py cmd "S2 60 0 500"                # right stick to the right (or tilt, with gyro = stick)
live.py shot titulo                      # prints the PNG path (waits until it exists)
live.py fps 60 120                       # mean FPS, worst gap, number of intervals > 40 ms
```

## Gyroscope (six axis, thousand-fold arms)

The game uses the six-axis sensor in the thousand-fold arms tutorial and in all of its
uses. Setting in `pmtok-recomp.ini`: `gyro = pad` (default: the controller's real sensors through SDL),
`gyro = stick` (the right stick tilts up to 50º — up: the tip up, right: the right side down — and returns to
the centre; pressed, it shakes; for whoever has no sensor; `auto` takes it when the controller has none) or `off` (flat sensor: only the sample number advances). Live, `G <pitch> <yaw>
<roll> <ms>` injects an explicit tilt in degrees (it overrides everything else) and `S2`
moves the right stick. `GH <p> <y> <r>` is the version that HOLDS while you keep giving
orders (press buttons with BH, walk with SH…); release it with `GH 0 0 0` — it returns to the centre on
its 240 º/s ramp. Axes (positive rotation to the right, like the real controller): `pitch` = about
the X axis (the controller's side): + tilts the tip towards you (nose up); `yaw` = about the vertical
axis: + turns to the left seen from above; `roll` = about the pointing axis: + lowers
the right edge (clockwise for the player). QUIT and the session limit (`--seg`) release
buttons, sticks and tilt by themselves. The game sees ~200 Hz (one sample every 5 ms) with an increasing
sample number, acceleration (rotated gravity), angular velocity and a 3x3 orientation matrix;
the log writes one line per second `[sixaxis] pitch … accel …` with the delivered values.

## How to play (protocol for the model with eyes)

1. `start`, wait ~20 s, `shot t0` (title). Move on with `B A 200` and `W`.
2. After every important action: `shot` and LOOK at the PNG before deciding the next step.
3. Dialogues: repeated `B A 200`. Menus: move with the stick, confirm with A, go back with B.
4. Walking: `S 0 100 500` (straight up), x/y combinations for diagonals.
5. Measure smoothness with `fps <t0> <t1>` using the t values from `status`. `MARK` before events
   (battle, area load) so they can be found later in the log.
6. Hard session limit: `--seg` (the game closes itself on reaching it). Always `stop` at the end.

Details of the internal protocol: `runtime/hle/live.c` (its own thread, numbered atomic
orders `NNNN.txt`, `done.txt` with the completed number; the main thread only reads
atoms that the HID polling already merges, so it never blocks).

## Jumping between maps and walking alone (mapa branch)

- `MAP <map> <link>` or `MAP <map> *x,y,z,dir`: leaves the current map and enters another as if you came back from the title
  (`runtime/hle/map_jump.c`). The links and objects of each map: `tools/map_objects.py <map>`.
- `EVTS`: lists in the log (`[evts]`) every function without parameters of the current map's scripts, with its namespace.
  `EVT <function>` starts one of them, the way a script does (`EVT W1G1::EvtBreakBridge::RunEvent`). An event started out of its
  place in the story may do nothing or fail for want of a character. `tools/event_tour.py` starts them all and photographs them.
- `tools/walk.py x,z [x,z …]`: walks to those points by reading Mario's position (main+0x183f300 → +0x260; x right,
  z towards the camera, ~12.6 units/s). No arguments: it says where he is.
- `tools/map_tour.py [filter] [from]`: visits every map (screenshot, FPS, skips, crashes) and builds screenshot sheets.
- Jumping to a map does NOT change the story: the scripts will see the flags of the loaded save.