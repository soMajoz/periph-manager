#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The `.pmfw` payload is intentionally identical to the desktop decoder.
// It contains precomputed vectors, so this runtime never parses Lua or
// recalculates recoil formulas.
bool profile_runtime_load_file(const char *path);
void profile_runtime_unload();
// Restore default runtime options without unloading the prepared package.
void profile_runtime_reset_configuration();

// NVS hot-parameter notifications from the state protocol.
void profile_runtime_apply_parameter(const char *key, const char *value);

// Called for each physical mouse report before it is emitted to the RP2040.
void profile_runtime_on_mouse_report(uint8_t buttons, int8_t wheel);
// Keyboard controls are forwarded by the desktop because the ESP32 host
// intentionally consumes the physical mouse only. `bind` uses the same
// labels as the UI (for example "Left Ctrl" or "NumPad 1").
void profile_runtime_on_keyboard_binding(const char *bind, bool pressed);

// Produces at most one due prepared vector.  The caller merges it into the
// next physical report, or emits it alone when the mouse is stationary.
bool profile_runtime_take_due(int64_t now_us, int16_t *x, int16_t *y);
// Returns the HID button state that should be emitted to the RP2040. For a
// configured semi-automatic profile this produces real left-button edges;
// otherwise it mirrors the physical mouse state.
bool profile_runtime_take_output_buttons(int64_t now_us, uint8_t *buttons);

bool profile_runtime_loaded();
const char *profile_runtime_active_profile();
// Runtime status is queried by the desktop after reconnecting.  This avoids
// displaying the inverse pause state when a mouse bind was used offline.
bool profile_runtime_macro_enabled();
bool profile_runtime_is_streaming();
bool profile_runtime_keyboard_crouch();
bool profile_runtime_keyboard_ads();
bool profile_runtime_is_crouching();
bool profile_runtime_take_macro_enabled_change(bool *enabled);
bool profile_runtime_take_active_profile_change(char *output, size_t output_size);

// In-memory execution telemetry. These counters are read by the PM1 runtime
// status command and never participate in motion decisions.
uint32_t profile_runtime_kinematic_last_us();
uint32_t profile_runtime_kinematic_max_us();
uint32_t profile_runtime_kinematic_late_ticks();
uint32_t profile_runtime_kinematic_total_ticks();
uint32_t profile_runtime_randomization_prepare_last_us();
uint32_t profile_runtime_randomization_prepare_max_us();

struct ProfileRuntimeKinematicBenchmark {
    uint32_t iterations;
    uint32_t total_us;
    uint32_t max_us;
    uint32_t over_budget;
    uint32_t prepare_us;
    float checksum;
};

// Runs the same trajectory function used by autonomous execution without
// emitting any HID movement. This is a diagnostic command for measuring the
// ESP32-S3 calculation budget on the actual target CPU.
ProfileRuntimeKinematicBenchmark profile_runtime_run_kinematic_benchmark(uint32_t iterations);
