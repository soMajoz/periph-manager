#include "profile_runtime.hpp"

#include <atomic>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

namespace {

constexpr const char *TAG = "profile_runtime";
constexpr uint8_t PROFILE_MAGIC[] = {'P', 'M', 'F', 'W'};
constexpr uint16_t PROFILE_VERSION = 2;
constexpr size_t HEADER_BYTES = 16;
constexpr size_t PROFILE_HEADER_BYTES = 20;
constexpr size_t POINT_BYTES = 8;
constexpr size_t MAX_PROFILES = 64;
constexpr size_t MAX_NAME_BYTES = 48;
constexpr size_t MAX_BIND_BYTES = 48;
constexpr size_t MAX_PATTERN_POINTS_PER_PROFILE = 512;
constexpr size_t MAX_TOTAL_PATTERN_POINTS = 4096;
constexpr size_t MAX_SHOTS = 512;
constexpr size_t TRACE_SHOT_CAPACITY = 128;
// PMFW's semi-auto timing waits 20 ms after the click event before applying
// that shot's recoil table. Keep the same phase when clicks are generated as
// HID reports by the controller.
constexpr int64_t SEMI_AUTO_CLICK_TO_RECOIL_US = 20000;
constexpr float RANDOM_RADIUS_BASE_UNITS = 0.75f;
constexpr float RANDOM_RADIUS_PER_STRENGTH_UNITS = 0.75f;
constexpr float WIND_MOUSE_BASE_UNITS = 0.35f;
constexpr float WIND_MOUSE_PER_STRENGTH_UNITS = 0.35f;
constexpr float WIND_MOUSE_ARC_GAIN = 2.0f;
constexpr float SEMI_AUTO_ENDPOINT_SCALE = 0.40f;
constexpr float SEMI_AUTO_ENDPOINT_X_SCALE = 0.25f;
constexpr float SEMI_AUTO_WIND_SCALE = 0.90f;
constexpr float SEMI_AUTO_WIND_X_SCALE = 0.80f;
constexpr uint8_t BURST_SHOTS_PER_QUEUE = 3;
constexpr int64_t BURST_MIN_QUEUE_DELAY_US = 50000;
// The canonical Burst fire-rate modifier is 0.70.  Starting the queue
// cooldown at its inverse restores one vanilla repeat period; every weapon
// can override it through w_<profile>_burst_delay.
constexpr float DEFAULT_BURST_DELAY_MULTIPLIER = 1.43f;

constexpr uint16_t CAP_HOLOSIGHT = 1u << 0;
constexpr uint16_t CAP_SIMPLE_SIGHT = 1u << 1;
constexpr uint16_t CAP_SMALL_SCOPE = 1u << 2;
constexpr uint16_t CAP_X8_SCOPE = 1u << 3;
constexpr uint16_t CAP_X16_SCOPE = 1u << 4;
constexpr uint16_t CAP_HANDMADE_SIGHT = 1u << 5;
constexpr uint16_t CAP_MUZZLE_BRAKE = 1u << 6;
constexpr uint16_t CAP_MUZZLE_BOOST = 1u << 7;
constexpr uint16_t CAP_SILENCER = 1u << 8;
constexpr uint16_t CAP_BURST_MODULE = 1u << 9;
constexpr uint16_t CAP_GAS_COMPRESSION = 1u << 10;
constexpr uint16_t CAP_EXTENDED_MAGS = 1u << 11;

enum Stance : uint8_t { Crouch = 0, Stand = 1, HipFire = 2 };
enum Sight : uint8_t { SightNone, Holo, Simple, Small, X8, X16, Handmade };
enum Muzzle : uint8_t { MuzzleNone, Brake, Boost, Silencer };

#include "generated_recoil_calibration.hpp"

struct RawPoint {
    float x;
    float y;
};

struct RandomizedEndpointOffset {
    float x;
    float y;
    float wind_x;
    float wind_y;
};

struct ProfileOptions {
    Sight sight = SightNone;
    Muzzle muzzle = MuzzleNone;
    bool burst = false;
    bool gas = false;
    bool extended_mags = false;
    bool auto_clicker = false;
    float hipfire_multiplier = 1.0f;
    float burst_delay_multiplier = DEFAULT_BURST_DELAY_MULTIPLIER;
};

struct ProfileDefinition {
    char id[MAX_NAME_BYTES + 1] = {};
    char label[MAX_NAME_BYTES + 1] = {};
    bool semi_auto = false;
    uint16_t capabilities = 0;
    uint16_t first_point = 0;
    uint16_t pattern_count = 0;
    uint16_t shots = 0;
    float shot_period_ms = 0;
    float attack_ms = 0;
    uint8_t activation_button = 0;
    char activation_bind[MAX_BIND_BYTES + 1] = {};
    ProfileOptions options;
};

struct RuntimeSettings {
    float sensitivity = 0.7f;
    float ads_sensitivity = 0.7f;
    float fov = 90.0f;
    bool humanizer_enabled = false;
    float humanizer_strength = 1.0f;
    float stand_timing_percent = 100.0f;
    float crouch_timing_percent = 100.0f;
    bool ads_only = true;
    uint8_t ads_button = 2;
    bool crouch_enabled = true;
    uint8_t crouch_button = 0;
    bool hipfire_enabled = false;
    uint8_t cycle_button = 0;
    uint8_t pause_button = 0;
    char crouch_bind[MAX_BIND_BYTES + 1] = "Left Ctrl";
    char ads_bind[MAX_BIND_BYTES + 1] = "Mouse Right";
    char cycle_bind[MAX_BIND_BYTES + 1] = "Left Alt";
    char pause_bind[MAX_BIND_BYTES + 1] = "Unbound";
    bool keyboard_crouch = false;
    bool keyboard_ads = false;
    bool keyboard_cycle = false;
    bool keyboard_pause = false;
    bool enabled = true;
};

ProfileDefinition profiles[MAX_PROFILES];
RawPoint pattern_points[MAX_TOTAL_PATTERN_POINTS];
size_t profile_count = 0;
size_t point_count = 0;
static int profile_order_map[MAX_PROFILES];
static size_t profile_order_count = 0;
// The PM1 command task can switch profiles while the mouse task is producing
// movement.  A plain int here allowed the mouse task to keep observing the
// old index even after `T` reported the new one.
std::atomic<int> active_profile{-1};
// Incremented on every profile selection.  The command task and the mouse
// timing task run independently; a generation check prevents a shot that was
// prepared for the previous profile from being emitted after a switch.
std::atomic<uint32_t> profile_generation{0};
// Profile options are updated by the PM1 command task while the mouse task
// consumes them at HID cadence.  Publish a coherent snapshot instead of
// letting the execution task race a live ProfileDefinition.
portMUX_TYPE profile_runtime_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> sequence_reset_requested{false};
RuntimeSettings settings;
uint8_t current_buttons = 0;
uint8_t previous_buttons = 0;
bool macro_enabled_changed = false;
bool active_profile_changed = false;

bool sequence_started = false;
bool sequence_finished = false;
bool shot_active = false;
bool waiting_between_shots = false;
uint16_t bullet_index = 0;
uint16_t smoothing_tick = 0;
uint16_t smoothing_ticks_total = 0;
std::atomic<uint32_t> kinematic_last_us{0};
std::atomic<uint32_t> kinematic_max_us{0};
std::atomic<uint32_t> kinematic_late_ticks{0};
std::atomic<uint32_t> kinematic_total_ticks{0};
std::atomic<uint32_t> randomization_prepare_last_us{0};
std::atomic<uint32_t> randomization_prepare_max_us{0};
int32_t target_x = 0;
int32_t target_y = 0;
int32_t base_target_x = 0;
int32_t base_target_y = 0;
int32_t sent_x = 0;
int32_t sent_y = 0;
int32_t segment_start_x = 0;
int32_t segment_start_y = 0;
float segment_start_velocity_x = 0.0f;
float segment_start_velocity_y = 0.0f;
float segment_wind_x = 0.0f;
float segment_wind_y = 0.0f;
float previous_delta_x = 0.0f;
float previous_delta_y = 0.0f;
float residual_x = 0;
float residual_y = 0;
RandomizedEndpointOffset randomized_endpoint_offsets[MAX_SHOTS] = {};
RandomizedEndpointOffset randomization_benchmark_offsets[MAX_SHOTS] = {};
uint16_t randomized_endpoint_count = 0;
uint32_t spray_sequence = 0;
int64_t next_due_us = 0;
int64_t shot_deadline_us = 0;
bool synthetic_left_pressed = false;
bool synthetic_clicker_active = false;
// Once the magazine is exhausted, the human-like clicker emits a small
// random dry-fire tail.  It is deliberately separate from the recoil state:
// these presses must never advance or move the compensation trajectory.
uint8_t synthetic_post_capacity_clicks_remaining = 0;
bool synthetic_clicker_suppressed_until_release = false;
int64_t synthetic_click_release_us = 0;
int64_t synthetic_click_next_us = 0;
int64_t synthetic_click_hold_us = 0;
int64_t synthetic_click_period_us = 0;
// One synthetic press represents one complete Burst Module queue. The next
// press is generated only after the queue cooldown has elapsed.
int64_t synthetic_burst_queue_delay_us = 0;
int64_t synthetic_burst_last_press_us = 0;
int64_t synthetic_burst_boundary_us = 0;
// Once the third shot's final movement report has been emitted, freeze the
// recoil trajectory until the next synthetic Burst press actually begins.
// This prevents the next table point from being applied in the queue cooldown.
bool burst_motion_blocked = false;
uint16_t pending_semi_shots = 0;
uint32_t synthetic_click_sequence = 0;
uint32_t synthetic_click_rng_state = 0;
bool trace_enabled = false;
bool trace_capture_active = false;
ProfileRuntimeTraceShot trace_shots[TRACE_SHOT_CAPACITY] = {};
size_t trace_shot_start = 0;
size_t trace_shot_count = 0;
uint32_t trace_shot_dropped = 0;
uint32_t trace_output_count = 0;
uint32_t trace_output_transport_failures = 0;
uint32_t trace_physical_count = 0;
int64_t trace_output_sum_x = 0;
int64_t trace_output_sum_y = 0;
int64_t trace_physical_sum_x = 0;
int64_t trace_physical_sum_y = 0;
int16_t trace_last_output_x = 0;
int16_t trace_last_output_y = 0;

uint16_t read_u16(const uint8_t *bytes) {
    return static_cast<uint16_t>(bytes[0]) | (static_cast<uint16_t>(bytes[1]) << 8);
}

uint32_t read_u32(const uint8_t *bytes) {
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8)
        | (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

float read_f32(const uint8_t *bytes) {
    uint32_t raw = read_u32(bytes);
    float value = 0;
    memcpy(&value, &raw, sizeof(value));
    return value;
}

uint32_t crc32_update(uint32_t crc, uint8_t value) {
    crc ^= value;
    for (uint8_t index = 0; index < 8; ++index) {
        crc = (crc & 1u) ? (crc >> 1u) ^ 0xEDB88320u : crc >> 1u;
    }
    return crc;
}

bool read_exact(FILE *file, uint8_t *output, size_t length) {
    return fread(output, 1, length, file) == length;
}

int profile_index(const char *id) {
    if (id == nullptr) return -1;
    for (size_t index = 0; index < profile_count; ++index) {
        if (strcasecmp(profiles[index].id, id) == 0) return static_cast<int>(index);
    }
    return -1;
}

uint8_t mouse_button_from_label(const char *value) {
    if (value == nullptr) return 0;
    if (strcasecmp(value, "Mouse Left") == 0) return 1;
    if (strcasecmp(value, "Mouse Right") == 0) return 2;
    if (strcasecmp(value, "Mouse Middle") == 0) return 3;
    unsigned parsed = 0;
    if (sscanf(value, "Mouse %u", &parsed) == 1 && parsed >= 1 && parsed <= 8) {
        return static_cast<uint8_t>(parsed);
    }
    return 0;
}

bool parse_bool(const char *value, bool fallback) {
    if (value == nullptr) return fallback;
    if (strcmp(value, "1") == 0) return true;
    if (strcmp(value, "0") == 0) return false;
    return fallback;
}

float parse_float(const char *value, float fallback) {
    if (value == nullptr) return fallback;
    char *end = nullptr;
    const float parsed = strtof(value, &end);
    return end != value && isfinite(parsed) && parsed > 0.0f ? parsed : fallback;
}

int32_t round_kinematic(float value);

float lua_mod_one(float value) {
    // Lua's positive-divisor modulo is always in [0, 1), unlike a signed C
    // remainder for negative recoil values.
    return value - floorf(value);
}

void sara_quantize(float scaled_x, float scaled_y,
                   float *overflow_x, float *overflow_y,
                   int32_t *delta_x, int32_t *delta_y) {
    if (overflow_x == nullptr || overflow_y == nullptr ||
        delta_x == nullptr || delta_y == nullptr) return;

    const float rounded_x = static_cast<float>(round_kinematic(scaled_x));
    *overflow_x = rounded_x - scaled_x + *overflow_x;
    if (*overflow_x > 1.0f) {
        *overflow_x -= 1.0f;
        *delta_x = round_kinematic(scaled_x) + 1;
    } else {
        *delta_x = round_kinematic(scaled_x);
    }

    *overflow_y = lua_mod_one(scaled_y) + *overflow_y;
    if (*overflow_y > 1.0f) {
        *overflow_y -= 1.0f;
        *delta_y = round_kinematic(scaled_y) + 1;
    } else {
        *delta_y = round_kinematic(scaled_y);
    }
}


int32_t round_kinematic(float value) {
    return value >= 0.0f ? static_cast<int32_t>(floorf(value + 0.5f))
                         : static_cast<int32_t>(ceilf(value - 0.5f));
}

float smootherstep(float progress) {
    const float u = fminf(1.0f, fmaxf(0.0f, progress));
    return u * u * u * (u * (u * 6.0f - 15.0f) + 10.0f);
}

uint32_t xorshift32(uint32_t *state) {
    uint32_t word = state != nullptr && *state != 0U
        ? *state : 0x6D2B79F5U;
    word ^= word << 13U;
    word ^= word >> 17U;
    word ^= word << 5U;
    if (state != nullptr) *state = word;
    return word;
}

uint32_t random_click_range_ms(uint32_t minimum, uint32_t maximum) {
    if (maximum <= minimum) return minimum;
    const uint32_t span = maximum - minimum + 1U;
    return minimum + xorshift32(&synthetic_click_rng_state) % span;
}

int64_t randomized_click_period_us(int64_t base_period_us) {
    // Never press before the weapon's repeat delay has elapsed.  A 90% lower
    // bound produced valid HID edges that Rust discarded during its fire
    // cooldown, making one missing shot look like the clicker had stalled.
    // The small positive-only variation stays human-like without needing a
    // second synchronization mechanism between clicks and the recoil table.
    const int64_t percent = static_cast<int64_t>(random_click_range_ms(102, 112));
    const int64_t period_us = base_period_us * percent / 100;
    return period_us > 5000 ? period_us : 5000;
}

int64_t randomized_burst_queue_delay_us(int64_t shot_period_us,
                                        float burst_delay_multiplier) {
    // Burst Module needs one adjusted shot interval between queues. Keep a
    // small positive jitter so the synthetic edges are not perfectly periodic.
    const int64_t percent = static_cast<int64_t>(random_click_range_ms(102, 115));
    const float bounded_multiplier = fminf(10.0f, fmaxf(0.5f, burst_delay_multiplier));
    const int64_t delay_us = static_cast<int64_t>(
        static_cast<double>(shot_period_us) * bounded_multiplier * percent / 100.0);
    return delay_us > BURST_MIN_QUEUE_DELAY_US ? delay_us : BURST_MIN_QUEUE_DELAY_US;
}

float signed_unit(uint16_t raw) {
    return static_cast<float>(raw) / 32767.5f - 1.0f;
}

float endpoint_randomization_radius(float strength, uint16_t shot,
                                    uint16_t shots) {
    const float bounded_strength = fminf(2.0f, fmaxf(0.1f, strength));
    const float max_radius = RANDOM_RADIUS_BASE_UNITS +
        RANDOM_RADIUS_PER_STRENGTH_UNITS * bounded_strength;
    const float progress = shots <= 1U ? 0.0f :
        static_cast<float>(shot < shots ? shot : shots - 1U) /
        static_cast<float>(shots - 1U);
    return max_radius * (0.15f + 0.85f * smootherstep(progress));
}

void generate_endpoint_offsets(RandomizedEndpointOffset *output,
                               uint16_t shots, float strength,
                               uint32_t seed, bool semi_auto) {
    if (output == nullptr) return;
    uint32_t sequence = seed;
    float impulse_x = 0.0f;
    float impulse_y = 0.0f;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
    float wind_x = 0.0f;
    float wind_y = 0.0f;
    const float bounded_strength = fminf(2.0f, fmaxf(0.1f, strength));
    const float wind_limit = WIND_MOUSE_BASE_UNITS +
        WIND_MOUSE_PER_STRENGTH_UNITS * bounded_strength;
    for (uint16_t shot = 0; shot < shots; ++shot) {
        float unit_x = 1.0f;
        float unit_y = 0.0f;
        for (uint8_t attempt = 0; attempt < 32U; ++attempt) {
            const uint32_t word = xorshift32(&sequence);
            const float candidate_x = signed_unit(static_cast<uint16_t>(word));
            const float candidate_y = signed_unit(static_cast<uint16_t>(word >> 16U));
            const float squared = candidate_x * candidate_x +
                                  candidate_y * candidate_y;
            if (squared > 0.000001f && squared <= 1.0f) {
                unit_x = candidate_x;
                unit_y = candidate_y;
                break;
            }
        }
        const float radius = endpoint_randomization_radius(
            strength, shot, shots);
        impulse_x = impulse_x * 0.62f + unit_x * radius * 0.28f;
        impulse_y = impulse_y * 0.62f + unit_y * radius * 0.28f;
        offset_x = offset_x * 0.88f + impulse_x;
        offset_y = offset_y * 0.88f + impulse_y;
        const float offset_length = sqrtf(offset_x * offset_x + offset_y * offset_y);
        if (offset_length > radius && offset_length > 0.000001f) {
            const float scale = radius / offset_length;
            offset_x *= scale;
            offset_y *= scale;
        }
        // Classic WindMouse recurrence, precomputed outside the 1 ms hot path.
        wind_x = wind_x / sqrtf(3.0f) + unit_x * wind_limit / sqrtf(5.0f);
        wind_y = wind_y / sqrtf(3.0f) + unit_y * wind_limit / sqrtf(5.0f);
        const float wind_length = sqrtf(wind_x * wind_x + wind_y * wind_y);
        if (wind_length > wind_limit && wind_length > 0.000001f) {
            const float scale = wind_limit / wind_length;
            wind_x *= scale;
            wind_y *= scale;
        }
        const float endpoint_scale = semi_auto ? SEMI_AUTO_ENDPOINT_SCALE : 1.0f;
        const float endpoint_x_scale = semi_auto ? SEMI_AUTO_ENDPOINT_X_SCALE : 1.0f;
        const float wind_scale = semi_auto ? SEMI_AUTO_WIND_SCALE : 1.0f;
        const float wind_x_scale = semi_auto ? SEMI_AUTO_WIND_X_SCALE : 1.0f;
        output[shot] = {
            shot == 0U ? 0.0f : offset_x * endpoint_scale * endpoint_x_scale,
            shot == 0U ? 0.0f : offset_y * endpoint_scale,
            wind_x * wind_scale * wind_x_scale,
            wind_y * wind_scale,
        };
    }
}

void precompute_endpoint_offsets(uint16_t shots, float strength,
                                 uint32_t seed, bool enabled, bool semi_auto) {
    randomized_endpoint_count = enabled ? shots : 0U;
    if (enabled) {
        generate_endpoint_offsets(randomized_endpoint_offsets, shots,
                                  strength, seed, semi_auto);
    }
}

struct KinematicPosition {
    float x;
    float y;
};

KinematicPosition wind_mouse_segment_position(float start_x, float start_y,
                                              float end_x, float end_y,
                                              float start_velocity_x, float start_velocity_y,
                                              float end_velocity_x, float end_velocity_y,
                                              float wind_x, float wind_y,
                                              float progress, bool enabled) {
    // Rust owns this continuous, spray-wide WindMouse path. Adjacent
    // segments share their wind-adjusted boundary velocity.
    // Apex does not enter profile_runtime; it has a separate state machine.
    const float u = fminf(1.0f, fmaxf(0.0f, progress));
    if (u <= 0.0f) return {start_x, start_y};
    if (u >= 1.0f) return {end_x, end_y};
    if (!enabled) {
        return {start_x + (end_x - start_x) * u, start_y + (end_y - start_y) * u};
    }
    const float u2 = u * u;
    const float u3 = u2 * u;
    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    const float h10 = u3 - 2.0f * u2 + u;
    const float h01 = -2.0f * u3 + 3.0f * u2;
    const float h11 = u3 - u2;
    const float base_x = h00 * start_x + h10 * start_velocity_x + h01 * end_x + h11 * end_velocity_x;
    const float base_y = h00 * start_y + h10 * start_velocity_y + h01 * end_y + h11 * end_velocity_y;
    const float returning_arc = 16.0f * u2 * (1.0f - u) * (1.0f - u);
    return {
        base_x + wind_x * WIND_MOUSE_ARC_GAIN * returning_arc,
        base_y + wind_y * WIND_MOUSE_ARC_GAIN * returning_arc,
    };
}

bool is_pressed(uint8_t button) {
    return button != 0 && (current_buttons & (1u << (button - 1u))) != 0;
}

bool bind_matches(const char *received, const char *configured) {
    if (received == nullptr || configured == nullptr) return false;
    if (strcasecmp(received, configured) == 0) return true;
    // Keep aliases from older saved profiles interchangeable with canonical
    // controller-side USB HID labels.
    auto is_left_ctrl = [](const char *value) {
        return strcasecmp(value, "Left Ctrl") == 0 ||
               strcasecmp(value, "Left Control") == 0 ||
               strcasecmp(value, "LCtrl") == 0;
    };
    auto is_right_ctrl = [](const char *value) {
        return strcasecmp(value, "Right Ctrl") == 0 ||
               strcasecmp(value, "Right Control") == 0 ||
               strcasecmp(value, "RCtrl") == 0;
    };
    auto is_left_alt = [](const char *value) {
        return strcasecmp(value, "Left Alt") == 0 ||
               strcasecmp(value, "LAlt") == 0;
    };
    auto is_right_alt = [](const char *value) {
        return strcasecmp(value, "Right Alt") == 0 ||
               strcasecmp(value, "RAlt") == 0;
    };
    return (is_left_ctrl(received) && is_left_ctrl(configured)) ||
           (is_right_ctrl(received) && is_right_ctrl(configured)) ||
           (is_left_alt(received) && is_left_alt(configured)) ||
           (is_right_alt(received) && is_right_alt(configured));
}

int active_profile_index() {
    return active_profile.load(std::memory_order_acquire);
}

void reset_sequence() {
    sequence_started = false;
    sequence_finished = false;
    shot_active = false;
    waiting_between_shots = false;
    pending_semi_shots = 0;
    bullet_index = 0;
    smoothing_tick = 0;
    smoothing_ticks_total = 0;
    target_x = target_y = sent_x = sent_y = 0;
    base_target_x = base_target_y = 0;
    segment_start_x = segment_start_y = 0;
    segment_start_velocity_x = segment_start_velocity_y = 0.0f;
    segment_wind_x = segment_wind_y = 0.0f;
    previous_delta_x = previous_delta_y = 0.0f;
    residual_x = residual_y = 0.0f;
    randomized_endpoint_count = 0;
    next_due_us = 0;
    synthetic_left_pressed = false;
    synthetic_clicker_active = false;
    synthetic_post_capacity_clicks_remaining = 0;
    synthetic_clicker_suppressed_until_release = false;
    synthetic_click_release_us = 0;
    synthetic_click_next_us = 0;
    synthetic_click_hold_us = 0;
    synthetic_click_period_us = 0;
    synthetic_burst_queue_delay_us = 0;
    synthetic_burst_last_press_us = 0;
    synthetic_burst_boundary_us = 0;
    burst_motion_blocked = false;
    synthetic_click_sequence = 0;
    synthetic_click_rng_state = 0;
    shot_deadline_us = 0;
}

void request_sequence_reset() {
    profile_generation.fetch_add(1, std::memory_order_acq_rel);
    sequence_reset_requested.store(true, std::memory_order_release);
}

void consume_sequence_reset() {
    if (sequence_reset_requested.exchange(false, std::memory_order_acquire)) {
        reset_sequence();
    }
}

bool copy_active_profile(int index, ProfileDefinition *output) {
    if (output == nullptr) return false;
    portENTER_CRITICAL(&profile_runtime_mux);
    const bool valid = index >= 0 && static_cast<size_t>(index) < profile_count;
    if (valid) *output = profiles[index];
    portEXIT_CRITICAL(&profile_runtime_mux);
    return valid;
}

void select_profile(int index) {
    if (index < 0 || static_cast<size_t>(index) >= profile_count) return;
    if (active_profile_index() != index) active_profile_changed = true;
    active_profile.store(index, std::memory_order_release);
    request_sequence_reset();
}

void cycle_profile(int direction) {
    if (profile_count == 0) return;
    if (profile_order_count > 0) {
        int current = active_profile_index();
        int current_pos = -1;
        for (size_t i = 0; i < profile_order_count; i++) {
            if (profile_order_map[i] == current) {
                current_pos = static_cast<int>(i);
                break;
            }
        }
        if (current_pos == -1) current_pos = 0;
        int next_pos = current_pos + direction;
        if (next_pos < 0) next_pos = static_cast<int>(profile_order_count) - 1;
        if (next_pos >= static_cast<int>(profile_order_count)) next_pos = 0;
        select_profile(profile_order_map[next_pos]);
    } else {
        const int current = active_profile_index();
        const int base = current >= 0 ? current : 0;
        int next = base + direction;
        if (next < 0) next = static_cast<int>(profile_count) - 1;
        if (next >= static_cast<int>(profile_count)) next = 0;
        select_profile(next);
    }
}

bool aiming_gate_active() {
    const bool aiming = is_pressed(settings.ads_button) || settings.keyboard_ads;
    return !settings.ads_only || aiming || settings.hipfire_enabled;
}

uint16_t effective_shot_count(const ProfileDefinition &profile) {
    uint32_t shots = profile.shots;
    // Rust's BaseProjectile.DelayedModsChanged applies
    // Mathf.CeilToInt(builtInSize * 1.25f) for Extended Magazine.  Use the
    // exact integer ceil here: it gives 38 for a 30-round AK and 23 for an
    // 18-round Prototype 17, without the old 1.5 multiplier.
    if (profile.options.extended_mags &&
        (profile.capabilities & CAP_EXTENDED_MAGS) != 0) {
        shots = (shots * 5U + 3U) / 4U;
    }
    return static_cast<uint16_t>(fminf(static_cast<float>(MAX_SHOTS),
                                       static_cast<float>(shots)));
}

bool manual_semi_sequence_active(const ProfileDefinition &profile) {
    return profile.semi_auto && !profile.options.auto_clicker &&
           !profile.options.burst && (sequence_started || pending_semi_shots > 0);
}

bool should_stream() {
    if (!settings.enabled || active_profile_index() < 0 || !aiming_gate_active()) return false;
    if (is_pressed(1)) return true;
    // A physical semi-auto click is an edge, not a held trigger.  Keep the
    // already queued shot alive after the user releases LMB, while still
    // stopping immediately when ADS/hip-fire gating is left.
    ProfileDefinition profile{};
    if (copy_active_profile(active_profile_index(), &profile)) {
        return manual_semi_sequence_active(profile);
    }
    return false;
}

bool clicker_should_run(const ProfileDefinition &profile) {
    if (!settings.enabled || active_profile_index() < 0 || !should_stream()) return false;
    // Burst Module is itself a click-cycle mode: one held physical LMB must
    // become repeated press/release queues. Semi-auto weapons still require
    // the explicit Human-like Auto clicker toggle when Burst is not active.
    return profile.options.burst || (profile.semi_auto && profile.options.auto_clicker);
}

// The checked-in PMFW predates the current Prototype 17 fire-control timing
// and carries a 600/175 ms fallback pair.  The weapon's native semi-auto and
// three-round cadence is the rapid 100/85 ms pair; keeping that correction at
// the runtime boundary also fixes devices which still have the older package
// stored in LittleFS.
bool is_prototype17_profile(const ProfileDefinition &profile) {
    return strcasecmp(profile.id, "PROTOTYPE 17") == 0;
}

float profile_shot_period_ms(const ProfileDefinition &profile) {
    return is_prototype17_profile(profile) ? 100.0f : profile.shot_period_ms;
}

float profile_attack_ms(const ProfileDefinition &profile) {
    return is_prototype17_profile(profile) ? 85.0f : profile.attack_ms;
}

// One source of truth for the fire cadence. The PMFW runtime applies these
// modifiers to both AT and ST; using the same factor for the generated HID
// click interval keeps a held semi-auto trigger and the recoil table on the
// same shot clock. In particular, Gas Compression must lengthen the time
// between clicks, not only the movement sequence.
float fire_rate_multiplier(const ProfileDefinition &profile) {
    float multiplier = 1.0f;
    if (profile.options.muzzle == Boost) multiplier *= 0.9f;
    if (profile.options.burst) multiplier *= 0.70f;
    if (profile.options.gas) multiplier *= 1.20f;
    return multiplier;
}

// Keep the synthetic press alive through the complete third-shot attack
// window.  A fixed 35--65 ms tail is shorter than the real attack window for
// most Burst profiles (Prototype 17 is ~122 ms after its cadence modifier),
// which made the final recoil segment get compressed and then appear as a
// sharp late movement at the queue boundary.  The release jitter is added
// only after the attack has finished; it can therefore never cut a recoil
// segment in half.
int64_t burst_click_hold_us(const ProfileDefinition &profile,
                            int64_t period_us,
                            uint8_t queue_shots = BURST_SHOTS_PER_QUEUE) {
    const uint8_t bounded_queue_shots = queue_shots == 0
        ? 1 : (queue_shots > BURST_SHOTS_PER_QUEUE ? BURST_SHOTS_PER_QUEUE : queue_shots);
    const int64_t attack_us = static_cast<int64_t>(fmaxf(
        1.0f, fminf(static_cast<float>(period_us),
                    profile_attack_ms(profile) * fire_rate_multiplier(profile) * 1000.0f)));
    const int64_t release_jitter_us =
        static_cast<int64_t>(random_click_range_ms(8, 20)) * 1000;
    return period_us * (bounded_queue_shots - 1U) +
           attack_us + release_jitter_us;
}

bool profile_runtime_take_output_buttons_impl(int64_t now_us, uint8_t *buttons) {
    if (buttons == nullptr) return false;
    consume_sequence_reset();
    const uint8_t physical_buttons = current_buttons;
    const int index = active_profile_index();
    ProfileDefinition profile{};
    const bool profile_valid = copy_active_profile(index, &profile);
    const bool should_click = profile_valid && clicker_should_run(profile);
    bool changed = false;
    if (!should_click) {
        changed = synthetic_clicker_active || synthetic_left_pressed;
        synthetic_clicker_active = false;
        synthetic_left_pressed = false;
        synthetic_click_release_us = 0;
        synthetic_click_next_us = 0;
        synthetic_click_hold_us = 0;
        synthetic_click_period_us = 0;
        synthetic_burst_queue_delay_us = 0;
        synthetic_burst_last_press_us = 0;
        synthetic_burst_boundary_us = 0;
        burst_motion_blocked = false;
        synthetic_click_rng_state = 0;
        synthetic_post_capacity_clicks_remaining = 0;
        synthetic_clicker_suppressed_until_release = false;
        *buttons = physical_buttons;
        return changed;
    }

    // Do not restart the clicker while the physical trigger is still held
    // after its dry-fire tail.  Waiting for a real release/re-press also
    // prevents an accidental extra edge from entering the next magazine.
    if (synthetic_clicker_suppressed_until_release) {
        if ((physical_buttons & 1u) == 0) {
            synthetic_clicker_suppressed_until_release = false;
            synthetic_post_capacity_clicks_remaining = 0;
        }
        *buttons = static_cast<uint8_t>(physical_buttons & ~1u);
        return false;
    }

    const int64_t period_us = static_cast<int64_t>(fmaxf(5.0f,
        profile_shot_period_ms(profile) * fire_rate_multiplier(profile)) * 1000.0f);
    const bool burst_clicker = profile.options.burst;
    if (!synthetic_clicker_active) {
        // Start with a real press. Subsequent transitions are emitted through
        // the same UART mouse-event stream, so RP2040 exposes normal HID
        // button edges to the operating system.
        synthetic_clicker_active = true;
        synthetic_left_pressed = true;
        burst_motion_blocked = false;
        synthetic_burst_last_press_us = burst_clicker ? now_us : 0;
        ++synthetic_click_sequence;
        synthetic_click_rng_state = static_cast<uint32_t>(now_us) ^
            static_cast<uint32_t>(static_cast<uint64_t>(now_us) >> 32U) ^
            profile_generation.load(std::memory_order_relaxed) ^
            synthetic_click_sequence * 0x9E3779B9U;
        synthetic_post_capacity_clicks_remaining =
            static_cast<uint8_t>(random_click_range_ms(2, 6));
        synthetic_click_period_us = burst_clicker
            ? period_us
            : randomized_click_period_us(period_us);
        if (burst_clicker) {
            // Shot 1 is emitted on the leading edge; shots 2 and 3 happen on
            // the adjusted weapon cadence while this press remains held.
            // Release only after the third attack window has completed.  This
            // keeps the game queue boundary and the recoil boundary aligned.
            synthetic_click_hold_us = burst_click_hold_us(profile, period_us);
            synthetic_burst_queue_delay_us = randomized_burst_queue_delay_us(
                period_us, profile.options.burst_delay_multiplier);
        } else {
            synthetic_click_hold_us = static_cast<int64_t>(random_click_range_ms(55, 90)) * 1000;
            synthetic_burst_queue_delay_us = 0;
            synthetic_click_hold_us = fminf(
                static_cast<float>(synthetic_click_hold_us),
                static_cast<float>(synthetic_click_period_us - 5000));
        }
        synthetic_click_release_us = now_us + synthetic_click_hold_us;
        synthetic_click_next_us = 0;
        changed = true;
    } else if (synthetic_left_pressed && now_us >= synthetic_click_release_us) {
        synthetic_left_pressed = false;
        if (burst_clicker) {
            synthetic_click_next_us = now_us + synthetic_burst_queue_delay_us;
        } else {
            const int64_t gap_us = synthetic_click_period_us - synthetic_click_hold_us;
            synthetic_click_next_us = now_us + (gap_us > 5000 ? gap_us : 5000);
        }
        changed = true;
    } else if (!synthetic_left_pressed && now_us >= synthetic_click_next_us) {
        if (sequence_finished) {
            if (synthetic_post_capacity_clicks_remaining == 0) {
                synthetic_clicker_active = false;
                synthetic_clicker_suppressed_until_release = true;
                changed = true;
                *buttons = static_cast<uint8_t>(physical_buttons & ~1u);
                return changed;
            }
            // One press/release cycle is one human-like dry click.  Recoil is
            // already finished, so this branch never touches bullet_index or
            // the compensation scheduler.
            --synthetic_post_capacity_clicks_remaining;
        }
        synthetic_left_pressed = true;
        if (burst_clicker) {
            // The queue cooldown is over at this leading edge. Re-enable the
            // recoil trajectory only now, never while the queue is idle.
            burst_motion_blocked = false;
            synthetic_burst_last_press_us = now_us;
            synthetic_click_next_us = 0;
            synthetic_click_period_us = period_us;
            uint8_t queue_shots = BURST_SHOTS_PER_QUEUE;
            // A 38-round extended magazine ends with a two-round queue
            // (36/37). Release the synthetic trigger after those two shots;
            // otherwise the game would fire an untracked 39th round while
            // the compensation scheduler has already stopped at capacity.
            if (!sequence_finished && sequence_started && burst_motion_blocked &&
                ((bullet_index + 1U) % BURST_SHOTS_PER_QUEUE == 0U)) {
                const uint16_t max_shots = effective_shot_count(profile);
                const uint16_t next_queue_start = bullet_index + 1U;
                const uint16_t remaining = next_queue_start < max_shots
                    ? static_cast<uint16_t>(max_shots - next_queue_start) : 0;
                if (remaining > 0 && remaining < BURST_SHOTS_PER_QUEUE) {
                    queue_shots = static_cast<uint8_t>(remaining);
                }
            }
            synthetic_click_hold_us = burst_click_hold_us(profile, period_us, queue_shots);
            synthetic_burst_queue_delay_us = randomized_burst_queue_delay_us(
                period_us, profile.options.burst_delay_multiplier);
        } else {
            synthetic_click_period_us = randomized_click_period_us(period_us);
            synthetic_click_hold_us = static_cast<int64_t>(random_click_range_ms(55, 90)) * 1000;
            synthetic_click_hold_us = fminf(
                static_cast<float>(synthetic_click_hold_us),
                static_cast<float>(synthetic_click_period_us - 5000));
        }
        synthetic_click_release_us = now_us + synthetic_click_hold_us;
        changed = true;
    }
    *buttons = static_cast<uint8_t>((physical_buttons & ~1u) | (synthetic_left_pressed ? 1u : 0u));
    return changed;
}

Stance current_stance() {
    const bool aiming = is_pressed(settings.ads_button) || settings.keyboard_ads;
    // Crouch is an independent modifier.  It must remain active when the
    // player presses crouch before firing, and it must also work when the
    // controller is configured for hip-fire (no ADS button held).
    if (settings.crouch_enabled && (is_pressed(settings.crouch_button) || settings.keyboard_crouch)) return Crouch;
    if (!aiming && settings.hipfire_enabled) return HipFire;
    return Stand;
}

bool scope_uses_short_multiplier(const ProfileDefinition &profile) {
    return strcasecmp(profile.id, "LR300") == 0 || strcasecmp(profile.id, "MP5A4") == 0 ||
           strcasecmp(profile.id, "M249") == 0;
}

float sight_multiplier(const ProfileDefinition &profile) {
    switch (profile.options.sight) {
        case Holo: return 1.2f;
        case Simple: return 0.8f;
        case Small: return 3.8f * 1.5f;
        case X8: return (scope_uses_short_multiplier(profile) ? 6.9f : 7.35f) * 1.5f;
        case X16: return scope_uses_short_multiplier(profile) ? 13.5f : 14.7f;
        case Handmade: return 0.8f;
        default: return 1.0f;
    }
}

bool profile_key_field(const char *key, const ProfileDefinition &profile, const char *&field) {
    char prefix[2 + MAX_NAME_BYTES + 2] = "w_";
    size_t written = 2;
    for (const char *read = profile.id; *read != '\0' && written + 2 < sizeof(prefix); ++read) {
        prefix[written++] = *read == ' ' ? '_' : *read;
    }
    prefix[written++] = '_';
    prefix[written] = '\0';
    const size_t prefix_length = strlen(prefix);
    if (strncmp(key, prefix, prefix_length) != 0) return false;
    field = key + prefix_length;
    return true;
}

Sight parse_sight(const char *value) {
    if (strcasecmp(value, "Holosight") == 0) return Holo;
    if (strcasecmp(value, "Simple Sight") == 0 ||
        strcasecmp(value, "Simple Handmade Sight") == 0 ||
        strcasecmp(value, "Handmade Sight") == 0 ||
        strcasecmp(value, "Handmade") == 0) return Simple;
    if (strcasecmp(value, "Small Scope") == 0 ||
        strcasecmp(value, "8x Zoom Scope") == 0 ||
        strcasecmp(value, "Variable Zoom Scope") == 0) return X8;
    if (strcasecmp(value, "X8 Scope") == 0) return X8;
    if (strcasecmp(value, "X16 Scope") == 0) return X16;
    return SightNone;
}

float baked_recoil_multiplier(const ProfileDefinition &profile) {
    for (size_t index = 0; index < BAKED_RECOIL_CALIBRATION_COUNT; ++index) {
        const BakedRecoilCalibration &entry = BAKED_RECOIL_CALIBRATION[index];
        if (strcmp(entry.profile, profile.id) == 0 &&
            entry.sight == profile.options.sight &&
            entry.muzzle == profile.options.muzzle) {
            return entry.multiplier;
        }
    }
    return 1.0f;
}

uint16_t sight_capability(Sight sight) {
    switch (sight) {
        case Holo: return CAP_HOLOSIGHT;
        case Simple: return CAP_SIMPLE_SIGHT | CAP_HANDMADE_SIGHT;
        case Small: return CAP_SMALL_SCOPE;
        case X8: return CAP_SMALL_SCOPE | CAP_X8_SCOPE;
        case X16: return CAP_X8_SCOPE | CAP_X16_SCOPE;
        case Handmade: return CAP_HANDMADE_SIGHT;
        default: return 0;
    }
}

Muzzle parse_muzzle(const char *value) {
    if (strcasecmp(value, "Muzzle Brake") == 0) return Brake;
    if (strcasecmp(value, "Muzzle Boost") == 0) return Boost;
    if (strcasecmp(value, "Silencer") == 0 || strcasecmp(value, "Oil Silencer") == 0 ||
        strcasecmp(value, "Soda Silencer") == 0) return Silencer;
    return MuzzleNone;
}

uint16_t muzzle_capability(Muzzle muzzle) {
    switch (muzzle) {
        case Brake: return CAP_MUZZLE_BRAKE;
        case Boost: return CAP_MUZZLE_BOOST;
        case Silencer: return CAP_SILENCER;
        default: return 0;
    }
}

void trace_record_shot(int64_t now_us, const ProfileDefinition &profile,
                       Stance stance, float raw_x, float raw_y,
                       float coefficient, float sensitivity,
                       float ads_sensitivity, float fov,
                       float sight_scale, float recoil_multiplier,
                       int32_t delta_x, int32_t delta_y,
                       const RandomizedEndpointOffset &endpoint,
                       uint16_t smoothing_ticks) {
    if (!trace_enabled || !trace_capture_active) return;
    ProfileRuntimeTraceShot record = {
        static_cast<uint32_t>(now_us), spray_sequence, bullet_index,
        smoothing_ticks, static_cast<uint8_t>(stance),
        static_cast<uint8_t>(settings.humanizer_enabled ? 1 : 0),
        static_cast<uint8_t>(profile.semi_auto ? 1 : 0),
        static_cast<uint8_t>(profile.options.burst ? 1 : 0),
        raw_x, raw_y, coefficient, sensitivity, ads_sensitivity, fov,
        sight_scale, recoil_multiplier, delta_x, delta_y,
        base_target_x, base_target_y, target_x, target_y,
        endpoint.x, endpoint.y, endpoint.wind_x, endpoint.wind_y};
    portENTER_CRITICAL(&profile_runtime_mux);
    if (trace_shot_count < TRACE_SHOT_CAPACITY) {
        const size_t index = (trace_shot_start + trace_shot_count) % TRACE_SHOT_CAPACITY;
        trace_shots[index] = record;
        ++trace_shot_count;
    } else {
        trace_shots[trace_shot_start] = record;
        trace_shot_start = (trace_shot_start + 1) % TRACE_SHOT_CAPACITY;
        ++trace_shot_dropped;
    }
    portEXIT_CRITICAL(&profile_runtime_mux);
}

bool is_single_fire_mode(const char *value) {
    if (value == nullptr) return false;
    return strcasecmp(value, "single") == 0 ||
        strcasecmp(value, "semi-auto") == 0 ||
        strcasecmp(value, "semi_auto") == 0;
}

void prepare_shot(const ProfileDefinition &profile, Stance stance, int64_t now_us) {
    if (profile.pattern_count == 0) {
        shot_active = false;
        sequence_finished = true;
        return;
    }
    if (profile.options.burst &&
        ((bullet_index + 1U) % BURST_SHOTS_PER_QUEUE == 0U)) {
        synthetic_burst_boundary_us = now_us;
    }
    // A table can be shorter than an installed magazine (for example a
    // legacy deterministic vector paired with a current extended magazine).
    // Rust's recoil source is stochastic beyond the known points; repeating
    // the final known point is the deterministic, bounded fallback used by
    // both desktop preview and firmware.
    const uint16_t point_index = bullet_index < profile.pattern_count
        ? bullet_index : static_cast<uint16_t>(profile.pattern_count - 1U);
    const RawPoint &raw = pattern_points[profile.first_point + point_index];
    const float sensitivity = fmaxf(settings.sensitivity, 0.01f);
    const float ads_sensitivity = fmaxf(settings.ads_sensitivity, 0.01f);
    const float fov = fmaxf(settings.fov, 1.0f);
    // Match SARA's Lua divisor exactly (including the 3.6 mouse-input scale).
    const float base_divisor = -0.03f * sensitivity * 3.6f * fov / 100.0f;
    const float divisor = stance == HipFire ? base_divisor : base_divisor * ads_sensitivity;
    float recoil_multiplier = 1.0f;
    float timing_multiplier = fire_rate_multiplier(profile);
    if (profile.options.muzzle == Brake) recoil_multiplier *= 0.5f;
    if (profile.options.burst) recoil_multiplier *= 0.65f;
    if (profile.options.gas) recoil_multiplier *= 1.10f;
    // Release correction is compiled into the controller. The Android app
    // deliberately has no calibration editor or writable `calib` parameter.
    recoil_multiplier *= baked_recoil_multiplier(profile);
    // SARA-backed PMFW points are its no-module standing vectors. The
    // synchronizer applies SARA's q=2/r=1.98 standing factors to raw
    // qwnvnw473 values; the existing 0.5 crouch factor restores the
    // corresponding crouched vector. Package-fallback profiles keep the same
    // legacy standing/crouch contract.
    float coefficient = stance == Crouch ? 0.5f : 1.0f;
    const float sight_scale = sight_multiplier(profile);
    coefficient *= sight_scale * recoil_multiplier / divisor;
    if (stance == HipFire) coefficient *= profile.options.hipfire_multiplier;
    const float scaled_x = raw.x * coefficient;
    const float scaled_y = raw.y * coefficient;
    int32_t delta_x = 0;
    int32_t delta_y = 0;
    // SARA's carry is intentionally asymmetric: X carries round(value)-value;
    // Y carries Lua's non-negative value%1.  This is not interchangeable with
    // a conventional signed residual accumulator.
    sara_quantize(scaled_x, scaled_y, &residual_x, &residual_y,
                  &delta_x, &delta_y);
    segment_start_x = target_x;
    segment_start_y = target_y;
    base_target_x += delta_x;
    base_target_y += delta_y;
    const RandomizedEndpointOffset endpoint =
        bullet_index < randomized_endpoint_count
            ? randomized_endpoint_offsets[bullet_index]
            : RandomizedEndpointOffset{};
    target_x = round_kinematic(static_cast<float>(base_target_x) + endpoint.x);
    target_y = round_kinematic(static_cast<float>(base_target_y) + endpoint.y);
    segment_start_velocity_x = previous_delta_x;
    segment_start_velocity_y = previous_delta_y;
    segment_wind_x = endpoint.wind_x;
    segment_wind_y = endpoint.wind_y;
    previous_delta_x = static_cast<float>(target_x - segment_start_x) + endpoint.wind_x;
    previous_delta_y = static_cast<float>(target_y - segment_start_y) + endpoint.wind_y;
    // SARA moves during attack_ms (AT), then idles until the next shot
    // boundary (ST).  Keep the same cadence instead of spreading movement
    // through the idle portion.
    const float segment_period_ms = profile.options.burst
        ? profile_shot_period_ms(profile) * timing_multiplier
        : profile.semi_auto && profile.options.auto_clicker &&
              synthetic_clicker_active && synthetic_click_period_us > 0
            ? static_cast<float>(synthetic_click_period_us) / 1000.0f
            : profile_shot_period_ms(profile) * timing_multiplier;
    float segment_attack_ms = fminf(
        segment_period_ms,
        fmaxf(1.0f, profile_attack_ms(profile) * timing_multiplier));
    int64_t segment_deadline_us = now_us + static_cast<int64_t>(
        fmaxf(1.0f, segment_period_ms) * 1000.0f);
    // The game finishes a Burst queue after the third shot. The generated
    // button edge is the only reliable queue boundary available to the
    // controller, so fit the third compensation segment before that edge.
    // Without this, AK/Thompson-style 100 ms attack windows outlive the
    // 35--65 ms release jitter and their remaining downward delta is emitted
    // while the game is already in its Burst cooldown.
    const bool burst_queue_last_shot = profile.options.burst &&
        ((bullet_index + 1U) % BURST_SHOTS_PER_QUEUE == 0U);
    if (burst_queue_last_shot && synthetic_click_release_us > now_us) {
        const float remaining_ms = static_cast<float>(
            synthetic_click_release_us - now_us) / 1000.0f;
        segment_attack_ms = fminf(segment_attack_ms, fmaxf(1.0f, remaining_ms));
        segment_deadline_us = synthetic_click_release_us;
    }
    smoothing_ticks_total = static_cast<uint16_t>(fmaxf(1.0f, ceilf(segment_attack_ms)));
    shot_deadline_us = segment_deadline_us;
    smoothing_tick = 1;
    shot_active = true;
    trace_record_shot(now_us, profile, stance, raw.x, raw.y, coefficient,
                      sensitivity, ads_sensitivity, fov, sight_scale,
                      recoil_multiplier, delta_x, delta_y, endpoint,
                      smoothing_ticks_total);
}

} // namespace

bool profile_runtime_take_output_buttons(int64_t now_us, uint8_t *buttons) {
    return profile_runtime_take_output_buttons_impl(now_us, buttons);
}

uint32_t profile_runtime_kinematic_last_us() { return kinematic_last_us.load(std::memory_order_acquire); }
uint32_t profile_runtime_kinematic_max_us() { return kinematic_max_us.load(std::memory_order_acquire); }
uint32_t profile_runtime_kinematic_late_ticks() { return kinematic_late_ticks.load(std::memory_order_acquire); }
uint32_t profile_runtime_kinematic_total_ticks() { return kinematic_total_ticks.load(std::memory_order_acquire); }
uint32_t profile_runtime_randomization_prepare_last_us() { return randomization_prepare_last_us.load(std::memory_order_acquire); }
uint32_t profile_runtime_randomization_prepare_max_us() { return randomization_prepare_max_us.load(std::memory_order_acquire); }

ProfileRuntimeKinematicBenchmark profile_runtime_run_kinematic_benchmark(uint32_t iterations) {
    const uint32_t count = iterations == 0 ? 1u : fminf(static_cast<float>(iterations), 4096.0f);
    uint32_t max_us = 0;
    uint32_t over_budget = 0;
    volatile float checksum = 0.0f;
    uint32_t prepare_us = 0;
    portENTER_CRITICAL(&profile_runtime_mux);
    const int64_t prepare_started_us = esp_timer_get_time();
    generate_endpoint_offsets(randomization_benchmark_offsets,
                              static_cast<uint16_t>(MAX_SHOTS),
                              2.0f, 0x12345678U, false);
    prepare_us = static_cast<uint32_t>(fmaxf(
        0.0f, static_cast<float>(esp_timer_get_time() - prepare_started_us)));
    for (size_t shot = 0; shot < MAX_SHOTS; ++shot) {
        checksum += randomization_benchmark_offsets[shot].x * 0.03125f +
                    randomization_benchmark_offsets[shot].y * 0.015625f;
    }
    portEXIT_CRITICAL(&profile_runtime_mux);
    const int64_t started_us = esp_timer_get_time();
    for (uint32_t index = 0; index < count; ++index) {
        KinematicPosition position{};
        uint32_t elapsed_us = 0;
        // Measure the calculation itself. Runtime deadline counters continue
        // to include real scheduler/interrupt latency, while this diagnostic
        // must not randomly fail because another FreeRTOS task preempted it.
        portENTER_CRITICAL(&profile_runtime_mux);
        const int64_t tick_started_us = esp_timer_get_time();
        const float progress = static_cast<float>(index % 32u) / 31.0f;
        position = wind_mouse_segment_position(
            0.0f, 0.0f, 96.0f, -48.0f,
            80.0f, -40.0f, 96.0f, -48.0f,
            0.6f, -0.4f,
            progress, true);
        elapsed_us = static_cast<uint32_t>(
            fmaxf(0.0f, static_cast<float>(esp_timer_get_time() - tick_started_us)));
        portEXIT_CRITICAL(&profile_runtime_mux);
        checksum += position.x * 0.5f + position.y * 0.25f;
        if (elapsed_us > max_us) max_us = elapsed_us;
        if (elapsed_us > 100u) ++over_budget;
    }
    const uint32_t total_us = static_cast<uint32_t>(
        fmaxf(0.0f, static_cast<float>(esp_timer_get_time() - started_us)));
    return ProfileRuntimeKinematicBenchmark{
        count, total_us, max_us, over_budget, prepare_us, checksum};
}

bool profile_runtime_load_file(const char *path) {
    profile_runtime_unload();
    if (path == nullptr) return false;
    FILE *file = fopen(path, "rb");
    if (file == nullptr) {
        ESP_LOGW(TAG, "cannot open profile firmware %s", path);
        return false;
    }
    uint8_t header[HEADER_BYTES] = {};
    if (!read_exact(file, header, sizeof(header)) || memcmp(header, PROFILE_MAGIC, sizeof(PROFILE_MAGIC)) != 0 ||
        read_u16(&header[4]) != PROFILE_VERSION) {
        fclose(file);
        ESP_LOGW(TAG, "invalid profile firmware header");
        return false;
    }
    const size_t declared_profiles = read_u16(&header[6]);
    const uint32_t payload_length = read_u32(&header[8]);
    const uint32_t expected_crc = read_u32(&header[12]);
    if (declared_profiles == 0 || declared_profiles > MAX_PROFILES || payload_length == 0) {
        fclose(file);
        return false;
    }

    uint32_t crc = 0xFFFFFFFFu;
    size_t consumed = 0;
    auto read_payload = [&](uint8_t *output, size_t length) -> bool {
        if (consumed + length > payload_length || !read_exact(file, output, length)) return false;
        for (size_t index = 0; index < length; ++index) crc = crc32_update(crc, output[index]);
        consumed += length;
        return true;
    };

    for (size_t profile_index_value = 0; profile_index_value < declared_profiles; ++profile_index_value) {
        uint8_t profile_header[PROFILE_HEADER_BYTES] = {};
        if (!read_payload(profile_header, sizeof(profile_header))) goto invalid;
        const size_t id_length = profile_header[0];
        const size_t label_length = profile_header[1];
        const size_t pattern_count = read_u16(&profile_header[4]);
        const uint16_t shots = read_u16(&profile_header[6]);
        const float period = read_f32(&profile_header[8]);
        const float attack = read_f32(&profile_header[12]);
        if (id_length == 0 || id_length > MAX_NAME_BYTES || label_length > MAX_NAME_BYTES || pattern_count == 0 ||
            pattern_count > MAX_PATTERN_POINTS_PER_PROFILE || point_count + pattern_count > MAX_TOTAL_PATTERN_POINTS || shots == 0 ||
            shots > MAX_SHOTS || !isfinite(period) || !isfinite(attack) || period <= 0.0f || attack <= 0.0f) goto invalid;
        ProfileDefinition &profile = profiles[profile_count];
        profile.semi_auto = (profile_header[2] & 1u) != 0;
        profile.capabilities = read_u16(&profile_header[16]);
        profile.pattern_count = static_cast<uint16_t>(pattern_count);
        profile.shots = shots;
        profile.shot_period_ms = period;
        profile.attack_ms = attack;
        if (!read_payload(reinterpret_cast<uint8_t *>(profile.id), id_length)) goto invalid;
        profile.id[id_length] = '\0';
        if (label_length > 0) {
            if (!read_payload(reinterpret_cast<uint8_t *>(profile.label), label_length)) goto invalid;
            profile.label[label_length] = '\0';
        } else {
            strcpy(profile.label, profile.id);
        }
        if (profile_index(profile.id) >= 0) goto invalid;
        profile.first_point = static_cast<uint16_t>(point_count);
        for (size_t point = 0; point < pattern_count; ++point) {
            uint8_t encoded[POINT_BYTES] = {};
            if (!read_payload(encoded, sizeof(encoded))) goto invalid;
            const float x = read_f32(&encoded[0]);
            const float y = read_f32(&encoded[4]);
            if (!isfinite(x) || !isfinite(y)) goto invalid;
            pattern_points[point_count++] = {x, y};
        }
        ++profile_count;
    }
    if (consumed != payload_length || (crc ^ 0xFFFFFFFFu) != expected_crc || fgetc(file) != EOF) goto invalid;
    fclose(file);
    select_profile(0);
    ESP_LOGI(TAG, "loaded %u prepared profiles, %u curve points", static_cast<unsigned>(profile_count), static_cast<unsigned>(point_count));
    return true;

invalid:
    fclose(file);
    profile_runtime_unload();
    ESP_LOGW(TAG, "profile firmware validation failed");
    return false;
}

void profile_runtime_unload() {
    memset(profiles, 0, sizeof(profiles));
    profile_count = 0;
    point_count = 0;
    active_profile.store(-1, std::memory_order_release);
    profile_generation.fetch_add(1, std::memory_order_acq_rel);
    current_buttons = 0;
    previous_buttons = 0;
    macro_enabled_changed = false;
    active_profile_changed = false;
    kinematic_last_us.store(0, std::memory_order_release);
    kinematic_max_us.store(0, std::memory_order_release);
    kinematic_late_ticks.store(0, std::memory_order_release);
    kinematic_total_ticks.store(0, std::memory_order_release);
    randomization_prepare_last_us.store(0, std::memory_order_release);
    randomization_prepare_max_us.store(0, std::memory_order_release);
    reset_sequence();
}

void profile_runtime_reset_configuration() {
    settings = RuntimeSettings{};
    current_buttons = 0;
    previous_buttons = 0;
    macro_enabled_changed = false;
    active_profile_changed = false;
    for (size_t index = 0; index < profile_count; ++index) {
        profiles[index].activation_button = 0;
        profiles[index].options = ProfileOptions{};
    }
    if (profile_count > 0) {
        select_profile(0);
    } else {
        reset_sequence();
    }
}

bool profile_runtime_loaded() { return profile_count > 0 && active_profile_index() >= 0; }

const char *profile_runtime_active_profile() {
    const int index = active_profile_index();
    return index >= 0 ? profiles[index].id : "";
}

bool profile_runtime_macro_enabled() { return settings.enabled; }

bool profile_runtime_is_streaming() { return should_stream(); }

bool profile_runtime_keyboard_crouch() { return settings.keyboard_crouch; }

bool profile_runtime_keyboard_ads() { return settings.keyboard_ads; }

bool profile_runtime_is_crouching() {
    return current_stance() == Crouch;
}

bool profile_runtime_take_macro_enabled_change(bool *enabled) {
    if (!macro_enabled_changed || enabled == nullptr) return false;
    *enabled = settings.enabled;
    macro_enabled_changed = false;
    return true;
}

bool profile_runtime_take_active_profile_change(char *output, size_t output_size) {
    const int index = active_profile_index();
    if (!active_profile_changed || output == nullptr || output_size == 0 || index < 0) return false;
    strncpy(output, profiles[index].id, output_size - 1);
    output[output_size - 1] = '\0';
    active_profile_changed = false;
    return true;
}

void profile_runtime_apply_parameter(const char *key, const char *value) {
    if (key == nullptr || value == nullptr) return;
    portENTER_CRITICAL(&profile_runtime_mux);
    if (strcmp(key, "active_weapon") == 0) {
        select_profile(profile_index(value));
    } else if (strcmp(key, "sensitivity") == 0) {
        settings.sensitivity = parse_float(value, settings.sensitivity);
    } else if (strcmp(key, "ads_sensitivity") == 0) {
        settings.ads_sensitivity = parse_float(value, settings.ads_sensitivity);
    } else if (strcmp(key, "fov") == 0) {
        settings.fov = fminf(90.0f, parse_float(value, settings.fov));
    } else if (strcmp(key, "humanizer_enabled") == 0) {
        settings.humanizer_enabled = parse_bool(value, settings.humanizer_enabled);
    } else if (strcmp(key, "humanizer_strength") == 0) {
        settings.humanizer_strength = fminf(2.0f, fmaxf(0.1f, parse_float(value, settings.humanizer_strength)));
    } else if (strcmp(key, "stp_crouch") == 0) {
        settings.crouch_timing_percent = parse_float(value, settings.crouch_timing_percent);
    } else if (strcmp(key, "stp_stand") == 0) {
        settings.stand_timing_percent = parse_float(value, settings.stand_timing_percent);
    } else if (strcmp(key, "ads_only") == 0) {
        settings.ads_only = parse_bool(value, settings.ads_only);
    } else if (strcmp(key, "ads_bind") == 0) {
        strncpy(settings.ads_bind, value, MAX_BIND_BYTES);
        settings.ads_bind[MAX_BIND_BYTES] = '\0';
        settings.keyboard_ads = false;
        settings.ads_button = mouse_button_from_label(value);
    } else if (strcmp(key, "crouch_enabled") == 0) {
        settings.crouch_enabled = parse_bool(value, settings.crouch_enabled);
    } else if (strcmp(key, "crouch_bind") == 0) {
        strncpy(settings.crouch_bind, value, MAX_BIND_BYTES);
        settings.crouch_bind[MAX_BIND_BYTES] = '\0';
        settings.keyboard_crouch = false;
        settings.crouch_button = mouse_button_from_label(value);
    } else if (strcmp(key, "hipfire_en") == 0) {
        settings.hipfire_enabled = parse_bool(value, settings.hipfire_enabled);
    } else if (strcmp(key, "cycle_bind") == 0) {
        strncpy(settings.cycle_bind, value, MAX_BIND_BYTES);
        settings.cycle_bind[MAX_BIND_BYTES] = '\0';
        settings.keyboard_cycle = false;
        settings.cycle_button = mouse_button_from_label(value);
    } else if (strcmp(key, "toggle_bind") == 0) {
        strncpy(settings.pause_bind, value, MAX_BIND_BYTES);
        settings.pause_bind[MAX_BIND_BYTES] = '\0';
        settings.keyboard_pause = false;
        settings.pause_button = mouse_button_from_label(value);
    } else if (strcmp(key, "macro_enabled") == 0) {
        settings.enabled = parse_bool(value, settings.enabled);
    } else if (strcmp(key, "profile_order") == 0) {
        profile_order_count = 0;
        const char *p = value;
        while (*p && profile_order_count < MAX_PROFILES) {
            if (*p == '"') {
                p++;
                const char *start = p;
                while (*p && *p != '"') p++;
                if (*p == '"') {
                    char id[32];
                    size_t len = p - start;
                    if (len < sizeof(id)) {
                        strncpy(id, start, len);
                        id[len] = '\0';
                        int idx = profile_index(id);
                        if (idx >= 0) {
                            profile_order_map[profile_order_count++] = idx;
                        }
                    }
                }
            } else {
                p++;
            }
        }
    }
    for (size_t index = 0; index < profile_count; ++index) {
        ProfileDefinition &profile = profiles[index];
        const char *field = nullptr;
        if (!profile_key_field(key, profile, field)) continue;
        if (strcmp(field, "bind") == 0) {
            strncpy(profile.activation_bind, value, MAX_BIND_BYTES);
            profile.activation_bind[MAX_BIND_BYTES] = '\0';
            profile.activation_button = mouse_button_from_label(value);
        }
        else if (strcmp(field, "sight") == 0) {
            const Sight sight = parse_sight(value);
            if (sight == SightNone || (profile.capabilities & sight_capability(sight)) != 0) profile.options.sight = sight;
        } else if (strcmp(field, "muzzle") == 0) {
            const Muzzle muzzle = parse_muzzle(value);
            if (muzzle == MuzzleNone || (profile.capabilities & muzzle_capability(muzzle)) != 0) profile.options.muzzle = muzzle;
        } else if (strcmp(field, "burst") == 0 &&
                   ((profile.capabilities & CAP_BURST_MODULE) != 0 ||
                    is_prototype17_profile(profile))) {
            profile.options.burst = parse_bool(value, profile.options.burst);
            // Burst and Gas Compression are alternative fire-control
            // modules in the source macro.  Never leave both active when a
            // parameter update arrives from an older client or a second client.
            if (profile.options.burst) profile.options.gas = false;
        } else if (strcmp(field, "firemode") == 0 &&
                   ((profile.capabilities & CAP_BURST_MODULE) != 0 ||
                    is_prototype17_profile(profile))) {
            // Prototype 17 exposes the physical burst module as a mode
            // selector.  Keep the legacy burst bit as the single execution
            // source of truth so older clients remain compatible.
            profile.options.burst = !is_single_fire_mode(value);
            if (profile.options.burst) profile.options.gas = false;
        } else if (strcmp(field, "gas") == 0 && (profile.capabilities & CAP_GAS_COMPRESSION) != 0) {
            profile.options.gas = parse_bool(value, profile.options.gas);
            if (profile.options.gas) profile.options.burst = false;
        } else if (strcmp(field, "extmag") == 0 && (profile.capabilities & CAP_EXTENDED_MAGS) != 0) {
            profile.options.extended_mags = parse_bool(value, profile.options.extended_mags);
        } else if (strcmp(field, "clicker") == 0 && profile.semi_auto) {
            profile.options.auto_clicker = parse_bool(value, profile.options.auto_clicker);
        } else if (strcmp(field, "burst_delay") == 0) {
            profile.options.burst_delay_multiplier = fminf(
                10.0f, fmaxf(0.5f, parse_float(value, profile.options.burst_delay_multiplier)));
        } else if (strcmp(field, "hipfire") == 0) {
            profile.options.hipfire_multiplier = fminf(3.0f, fmaxf(0.1f, parse_float(value, profile.options.hipfire_multiplier)));
        }
    }
    portEXIT_CRITICAL(&profile_runtime_mux);
    request_sequence_reset();
}

void profile_runtime_on_keyboard_binding(const char *bind, bool pressed) {
    if (bind == nullptr || *bind == '\0') return;
    int selected_profile = -1;
    bool reset_requested = false;
    portENTER_CRITICAL(&profile_runtime_mux);
    if (bind_matches(bind, settings.crouch_bind)) settings.keyboard_crouch = pressed;
    if (bind_matches(bind, settings.ads_bind)) settings.keyboard_ads = pressed;
    if (bind_matches(bind, settings.cycle_bind)) settings.keyboard_cycle = pressed;
    if (bind_matches(bind, settings.pause_bind)) {
        if (pressed && !settings.keyboard_pause) {
            settings.enabled = !settings.enabled;
            macro_enabled_changed = true;
            reset_requested = true;
        }
        settings.keyboard_pause = pressed;
    }
    if (pressed) {
        for (size_t index = 0; index < profile_count; ++index) {
            if (profiles[index].activation_bind[0] != '\0' && bind_matches(bind, profiles[index].activation_bind)) {
                selected_profile = static_cast<int>(index);
                break;
            }
        }
    }
    portEXIT_CRITICAL(&profile_runtime_mux);
    if (selected_profile >= 0) select_profile(selected_profile);
    if (reset_requested) request_sequence_reset();
}

void profile_runtime_on_mouse_report(uint8_t buttons, int8_t wheel) {
    const int previous_profile = active_profile_index();
    const uint8_t pressed = buttons & ~previous_buttons;
    if (settings.pause_button != 0 && (pressed & (1u << (settings.pause_button - 1u))) != 0) {
        settings.enabled = !settings.enabled;
        macro_enabled_changed = true;
        reset_sequence();
    }
    for (size_t index = 0; index < profile_count; ++index) {
        const uint8_t button = profiles[index].activation_button;
        if (button != 0 && (pressed & (1u << (button - 1u))) != 0) select_profile(static_cast<int>(index));
    }
    current_buttons = buttons;
    if ((pressed & 1u) != 0) {
        // Manual semi-auto mode is edge-driven: queue exactly one table point
        // for each physical LMB press, even when the user releases the button
        // before the 20 ms click-to-recoil phase has elapsed.
        ProfileDefinition profile{};
        if (copy_active_profile(active_profile_index(), &profile) &&
            profile.semi_auto && !profile.options.auto_clicker &&
            !profile.options.burst && should_stream() && !sequence_finished) {
            const uint16_t capacity = effective_shot_count(profile);
            const uint32_t queued = static_cast<uint32_t>(pending_semi_shots) + 1U;
            pending_semi_shots = static_cast<uint16_t>(
                queued > capacity ? capacity : queued);
        }
    }
    if ((settings.keyboard_cycle || (settings.cycle_button != 0 && is_pressed(settings.cycle_button))) && wheel != 0) {
        cycle_profile(wheel > 0 ? 1 : -1);
    }
    if (active_profile_index() != previous_profile) active_profile_changed = true;
    previous_buttons = buttons;
    if (!should_stream()) reset_sequence();
}

bool profile_runtime_take_due(int64_t now_us, int16_t *x, int16_t *y) {
    consume_sequence_reset();
    const uint32_t generation = profile_generation.load(std::memory_order_acquire);
    const int index = active_profile_index();
    if (x == nullptr || y == nullptr || !should_stream() || sequence_finished || index < 0) return false;
    if (generation != profile_generation.load(std::memory_order_acquire) || index != active_profile_index()) {
        reset_sequence();
        return false;
    }
    ProfileDefinition profile{};
    if (!copy_active_profile(index, &profile)) return false;
    const uint16_t max_shots = effective_shot_count(profile);
    const bool manual_semi = profile.semi_auto && !profile.options.auto_clicker &&
        !profile.options.burst;
    if (!sequence_started) {
        if (manual_semi && pending_semi_shots == 0) return false;
        const int64_t prepare_started_us = esp_timer_get_time();
        ++spray_sequence;
        const uint32_t seed = static_cast<uint32_t>(now_us) ^
            static_cast<uint32_t>(static_cast<uint64_t>(now_us) >> 32U) ^
            generation ^ (spray_sequence * 0x9E3779B9U);
        precompute_endpoint_offsets(max_shots, settings.humanizer_strength,
                                    seed, settings.humanizer_enabled,
                                    profile.semi_auto);
        const uint32_t prepare_elapsed_us = static_cast<uint32_t>(fmaxf(
            0.0f, static_cast<float>(esp_timer_get_time() - prepare_started_us)));
        randomization_prepare_last_us.store(
            prepare_elapsed_us, std::memory_order_release);
        const uint32_t previous_prepare_max =
            randomization_prepare_max_us.load(std::memory_order_relaxed);
        if (prepare_elapsed_us > previous_prepare_max) {
            randomization_prepare_max_us.store(
                prepare_elapsed_us, std::memory_order_release);
        }
        sequence_started = true;
        if (manual_semi) --pending_semi_shots;
        const int64_t click_offset = profile.semi_auto && profile.options.auto_clicker
            ? SEMI_AUTO_CLICK_TO_RECOIL_US
            : 5000;
        next_due_us = now_us + click_offset;
        return false;
    }
    if (now_us < next_due_us) return false;
    // If the synthetic Burst press has already ended, the queue is over from
    // the game's point of view. Never emit a delayed tail of shot 3 after
    // that edge. The normal path finishes the fitted segment before release;
    // this guard is a deterministic safety net for a late scheduler tick.
    if (profile.options.burst && shot_active && !synthetic_left_pressed &&
        ((bullet_index + 1U) % BURST_SHOTS_PER_QUEUE == 0U)) {
        sent_x = target_x;
        sent_y = target_y;
        shot_active = false;
        waiting_between_shots = true;
        burst_motion_blocked = true;
        next_due_us = now_us + 1000;
        return false;
    }
    // The final movement of a three-shot queue has already been emitted. Do
    // not advance to the next table point while Burst is waiting for its next
    // synthetic press/cooldown to finish.
    if (burst_motion_blocked) return false;
    const Stance stance = current_stance();
    if (waiting_between_shots) {
        // A Burst Module queue is complete after shot 3. Do not advance the
        // recoil table while the generated button is still held or while the
        // module cooldown is running; the next shot starts with the next
        // generated press instead of requiring another physical click.
        const bool burst_queue_boundary = profile.options.burst &&
            ((bullet_index + 1U) % BURST_SHOTS_PER_QUEUE == 0U);
        if (burst_queue_boundary) {
            if (synthetic_burst_last_press_us <= synthetic_burst_boundary_us) {
                next_due_us = now_us + 1000;
                return false;
            }
        }
        if (bullet_index + 1U >= max_shots) {
            sequence_finished = true;
            pending_semi_shots = 0;
            return false;
        }
        if (manual_semi) {
            if (pending_semi_shots == 0) {
                // Stay on this boundary until another physical click edge is
                // observed.  Holding LMB cannot advance a semi-auto table.
                next_due_us = now_us + 1000;
                return false;
            }
            --pending_semi_shots;
        }
        waiting_between_shots = false;
        ++bullet_index;
        shot_active = false;
    }
    if (!shot_active) prepare_shot(profile, stance, now_us);
    if (sequence_finished || !shot_active || smoothing_ticks_total == 0) return false;
    if (generation != profile_generation.load(std::memory_order_acquire) || index != active_profile_index()) {
        reset_sequence();
        return false;
    }
    const int64_t kinematic_started_us = esp_timer_get_time();
    const float progress = static_cast<float>(smoothing_tick) / static_cast<float>(smoothing_ticks_total);
    const KinematicPosition position = wind_mouse_segment_position(
        static_cast<float>(segment_start_x), static_cast<float>(segment_start_y),
        static_cast<float>(target_x), static_cast<float>(target_y),
        static_cast<float>(segment_start_velocity_x), static_cast<float>(segment_start_velocity_y),
        static_cast<float>(previous_delta_x), static_cast<float>(previous_delta_y),
        segment_wind_x, segment_wind_y,
        progress, settings.humanizer_enabled);
    const int32_t intended_x = round_kinematic(position.x);
    const int32_t intended_y = round_kinematic(position.y);
    const uint32_t kinematic_elapsed_us = static_cast<uint32_t>(
        fmaxf(0.0f, static_cast<float>(esp_timer_get_time() - kinematic_started_us)));
    kinematic_last_us.store(kinematic_elapsed_us, std::memory_order_release);
    const uint32_t previous_max = kinematic_max_us.load(std::memory_order_relaxed);
    if (kinematic_elapsed_us > previous_max) kinematic_max_us.store(kinematic_elapsed_us, std::memory_order_release);
    kinematic_total_ticks.fetch_add(1, std::memory_order_relaxed);
    if (kinematic_elapsed_us > 100u) kinematic_late_ticks.fetch_add(1, std::memory_order_relaxed);
    const int32_t delta_x = intended_x - sent_x;
    const int32_t delta_y = intended_y - sent_y;
    sent_x = intended_x;
    sent_y = intended_y;
    ++smoothing_tick;
    if (smoothing_tick > smoothing_ticks_total) {
        shot_active = false;
        waiting_between_shots = true;
        if (profile.options.burst &&
            ((bullet_index + 1U) % BURST_SHOTS_PER_QUEUE == 0U)) {
            burst_motion_blocked = true;
        }
        // Hold the SARA-style ST remainder after attack_ms.  The next point
        // starts on the original shot deadline, not immediately after the
        // final movement report.
        next_due_us = shot_deadline_us > now_us ? shot_deadline_us : now_us + 1000;
    } else {
        next_due_us = now_us + 1000;
    }
    if (generation != profile_generation.load(std::memory_order_acquire) || index != active_profile_index()) {
        reset_sequence();
        return false;
    }
    *x = static_cast<int16_t>(delta_x);
    *y = static_cast<int16_t>(delta_y);
    return true;
}

void profile_runtime_trace_enable(bool enabled) {
    portENTER_CRITICAL(&profile_runtime_mux);
    trace_enabled = enabled;
    if (!enabled) trace_capture_active = false;
    portEXIT_CRITICAL(&profile_runtime_mux);
}

void profile_runtime_trace_clear() {
    portENTER_CRITICAL(&profile_runtime_mux);
    trace_shot_start = 0;
    trace_shot_count = 0;
    trace_shot_dropped = 0;
    trace_output_count = 0;
    trace_output_transport_failures = 0;
    trace_physical_count = 0;
    trace_output_sum_x = 0;
    trace_output_sum_y = 0;
    trace_physical_sum_x = 0;
    trace_physical_sum_y = 0;
    trace_last_output_x = 0;
    trace_last_output_y = 0;
    trace_capture_active = false;
    portEXIT_CRITICAL(&profile_runtime_mux);
}

ProfileRuntimeTraceStats profile_runtime_trace_stats() {
    ProfileRuntimeTraceStats stats = {};
    portENTER_CRITICAL(&profile_runtime_mux);
    stats.enabled = trace_enabled;
    stats.shot_count = static_cast<uint32_t>(trace_shot_count);
    stats.shot_dropped = trace_shot_dropped;
    stats.output_count = trace_output_count;
    stats.output_transport_failures = trace_output_transport_failures;
    stats.physical_count = trace_physical_count;
    stats.output_sum_x = trace_output_sum_x;
    stats.output_sum_y = trace_output_sum_y;
    stats.physical_sum_x = trace_physical_sum_x;
    stats.physical_sum_y = trace_physical_sum_y;
    stats.last_output_x = trace_last_output_x;
    stats.last_output_y = trace_last_output_y;
    portEXIT_CRITICAL(&profile_runtime_mux);
    return stats;
}

size_t profile_runtime_trace_shot_count() {
    portENTER_CRITICAL(&profile_runtime_mux);
    const size_t count = trace_shot_count;
    portEXIT_CRITICAL(&profile_runtime_mux);
    return count;
}

bool profile_runtime_trace_shot_at(size_t index, ProfileRuntimeTraceShot *output) {
    if (output == nullptr) return false;
    portENTER_CRITICAL(&profile_runtime_mux);
    if (index >= trace_shot_count) {
        portEXIT_CRITICAL(&profile_runtime_mux);
        return false;
    }
    const size_t slot = (trace_shot_start + index) % TRACE_SHOT_CAPACITY;
    *output = trace_shots[slot];
    portEXIT_CRITICAL(&profile_runtime_mux);
    return true;
}

void profile_runtime_trace_record_output(int64_t now_us, int16_t x, int16_t y,
                                         bool transport_ok) {
    portENTER_CRITICAL(&profile_runtime_mux);
    if (trace_enabled && trace_capture_active) {
        ++trace_output_count;
        trace_output_sum_x += x;
        trace_output_sum_y += y;
        trace_last_output_x = x;
        trace_last_output_y = y;
        if (!transport_ok) ++trace_output_transport_failures;
    }
    (void)now_us;
    portEXIT_CRITICAL(&profile_runtime_mux);
}

void profile_runtime_trace_update_capture_window(uint8_t buttons) {
    const bool combo_pressed = (buttons & 0x03u) == 0x03u;
    portENTER_CRITICAL(&profile_runtime_mux);
    if (!trace_enabled) {
        trace_capture_active = false;
    } else if (combo_pressed) {
        if (!trace_capture_active) {
            trace_shot_start = 0;
            trace_shot_count = 0;
            trace_shot_dropped = 0;
            trace_output_count = 0;
            trace_output_transport_failures = 0;
            trace_physical_count = 0;
            trace_output_sum_x = 0;
            trace_output_sum_y = 0;
            trace_physical_sum_x = 0;
            trace_physical_sum_y = 0;
            trace_last_output_x = 0;
            trace_last_output_y = 0;
            trace_capture_active = true;
        }
    } else {
        trace_capture_active = false;
    }
    portEXIT_CRITICAL(&profile_runtime_mux);
}

void profile_runtime_trace_record_physical(int64_t now_us, int16_t x, int16_t y) {
    portENTER_CRITICAL(&profile_runtime_mux);
    if (trace_enabled && trace_capture_active) {
        ++trace_physical_count;
        trace_physical_sum_x += x;
        trace_physical_sum_y += y;
    }
    (void)now_us;
    portEXIT_CRITICAL(&profile_runtime_mux);
}
