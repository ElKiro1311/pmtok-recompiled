// Six-axis sensor (nn::hid) behind GetSixAxisSensorHandles / GetSixAxisSensorStates (see sixaxis.h).
// One global ring of SA_COUNT samples at 200 Hz feeds every (style, id) handle. Sources, in order of priority:
// injected tilt (live G/GH with a 240 deg/s ramp, also fed by gyro = stick), a real gamepad through SDL
// (quaternion integration + complementary filter against the accelerometer) or flat rest. Kept free of SDL so
// tests/test_sixaxis.c can link it alone (the clock is a hook).
#include <math.h>
#include <string.h>

#include "../hle.h"  // LOG, RT_ON_RESET
#include "../platform.h"  // plat_now_ns (phase 0: read trace)
#include "sixaxis.h"

#define SA_DEG_PER_SAMPLE 1.2  // 240 deg/s ramp: 1.2 deg per 5 ms sample
#define SA_FILTER_ALPHA 0.02f  // accelerometer pull per sample at 200 Hz (~1 s to correct drift)

static SaState ring[SA_COUNT];
static uint64_t ring_count;      // total samples generated (newest = ring_count - 1)
static int64_t sampling_number;  // monotonically increasing sample counter
static bool inited;
static uint64_t last_ns;
static uint64_t (*clock_ns)(void);

static uint32_t started[SA_COUNT];
static int started_n;
static uint32_t active_style = SA_STYLE_FULLKEY;  // ALWAYS FullKey: the game's GetNpadStyleSet answers
// FullKey (1) for id 0 whether or not a real pad is plugged, so the game only reads the FullKey vector.

// Injected tilt: target in degrees (pitch, yaw, roll), 0 duration = hold until told otherwise.
static double inj_target[3];  // (pitch, yaw, roll) in degrees
static double inj_cur[3];     // current ramped angle, same order
static uint64_t inj_until_ns; // 0 = no deadline
static double inj_vel[3];     // last ramp rate, turns/s (1.0 = 360 deg/s)
static bool inj_live;         // the target is a live order's (G/GH): the stick that stands in for the sensor leaves it alone

// Live SK: shake window (wave start fixed so the phase begins at zero, no jump).
static uint64_t shake_until_ns, shake_start_ns;

// Latest SDL readings (sa_pad_feed; the ring advance happens inside the game's per-frame read).
static float pad_gyro[3], pad_accel[3];  // rad/s (SDL frame), m/s^2 (SDL frame)
static bool pad_gyro_ok, pad_accel_ok;
static float pad_accel_g[3];             // measured acceleration in g, nn frame (the state's field)
static bool pad_accel_g_ok;

// Orientation as a quaternion (w, x, y, z), world <- controller. Single-axis convention: pitch about X,
// yaw about Z, roll about Y; composition qz(yaw) * qx(pitch) * qy(roll).
static double q[4] = {1, 0, 0, 0};

void sa_reset(void) {
    ring_count = 0;
    sampling_number = 0;
    inited = false;
    last_ns = 0;
    started_n = 0;
    active_style = SA_STYLE_FULLKEY;
    memset(inj_target, 0, sizeof inj_target);
    memset(inj_cur, 0, sizeof inj_cur);
    inj_until_ns = 0;
    memset(inj_vel, 0, sizeof inj_vel);
    inj_live = false;
    shake_until_ns = shake_start_ns = 0;
    memset(pad_gyro, 0, sizeof pad_gyro);
    memset(pad_accel, 0, sizeof pad_accel);
    pad_gyro_ok = pad_accel_ok = false;
    pad_accel_g_ok = false;
    q[0] = 1; q[1] = q[2] = q[3] = 0;
}

static void sa_on_reset(void);
RT_ON_RESET(sa_on_reset);
static void sa_on_reset(void) { sa_reset(); }

void sa_set_clock(uint64_t (*now_ns)(void)) { clock_ns = now_ns; }

int sa_make_handles(uint32_t style, uint32_t npad_id, uint32_t *out, int n) {
    if (!style || !out || n <= 0) return 0;
    // The controller count: FullKey 1, Handheld 1, JoyDual 2 (two controllers) — the game passes n = 8
    // (the array size) and must NOT get 8 sensors: write only the real ones and return how many.
    int count = style == SA_STYLE_JOYDUAL ? 2 : 1;
    if (count > n) count = n;
    for (int i = 0; i < count; i++)
        out[i] = (style << 24) | ((npad_id & 0xFFu) << 8) | ((uint32_t)(style == SA_STYLE_JOYDUAL) + (uint32_t)i);
    return count;
}

static uint32_t sa_style_of(uint32_t handle) { return handle >> 24; }

static bool sa_started(uint32_t handle) {
    for (int i = 0; i < started_n; i++)
        if (started[i] == handle) return true;
    return false;
}

void sa_start(uint32_t handle) {
    if (!handle || started_n >= SA_COUNT || sa_started(handle)) return;
    started[started_n++] = handle;
}

void sa_stop(uint32_t handle) {
    for (int i = 0; i < started_n; i++)
        if (started[i] == handle) {
            started[i] = started[--started_n];
            return;
        }
}

void sa_set_active_style(uint32_t style) { active_style = style; }

// Style the ring currently answers to (for the [sixaxis] states log in input.c).
uint32_t sa_active_style(void) { return active_style; }

void sa_inject(double pitch_deg, double yaw_deg, double roll_deg, uint64_t duration_ns) {
    inj_target[0] = pitch_deg;
    inj_target[1] = yaw_deg;
    inj_target[2] = roll_deg;
    inj_until_ns = duration_ns ? last_ns + duration_ns : 0;
    inj_live = pitch_deg || yaw_deg || roll_deg;
}

void sa_tilt(double pitch_deg, double yaw_deg, double roll_deg) {
    if (inj_live) return;
    inj_target[0] = pitch_deg;
    inj_target[1] = yaw_deg;
    inj_target[2] = roll_deg;
    inj_until_ns = 0;
}

bool sa_inject_active(void) {
    return inj_target[0] || inj_target[1] || inj_target[2] || inj_cur[0] || inj_cur[1] || inj_cur[2];
}

void sa_pad_feed(const float gyro_sdl[3], const float accel_sdl[3]) {
    if (gyro_sdl) { memcpy(pad_gyro, gyro_sdl, sizeof pad_gyro); pad_gyro_ok = true; }
    else pad_gyro_ok = false;
    if (accel_sdl) { memcpy(pad_accel, accel_sdl, sizeof pad_accel); pad_accel_ok = true; }
    else pad_accel_ok = false;
}

// Live SK <ms>: 6 Hz wave — ±2.5 g in acceleration (X and Z), ±1.5 turns/s in the angular rate (X; the
// orientation oscillates ±15 deg as a consequence). Summed on top of whatever the source produces.
void sa_shake(uint64_t duration_ns) {
    shake_start_ns = last_ns;
    shake_until_ns = last_ns + duration_ns;
}

void sa_orientation(double out[4]) { memcpy(out, q, sizeof q); }

void sa_angles_deg(double *pitch, double *yaw, double *roll) {
    if (pitch) *pitch = inj_cur[0];
    if (yaw) *yaw = inj_cur[1];
    if (roll) *roll = inj_cur[2];
}

// ---- orientation math ----------------------------------------------------------------------

static void quat_mul(double out[4], const double a[4], const double b[4]) {
    double r[4] = {
        a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3],
        a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
        a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1],
        a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0],
    };
    memcpy(out, r, sizeof r);
}

static void quat_norm(double v[4]) {
    double n = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
    if (n > 1e-12)
        for (int i = 0; i < 4; i++) v[i] /= n;
    else { v[0] = 1; v[1] = v[2] = v[3] = 0; }
}

// qz(yaw) * qx(pitch) * qy(roll), degrees.
static void euler_to_quat(double pitch_deg, double yaw_deg, double roll_deg, double out[4]) {
    static const double d2r = 3.14159265358979323846 / 180.0;
    double hp = pitch_deg * d2r / 2, hy = yaw_deg * d2r / 2, hr = roll_deg * d2r / 2;
    double qp[4] = {cos(hp), sin(hp), 0, 0};   // X
    double qy[4] = {cos(hy), 0, 0, sin(hy)};   // Z
    double qr[4] = {cos(hr), 0, sin(hr), 0};   // Y
    quat_mul(out, qy, qp);
    quat_mul(out, out, qr);
    quat_norm(out);
}

// Row i of direction = image of controller axis i in the world = the components of q * e_i * q*.
static void quat_to_direction(const double qq[4], float d[9]) {
    double w = qq[0], x = qq[1], y = qq[2], z = qq[3];
    d[0] = (float)(1 - 2 * (y * y + z * z));
    d[1] = (float)(2 * (x * y + w * z));
    d[2] = (float)(2 * (x * z - w * y));
    d[3] = (float)(2 * (x * y - w * z));
    d[4] = (float)(1 - 2 * (x * x + z * z));
    d[5] = (float)(2 * (y * z + w * x));
    d[6] = (float)(2 * (x * z + w * y));
    d[7] = (float)(2 * (y * z - w * x));
    d[8] = (float)(1 - 2 * (x * x + y * y));
}

// Euler angles back from the direction rows (the inverse of euler_to_quat).
static void direction_to_euler(const float d[9], double *pitch, double *yaw, double *roll) {
    double th = atan2(d[5], sqrt((double)d[2] * d[2] + (double)d[8] * d[8]));
    double ps = atan2(-(double)d[3], d[4]);
    double ph = atan2(-(double)d[2], d[8]);
    *pitch = th * 180.0 / 3.14159265358979323846;
    *yaw = ps * 180.0 / 3.14159265358979323846;
    *roll = ph * 180.0 / 3.14159265358979323846;
}

// ---- sources --------------------------------------------------------------------------------

// One injected ramp step (dt = 5 ms): cur moves toward target at most 1.2 deg per axis.
static void inject_step(void) {
    static const double dt_s = 0.005;
    for (int k = 0; k < 3; k++) {
        double d = inj_target[k] - inj_cur[k];
        if (d > SA_DEG_PER_SAMPLE) d = SA_DEG_PER_SAMPLE;
        else if (d < -SA_DEG_PER_SAMPLE) d = -SA_DEG_PER_SAMPLE;
        inj_cur[k] += d;
        inj_vel[k] = d / dt_s / 360.0;  // 1.0 = 360 deg/s
    }
}

// Real gamepad: integrate the quaternion with the gyro (q = q * exp(w*dt/2), w in the controller frame) and
// pull pitch/roll toward what the accelerometer measures (only when |a| ~ 1 g, i.e. no shake).
static void pad_step(void) {
    static const double dt_s = 0.005, d2r = 3.14159265358979323846 / 180.0;
    // SDL (X right, Y up, Z toward the player) -> nn (X right, Y forward, Z up), rad/s.
    double wx = pad_gyro[0], wy = -pad_gyro[2], wz = pad_gyro[1];
    double ang = sqrt(wx * wx + wy * wy + wz * wz) * dt_s;
    if (ang > 1e-12) {
        double s = sin(ang / 2) / (sqrt(wx * wx + wy * wy + wz * wz));
        double dq[4] = {cos(ang / 2), wx * s, wy * s, wz * s};
        quat_mul(q, q, dq);
        quat_norm(q);
    }
    // Accelerometer: the same axis map, sign changed (proper acceleration -> gravity) and / 9.80665 -> g.
    if (pad_accel_ok) {
        float a[3] = {-pad_accel[0] / 9.80665f, pad_accel[2] / 9.80665f, -pad_accel[1] / 9.80665f};
        memcpy(pad_accel_g, a, sizeof pad_accel_g);  // the state reports the MEASUREMENT (shakes: GodHand_*_Shake)
        pad_accel_g_ok = true;
        double mag = sqrt((double)a[0] * a[0] + (double)a[1] * a[1] + (double)a[2] * a[2]);
        if (mag > 0.9 && mag < 1.1) {
            float d[9];
            quat_to_direction(q, d);
            double pitch, yaw, roll;
            direction_to_euler(d, &pitch, &yaw, &roll);
            double pitch_meas = atan2(-(double)a[1], sqrt((double)a[0] * a[0] + (double)a[2] * a[2])) / d2r;
            double roll_meas = atan2((double)a[0], -(double)a[2]) / d2r;
            pitch += SA_FILTER_ALPHA * (pitch_meas - pitch);
            roll += SA_FILTER_ALPHA * (roll_meas - roll);
            euler_to_quat(pitch, yaw, roll, q);
        }
    }
    inj_cur[0] = inj_cur[1] = inj_cur[2] = 0;  // the injected tilt readout follows the pad
    // push_sample reads inj_vel as (pitch, yaw, roll): nn (X, Z, Y) — with the real pad, roll (Y nn)
    // and yaw (Z nn) arrived swapped and the game turned them the wrong way (fix 25-C).
    inj_vel[0] = wx / (2 * 3.14159265358979323846);  // 1.0 = 360 deg/s
    inj_vel[1] = wz / (2 * 3.14159265358979323846);
    inj_vel[2] = wy / (2 * 3.14159265358979323846);
}

static void push_sample(void) {
    if (sa_inject_active()) {
        inject_step();
        euler_to_quat(inj_cur[0], inj_cur[1], inj_cur[2], q);
    } else if (pad_gyro_ok) {
        pad_step();
    } else {
        inj_vel[0] = inj_vel[1] = inj_vel[2] = 0;
        inj_cur[0] = inj_cur[1] = inj_cur[2] = 0;
        euler_to_quat(0, 0, 0, q);  // rest: flat, identity
    }
    if (!pad_gyro_ok) pad_accel_g_ok = false;  // the measured accel only exists with the pad source

    // SK shake: accel wave in X/Z, angular rate in X, and its integral as a pitch offset (0..28.6 deg
    // swinging ±14.3 ≈ ±15 deg) applied to the orientation.
    double shake_ax = 0, shake_az = 0, shake_wx = 0, shake_pitch_deg = 0;
    if (shake_until_ns && last_ns < shake_until_ns) {
        double t_s = (double)(last_ns - shake_start_ns) * 1e-9;
        double w = 2 * 3.14159265358979323846 * 6.0;               // 6 Hz
        double s = sin(w * t_s);
        shake_ax = 2.5 * s;                                        // g
        shake_az = 2.5 * s;                                        // g
        shake_wx = 1.5 * s;                                        // turns/s
        shake_pitch_deg = (1.5 / w) * (1 - cos(w * t_s)) * 360.0;  // the rate's integral
    }
    if (shake_pitch_deg) {  // extra world-frame pitch: q <- qx(shake) * q
        double dq[4];
        euler_to_quat(shake_pitch_deg, 0, 0, dq);
        quat_mul(q, dq, q);
        quat_norm(q);
    }

    SaState *s = &ring[ring_count % SA_COUNT];
    float d[9];
    quat_to_direction(q, d);
    s->delta_time_ns = (int64_t)SA_INTERVAL_NS;
    s->sampling_number = ++sampling_number;
    for (int i = 0; i < 3; i++) s->acceleration[i] = -d[3 * i + 2];  // gravity from the orientation, g
    if (pad_accel_g_ok) memcpy(s->acceleration, pad_accel_g, sizeof s->acceleration);  // MEASURED (pad)
    s->acceleration[0] = (float)(s->acceleration[0] + shake_ax);
    s->acceleration[2] = (float)(s->acceleration[2] + shake_az);
    // nn axis rates (turns/s): X = pitch, Y = roll, Z = yaw — inj_vel runs (pitch, yaw, roll), so 1<->2.
    s->angular_velocity[0] = (float)(inj_vel[0] + shake_wx);
    s->angular_velocity[1] = (float)inj_vel[2];
    s->angular_velocity[2] = (float)inj_vel[1];
    // Accumulated angle per nn axis (1.0 = 360 deg): X = pitch, Y = roll, Z = yaw.
    s->angle[0] = (float)(inj_cur[0] / 360.0);
    s->angle[1] = (float)(inj_cur[2] / 360.0);
    s->angle[2] = (float)(inj_cur[1] / 360.0);
    memcpy(s->direction, d, sizeof s->direction);
    s->attributes = 1;  // IsConnected always set: with it clear the game ignores the sensor completely
    s->reserved = 0;
    ring_count++;
}

// Advance the ring up to "now" (at most SA_MAX_CATCHUP samples; anything older is dropped).
static void sa_advance(void) {
    if (!clock_ns) return;
    if (!inited) { last_ns = clock_ns(); inited = true; return; }
    uint64_t now = clock_ns();
    if (now <= last_ns) return;
    uint64_t missing = (now - last_ns) / (uint64_t)SA_INTERVAL_NS;
    for (uint64_t i = 0; i < missing && i < SA_MAX_CATCHUP; i++) {
        last_ns += SA_INTERVAL_NS;
        if (inj_until_ns && last_ns >= inj_until_ns) {  // a timed G released itself (with its ramp back)
            inj_until_ns = 0;
            inj_live = false;
            inj_target[0] = inj_target[1] = inj_target[2] = 0;
        }
        push_sample();
    }
    last_ns = now;  // anything beyond the catch-up cap is dropped, not queued
}

static const char *sa_style_name(uint32_t handle) {
    switch (sa_style_of(handle)) {
    case SA_STYLE_FULLKEY: return "FullKey";
    case SA_STYLE_HANDHELD: return "Handheld";
    case SA_STYLE_JOYDUAL: return "JoyDual";
    default: return "?";
    }
}

static void sa_log(uint32_t handle) {
    static uint64_t last_log;
    uint64_t now = clock_ns ? clock_ns() : 0;
    if (now - last_log < 1000000000ull) return;
    if (!ring_count) return;
    last_log = now;
    const SaState *s = &ring[(ring_count - 1) % SA_COUNT];
    double pitch, yaw, roll;
    direction_to_euler(s->direction, &pitch, &yaw, &roll);
    LOG("[sixaxis] style %s pitch %.1f yaw %.1f roll %.1f accel (%.2f, %.2f, %.2f) g sampling %lld connected %d\n",
        sa_style_name(handle), pitch, yaw, roll, s->acceleration[0], s->acceleration[1], s->acceleration[2],
        (long long)s->sampling_number, s->attributes & 1);
}

int sa_get_states(void *out_, int count, uint32_t handle) {
    SaState *out = out_;
    if (!out || count <= 0 || !handle || !sa_started(handle) || sa_style_of(handle) != active_style)
        return 0;
    sa_advance();
    if (count > SA_COUNT) count = SA_COUNT;
    if (count > (int)ring_count) count = (int)ring_count;
    for (int i = 0; i < count; i++)
        out[i] = ring[(ring_count - 1 - (uint64_t)i) % SA_COUNT];  // the NEWEST at index 0
    sa_log(handle);
    return count;
}
