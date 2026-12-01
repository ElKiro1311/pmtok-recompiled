// Six-axis sensor tests (runtime/hle/sixaxis.c): layout, rest, injected tilt and the SDK quaternion recovered
// from the direction rows (SixAxisSensorState::GetQuaternion, sdk+0x355dc0: z*w=(m01-m10)/4, y*w=(m20-m02)/4,
// x*w=(m12-m21)/4 — rows = image of the X, Y, Z axes, positive rotation clockwise). Only sample index 0 is
// compared: it must be the NEWEST one.
// Build: gcc -O1 -Iruntime -o build/tmp/test_sixaxis.exe tests/test_sixaxis.c runtime/hle/sixaxis.c -lm
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/hle/sixaxis.h"

static int fails;

#define CHECK(cond, msg)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) { printf("FAIL: %s\n", msg); fails++; }                                                 \
    } while (0)

static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }

// Clock control: the test advances time by hand.
static uint64_t now_ns;
static uint64_t test_clock(void) { return now_ns; }
static void tick(uint64_t ns) { now_ns += ns; }

// SDK GetQuaternion recovered from the direction rows of one state.
static void sdk_quaternion(const SaState *s, double q[4]) {
    const float *m = s->direction;  // m[i][j] = m[3*i + j]
    double w2 = 1.0 + (double)m[0] + m[4] + m[8];
    if (w2 < 0) w2 = 0;  // numerical guard
    q[0] = sqrt(w2) / 2;
    q[1] = ((double)m[5] - m[7]) / 4 / q[0];  // x*w = (m12 - m21) / 4
    q[2] = ((double)m[6] - m[2]) / 4 / q[0];  // y*w = (m20 - m02) / 4
    q[3] = ((double)m[1] - m[3]) / 4 / q[0];  // z*w = (m01 - m10) / 4
}

int main(void) {
    sa_set_clock(test_clock);
    uint32_t h_fullkey[3], h_hand[3], h_dual[2];

    // ---- handles: 1 FullKey, 1 Handheld, 2 JoyDual (even if the game asks for n = 8) ----
    uint32_t h_big[8];
    CHECK(sa_make_handles(SA_STYLE_FULLKEY, 0, h_big, 8) == 1, "fullkey: returns 1");
    CHECK(sa_make_handles(SA_STYLE_HANDHELD, 0, h_big, 8) == 1, "handheld: returns 1");
    CHECK(sa_make_handles(SA_STYLE_JOYDUAL, 0, h_big, 8) == 2, "joydual: returns 2");
    CHECK(sa_make_handles(SA_STYLE_JOYDUAL, 0, h_big, 1) == 1, "joydual with n=1: 1");
    CHECK(sa_make_handles(SA_STYLE_FULLKEY, 0, h_fullkey, 3) == 1, "make_handles fullkey");
    CHECK(sa_make_handles(SA_STYLE_HANDHELD, 0, h_hand, 3) == 1, "make_handles handheld");
    CHECK(sa_make_handles(SA_STYLE_JOYDUAL, 0, h_dual, 2) == 2, "make_icons joydual");
    CHECK(h_fullkey[0] != h_hand[0] && h_fullkey[0] != h_dual[0] && h_hand[0] != h_dual[0], "different styles");
    CHECK(h_dual[0] != h_dual[1], "joydual: two different controllers");

    // ---- gate: no Start, no samples; the wrong style gets none either ----
    SaState st[SA_COUNT];
    memset(st, 0xEE, sizeof st);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 0, "no Start: 0 samples");
    sa_start(h_fullkey[0]);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 0, "inactive style (Handheld): FullKey gets none");
    sa_set_active_style(SA_STYLE_FULLKEY);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 0, "first tick: ring empty");
    tick(SA_INTERVAL_NS);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 1, "second tick: 1 sample");
    sa_stop(h_fullkey[0]);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 0, "after Stop: 0 samples");

    // ---- rest: flat at rest, accelerometer (0, 0, -1) g, identity direction, IsConnected ----
    sa_reset();
    sa_set_active_style(SA_STYLE_FULLKEY);
    sa_start(h_fullkey[0]);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 0, "reset: first read starts the clock");
    tick(SA_INTERVAL_NS);
    tick(SA_INTERVAL_NS);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 2, "rest: 2 samples");
    const SaState *s0 = &st[0];  // ONLY index 0: the newest one
    CHECK(s0->attributes & 1, "IsConnected (bit 0) set");
    CHECK(s0->delta_time_ns == 5000000, "delta_time 5 ms");
    CHECK(near(s0->acceleration[0], 0, 1e-4) && near(s0->acceleration[1], 0, 1e-4) &&
              near(s0->acceleration[2], -1, 1e-4),
          "rest: acceleration = (0, 0, -1) g");
    CHECK(near(s0->direction[0], 1, 1e-5) && near(s0->direction[4], 1, 1e-5) && near(s0->direction[8], 1, 1e-5) &&
              near(s0->direction[1], 0, 1e-5) && near(s0->direction[2], 0, 1e-5),
          "rest: direction = identity");
    CHECK(near(s0->angular_velocity[0], 0, 1e-6) && near(s0->angular_velocity[1], 0, 1e-6) &&
              near(s0->angular_velocity[2], 0, 1e-6),
          "rest: angular_velocity = 0");

    // ---- index 0 is the newest (strictly decreasing sampling_number order) ----
    for (int i = 0; i < 30; i++) tick(SA_INTERVAL_NS);
    int n = sa_get_states(st, SA_COUNT, h_fullkey[0]);
    CHECK(n == SA_COUNT, "30 ticks: ring full (16)");
    CHECK(st[0].sampling_number > st[1].sampling_number && st[1].sampling_number > st[2].sampling_number,
          "index 0 = newest sample");
    CHECK(st[0].sampling_number - st[15].sampling_number == 15, "16 consecutive samples");

    // ---- G roll +30 degrees (held): direction row 2 = (0, 0.5, 0.866)... image of Z,
    // row 0 = (0.866, 0, -0.5) image of X; the SDK recovers qy(15 degrees) ----
    sa_inject(0, 0, 30, 0);
    for (int i = 0; i < 30; i++) tick(SA_INTERVAL_NS);  // 150 ms: the 240 deg/s ramp has settled
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == SA_COUNT, "G roll: samples");
    s0 = &st[0];
    CHECK(near(s0->direction[0], 0.8660254, 1e-5) && near(s0->direction[1], 0, 1e-5) &&
              near(s0->direction[2], -0.5, 1e-5),
          "roll +30: row 0 (image of X) = (0.866, 0, -0.5)");
    CHECK(near(s0->direction[6], 0.5, 1e-5) && near(s0->direction[7], 0, 1e-5) &&
              near(s0->direction[8], 0.8660254, 1e-5),
          "roll +30: row 2 (image of Z) = (0.5, 0, 0.866)");
    double q[4], qr[4] = {cos(15 * M_PI / 180), 0, sin(15 * M_PI / 180), 0};
    sdk_quaternion(s0, q);
    CHECK(near(q[0], qr[0], 1e-4) && near(q[1], 0, 1e-4) && near(q[2], qr[2], 1e-4) && near(q[3], 0, 1e-4),
          "SDK GetQuaternion(direction) = qy(15 degrees) (roll +30)");
    double cur_p, cur_y, cur_r;
    sa_angles_deg(&cur_p, &cur_y, &cur_r);
    CHECK(near(cur_r, 30, 0.1), "sa_angles_deg: roll 30");
    CHECK(near(s0->acceleration[0], 0.5, 1e-4) && near(s0->acceleration[1], 0, 1e-4) &&
              near(s0->acceleration[2], -0.8660254, 1e-4),
          "roll +30: accel = (0.5, 0, -0.866) g");
    CHECK(near(s0->angle[1], 30.0 / 360.0, 1e-3), "angle Y accumulated 30/360");

    // ---- GH held: 20 more samples and it stays (no leak) ----
    double r_before = cur_r;
    for (int i = 0; i < 20; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_angles_deg(&cur_p, &cur_y, &cur_r);
    CHECK(near(cur_r, r_before, 0.05), "held: 100 ms more and roll still 30");

    // ---- pitch +30 (G 30 0 0): image of Y = (0, 0.866, 0.5), accel = (0, -0.5, -0.866) ----
    sa_inject(30, 0, 0, 0);
    for (int i = 0; i < 30; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    s0 = &st[0];
    CHECK(near(s0->direction[3], 0, 1e-5) && near(s0->direction[4], 0.8660254, 1e-5) &&
              near(s0->direction[5], 0.5, 1e-5),
          "pitch +30: row 1 (image of Y) = (0, 0.866, 0.5)");
    CHECK(near(s0->acceleration[0], 0, 1e-4) && near(s0->acceleration[1], -0.5, 1e-4) &&
              near(s0->acceleration[2], -0.8660254, 1e-4),
          "pitch +30: accel = (0, -0.5, -0.866) g");
    sdk_quaternion(s0, q);
    CHECK(near(q[0], cos(15 * M_PI / 180), 1e-4) && near(q[1], sin(15 * M_PI / 180), 1e-4) &&
              near(q[2], 0, 1e-4) && near(q[3], 0, 1e-4),
          "SDK GetQuaternion(direction) = qx(15 degrees) (pitch +30)");

    // ---- yaw +90 (G 0 90 0): 75 ramp samples; gravity unchanged; the SDK recovers qz(45) ----
    sa_inject(0, 90, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    s0 = &st[0];
    CHECK(near(s0->acceleration[0], 0, 1e-4) && near(s0->acceleration[1], 0, 1e-4) &&
              near(s0->acceleration[2], -1, 1e-4),
          "yaw +90: accel still (0, 0, -1) g");
    CHECK(near(s0->direction[3], -1, 1e-5) && near(s0->direction[4], 0, 1e-5) && near(s0->direction[5], 0, 1e-5),
          "yaw +90: image of Y = (-1, 0, 0)");
    sdk_quaternion(s0, q);
    CHECK(near(q[0], cos(45 * M_PI / 180), 1e-4) && near(q[3], sin(45 * M_PI / 180), 1e-4),
          "SDK GetQuaternion(direction) = qz(45 degrees) (yaw +90)");

    // ---- angular_velocity per axis (nn: X = pitch, Y = roll, Z = yaw; 1 ramp sample = 0.667 u/s) ----
    // (one read consumes the advance: the target only applies to samples running AFTER it)
    sa_inject(0, 0, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);  // back to flat
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_inject(30, 0, 0, 0);
    tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    CHECK(near(st[0].angular_velocity[0], 0.66667, 0.01) && fabs(st[0].angular_velocity[1]) < 1e-6 &&
              fabs(st[0].angular_velocity[2]) < 1e-6,
          "pitch: velocity only on X");
    sa_inject(0, 0, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_inject(0, 0, 30, 0);
    tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    CHECK(near(st[0].angular_velocity[1], 0.66667, 0.01) && fabs(st[0].angular_velocity[0]) < 1e-6 &&
              fabs(st[0].angular_velocity[2]) < 1e-6,
          "roll: velocity only on Y (index 1)");
    sa_inject(0, 0, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_inject(0, 30, 0, 0);
    tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    CHECK(near(st[0].angular_velocity[2], 0.66667, 0.01) && fabs(st[0].angular_velocity[0]) < 1e-6 &&
              fabs(st[0].angular_velocity[1]) < 1e-6,
          "yaw: velocity only on Z");

    // ---- the stick that stands in for the sensor (sa_tilt): follows it on every read, returns to rest, a live G/GH wins ----
    sa_inject(0, 0, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);
    double tp, ty, tr;
    sa_tilt(0, 0, 20);
    for (int i = 0; i < 60; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_angles_deg(&tp, &ty, &tr);
    CHECK(near(tr, 20, 1e-6) && near(tp, 0, 1e-6), "stick: roll 20");
    sa_tilt(15, 0, -10);
    for (int i = 0; i < 60; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_angles_deg(&tp, &ty, &tr);
    CHECK(near(tr, -10, 1e-6) && near(tp, 15, 1e-6), "stick: the next tilt replaces the first one");
    sa_inject(30, 0, 0, 0);
    sa_tilt(0, 0, 20);
    for (int i = 0; i < 60; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_angles_deg(&tp, &ty, &tr);
    CHECK(near(tp, 30, 1e-6) && near(tr, 0, 1e-6), "stick: a live GH wins");
    sa_inject(0, 0, 0, 0);
    sa_tilt(0, 0, 0);
    for (int i = 0; i < 60; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_angles_deg(&tp, &ty, &tr);
    CHECK(near(tp, 0, 1e-6) && near(tr, 0, 1e-6) && !sa_inject_active(), "stick: back at rest");

    // ---- real pad (sa_pad_feed): the per-axis gyro shows up only at its nn index (X=pitch, Y=roll, Z=yaw) ----
    sa_reset();
    sa_start(h_fullkey[0]);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);  // consume the read that starts the clock
    const float W = 3.14159265358979323846f;    // rad/s = 0.5 turns/s
    {   float g[3] = {W, 0, 0};                 // X SDL = X nn = pitch
        sa_pad_feed(g, NULL);
        tick(SA_INTERVAL_NS);
        sa_get_states(st, SA_COUNT, h_fullkey[0]);
        CHECK(near(st[0].angular_velocity[0], 0.5, 0.01) && fabs(st[0].angular_velocity[1]) < 1e-6 &&
                  fabs(st[0].angular_velocity[2]) < 1e-6,
              "pad gyro X: pitch only on X");
    }
    {   float g[3] = {0, 0, -W};                // Y nn (roll) = -Z SDL
        sa_pad_feed(g, NULL);
        tick(SA_INTERVAL_NS);
        sa_get_states(st, SA_COUNT, h_fullkey[0]);
        CHECK(near(st[0].angular_velocity[1], 0.5, 0.01) && fabs(st[0].angular_velocity[0]) < 1e-6 &&
                  fabs(st[0].angular_velocity[2]) < 1e-6,
              "pad gyro -Z: roll only on Y (index 1)");
    }
    {   float g[3] = {0, W, 0};                 // Z nn (yaw) = Y SDL
        sa_pad_feed(g, NULL);
        tick(SA_INTERVAL_NS);
        sa_get_states(st, SA_COUNT, h_fullkey[0]);
        CHECK(near(st[0].angular_velocity[2], 0.5, 0.01) && fabs(st[0].angular_velocity[0]) < 1e-6 &&
                  fabs(st[0].angular_velocity[1]) < 1e-6,
              "pad gyro Y: yaw only on Z");
    }

    sa_pad_feed(NULL, NULL);  // no controller any more (its last gyro would keep turning the orientation)

    // ---- SK: 6 Hz shake, ±2.5 g on X/Z, ±1.5 turns/s on X, orientation ±15 degrees ----
    sa_inject(0, 0, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);  // flat and no active injection
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    sa_shake(200000000ull);  // 200 ms = 40 muestras
    for (int i = 0; i < 40; i++) tick(SA_INTERVAL_NS);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    double max_ax = 0, max_az = 0, max_wx = 0, max_qx = 0;
    for (int i = 0; i < SA_COUNT; i++) {
        if (fabs(st[i].acceleration[0]) > max_ax) max_ax = fabs(st[i].acceleration[0]);
        if (fabs(st[i].acceleration[2] + 1) > max_az) max_az = fabs(st[i].acceleration[2] + 1);  // base -1 g
        if (fabs(st[i].angular_velocity[0]) > max_wx) max_wx = fabs(st[i].angular_velocity[0]);
        sdk_quaternion(&st[i], q);
        if (fabs(q[1]) > max_qx) max_qx = fabs(q[1]);
    }
    CHECK(near(max_ax, 2.5, 0.35), "SK: X acceleration peak 2.5 g");
    CHECK(near(max_az, 2.5, 0.35), "SK: Z acceleration peak 2.5 g above gravity");
    CHECK(near(max_wx, 1.5, 0.2), "SK: X angular velocity peak 1.5 turns/s");
    CHECK(max_qx > 0.05, "SK: the orientation oscillates (qx of ±15 degrees)");
    for (int i = 0; i < 10; i++) tick(SA_INTERVAL_NS);  // the shake turns itself off
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    CHECK(near(st[0].acceleration[0], 0, 1e-4) && near(st[0].acceleration[2], -1, 1e-4) &&
              !st[0].angular_velocity[0],
          "SK: back at rest when it ends");

    // ---- G with duration releases itself (with its ramp): first back to flat ----
    sa_inject(0, 0, 0, 0);
    for (int i = 0; i < 80; i++) tick(SA_INTERVAL_NS);
    sa_inject(30, 0, 0, 100000000ull);  // 100 ms
    for (int i = 0; i < 60; i++) tick(SA_INTERVAL_NS);  // 300 ms: applied and back to 0
    sa_get_states(st, SA_COUNT, h_fullkey[0]);
    s0 = &st[0];
    CHECK(near(s0->direction[0], 1, 1e-4) && near(s0->direction[8], 1, 1e-4) && near(s0->direction[2], 0, 1e-4),
          "G with deadline: back at rest");

    // ---- Handheld: the same ring seen from another style answers when active ----
    sa_set_active_style(SA_STYLE_HANDHELD);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == 0, "active Handheld: FullKey silent");
    sa_start(h_hand[0]);
    tick(SA_INTERVAL_NS);
    CHECK(sa_get_states(st, SA_COUNT, h_hand[0]) >= 1, "active Handheld: Handheld receives");

    // ---- without touching the style (default = FullKey ALWAYS, pad or not) ----
    sa_reset();
    sa_start(h_fullkey[0]);
    sa_start(h_hand[0]);
    sa_get_states(st, SA_COUNT, h_fullkey[0]);  // consume the read that starts the clock
    for (int i = 0; i < SA_COUNT; i++) tick(SA_INTERVAL_NS);
    CHECK(sa_get_states(st, SA_COUNT, h_fullkey[0]) == SA_COUNT, "no pad: FullKey gives 16 samples");
    CHECK(st[0].attributes & 1, "no pad: FullKey connected (IsConnected)");
    CHECK(sa_get_states(st, SA_COUNT, h_hand[0]) == 0, "no pad: Handheld silent (0 samples)");

    // ---- reset: releases everything ----
    sa_reset();
    CHECK(sa_get_states(st, SA_COUNT, h_hand[0]) == 0, "reset: no Start, no samples");

    printf(fails ? "test_sixaxis: %d FAILURES\n" : "test_sixaxis: OK\n", fails);
    return fails ? 1 : 0;
}
