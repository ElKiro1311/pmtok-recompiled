// nn::hid six-axis sensor: the layout and behaviour the game expects (reverse-engineered from main).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The game allocates, per sensor, a 0x610-byte object { u32 handle; states[16]; u32 contador } and every frame
// reads states with GetSixAxisSensorStates(states, 16, handle): the state is 0x60 bytes, never 0x70 (a 0x70
// stride over a 0x600-byte buffer corrupted the game's heap after any gap > 70 ms).
#define SA_COUNT 16                   // samples the game's object holds (and we return, max)
#define SA_INTERVAL_NS 5000000ull     // 200 Hz
#define SA_MAX_CATCHUP 400            // samples generated per call after a gap (2 s), the rest is dropped

// nn::hid SixAxisSensorState
typedef struct {
    int64_t delta_time_ns;     // +0x00: 5,000,000
    int64_t sampling_number;   // +0x08
    float acceleration[3];     // +0x10: g, controller frame (rest: (0, 0, -1))
    float angular_velocity[3]; // +0x1C: 1.0 = 360 deg/s, per nn axis X/Y/Z
    float angle[3];            // +0x28: accumulated angle, 1.0 = 360 deg, per nn axis X/Y/Z
    float direction[9];        // +0x34: row i = image of controller axis i in the world (SDK GetQuaternion
                               //        recovers q from these rows: z*w=(m01-m10)/4, y*w=(m20-m02)/4, x*w=(m12-m21)/4)
    uint32_t attributes;       // +0x58: bit 0 IsConnected (always 1: with it clear the game ignores the sensor)
    uint32_t reserved;         // +0x5C
} SaState;
_Static_assert(sizeof(SaState) == 0x60, "nn::hid SixAxisSensorState must be 0x60 bytes");
_Static_assert(offsetof(SaState, sampling_number) == 0x08, "nn::hid SixAxisSensorState layout");
_Static_assert(offsetof(SaState, acceleration) == 0x10, "nn::hid SixAxisSensorState layout");
_Static_assert(offsetof(SaState, angular_velocity) == 0x1C, "nn::hid SixAxisSensorState layout");
_Static_assert(offsetof(SaState, angle) == 0x28, "nn::hid SixAxisSensorState layout");
_Static_assert(offsetof(SaState, direction) == 0x34, "nn::hid SixAxisSensorState layout");
_Static_assert(offsetof(SaState, attributes) == 0x58, "nn::hid SixAxisSensorState layout");

// NpadStyleTag bits the game asks handles for (x3 of GetSixAxisSensorHandles: style 1 / 2 / 4).
enum { SA_STYLE_FULLKEY = 1, SA_STYLE_HANDHELD = 2, SA_STYLE_JOYDUAL = 4 };

// (Re)start from scratch: flat orientation, empty ring, no inject, nothing started.
void sa_reset(void);

// GetSixAxisSensorHandles: opaque handles, distinct per (style, id, index). Writes at most 1 handle for
// FullKey, 1 for Handheld and 2 for JoyDual (the controller count), even if the game passes a bigger array
// (it passes n = 8), and RETURNS how many it wrote (0 = nothing).
int sa_make_handles(uint32_t style, uint32_t npad_id, uint32_t *out, int n);
void sa_start(uint32_t handle);   // StartSixAxisSensor
void sa_stop(uint32_t handle);    // StopSixAxisSensor
// Which style is the real sensor right now. The game's GetNpadStyleSet answers FullKey (1) for id 0 always,
// so the game only reads the FullKey vector: the default (and input.c's setting) is FullKey ALWAYS — with or
// without a real gamepad. The other styles answer 0 samples.
void sa_set_active_style(uint32_t style);
// Style the ring currently answers to (for the [sixaxis] states log in input.c).
uint32_t sa_active_style(void);

// Injected tilt (live G/GH), degrees: pitch = turn about X, yaw about Z, roll about Y. duration_ns 0 keeps it
// until the next G/GH; a deadline turns the target back to 0 (with the same ramp). G wins over everything.
void sa_inject(double pitch_deg, double yaw_deg, double roll_deg, uint64_t duration_ns);
bool sa_inject_active(void);
// The tilt of what stands in for the sensor (the right stick, gyro = stick), on every read; 0 0 0 = back to rest. Same ramp;
// a live G/GH in force wins.
void sa_tilt(double pitch_deg, double yaw_deg, double roll_deg);

// Live SK <ms>: shake the controller for this long — a 6 Hz wave adds ±2.5 g to acceleration in X and Z and
// ±1.5 turns/s to the angular rate in X (the orientation oscillates ±15 deg as a result). Non-blocking: it
// switches itself off when the time is up.
void sa_shake(uint64_t duration_ns);

// Latest real-sensor readings (SDL frame, called by input.c before each read). gyro rad/s, accel m/s^2, either
// may be NULL when the sensor is missing. Between calls they feed every generated sample.
void sa_pad_feed(const float gyro_sdl[3], const float accel_sdl[3]);

// GetSixAxisSensorStates: advances the ring at 200 Hz (5 ms per sample, at most SA_MAX_CATCHUP) and copies
// min(count, 16) samples with the NEWEST at index 0. Non-consuming: every call sees the 16 latest.
int sa_get_states(void *out, int count, uint32_t handle);

// Clock override (tests); default ticks from the first read. Receives nanoseconds.
void sa_set_clock(uint64_t (*now_ns)(void));

// Current orientation (w, x, y, z) and injected tilt in degrees (pitch, yaw, roll) — the log and the tests.
void sa_orientation(double q[4]);
void sa_angles_deg(double *pitch, double *yaw, double *roll);
