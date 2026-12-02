// PM1 state protocol compatible with the desktop application's existing
// ESP32 firmware. Archives live transactionally in two LittleFS slots; hot
// parameters live in small game-scoped LittleFS files for low-latency updates.

#include "state_protocol.hpp"
#include "profile_runtime.hpp"
#include "apex_runtime.hpp"
#include "apex_parameters.h"
#include "protocol_transaction_owner.h"
#include "gamepad_store.hpp"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <atomic>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "esp_err.h"
#include "esp_log.h"
#include "esp_littlefs.h"
#include "mbedtls/base64.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "cJSON.h"
}

namespace {

constexpr const char *TAG = "pm1";
constexpr size_t CMD_BUFFER_SIZE = 384;
constexpr size_t PM1_MAX_DECODED_CHUNK = 180;
constexpr const char *MOUNT_POINT = "/littlefs";
constexpr const char *PARTITION_LABEL = "spiffs";
constexpr const char *SLOT_A_PATH = "/littlefs/pm-state-a.json";
constexpr const char *SLOT_B_PATH = "/littlefs/pm-state-b.json";
constexpr const char *FIRMWARE_SLOT_A_PATH = "/littlefs/profile-fw-a.pmfw";
constexpr const char *FIRMWARE_SLOT_B_PATH = "/littlefs/profile-fw-b.pmfw";
constexpr const char *RUST_SLOT_A_PATH = "/littlefs/pm-state-rust-a.json";
constexpr const char *RUST_SLOT_B_PATH = "/littlefs/pm-state-rust-b.json";
constexpr const char *APEX_SLOT_A_PATH = "/littlefs/pm-state-apex-a.json";
constexpr const char *APEX_SLOT_B_PATH = "/littlefs/pm-state-apex-b.json";
constexpr const char *RUST_FIRMWARE_SLOT_A_PATH = "/littlefs/profile-fw-rust-a.pmfw";
constexpr const char *RUST_FIRMWARE_SLOT_B_PATH = "/littlefs/profile-fw-rust-b.pmfw";
constexpr const char *APEX_FIRMWARE_SLOT_A_PATH = "/littlefs/profile-fw-apex-a.pmfw";
constexpr const char *APEX_FIRMWARE_SLOT_B_PATH = "/littlefs/profile-fw-apex-b.pmfw";
constexpr const char *NVS_NAMESPACE = "periphmgr";
constexpr size_t PARAM_KEY_MAX_LEN = 48;
constexpr size_t PARAM_VALUE_MAX_LEN = 512;
// Hot values are read repeatedly during boot, archive restore, and PM1 L
// requests. Keep a compact cache of the common short values populated by the
// normal runtime-parameter load; long values transparently fall back to their
// individual files and therefore never consume a large fixed buffer.
constexpr size_t HOT_PARAMETER_CACHE_CAPACITY = 224;
constexpr size_t HOT_PARAMETER_CACHE_VALUE_MAX = 128;
constexpr size_t EVENT_RING_DEPTH = 32;
constexpr size_t EVENT_LINE_MAX = 1024;
constexpr uint32_t EVENT_RETRY_MS = 200;
constexpr size_t PENDING_HOT_COMMIT_DEPTH = 32;
constexpr size_t BIND_LABEL_MAX_LEN = 48;
constexpr const char *GLOBAL_PARAMETER_GAME = "global";
constexpr const char *GAMEPAD_USB_TOGGLE_BIND_KEY =
    "gamepad_usb_toggle_bind";
constexpr const char *DEFAULT_GAMEPAD_USB_TOGGLE_BIND = "F8";
constexpr const char *JOYSTICK_ENABLED_KEY = "joystick_enabled";
constexpr const char *DEFAULT_JOYSTICK_ENABLED = "1";
// Opaque wire opcode table. Meanings exist only in controller/client source.
constexpr char OP_EVENT_SUBSCRIBE[] = "QS";
constexpr char OP_EVENT_UNSUBSCRIBE[] = "QW";
constexpr char OP_EVENT_ACK[] = "QX";
constexpr char OP_BIND_CAPTURE_START[] = "ZD";
constexpr char OP_BIND_CAPTURE_CANCEL[] = "ZF";
constexpr char OP_GAMEPAD_SNAPSHOT[] = "ZJ";
constexpr char OP_GAMEPAD_MUTATE[] = "ZK";
constexpr char OP_CONTEXT_SELECT[] = "RT";
constexpr char OP_INPUT_MODE_SELECT[] = "RV";
constexpr char OP_KINEMATIC_BENCH[] = "WK";
constexpr char EVENT_BIND_CAPTURE[] = "ZG";
constexpr char EVENT_GAMEPAD_MAPPING[] = "ZL";
constexpr uint32_t CAPTURE_TIMEOUT_MS = 15000;

const char *const PARAM_KEYS[] = {
    "sensitivity", "ads_sensitivity", "fov", "crouch_enabled", "crouch_bind",
    "humanizer_enabled", "humanizer_strength", "cycle_bind", "toggle_bind",
    "macro_enabled", "ads_only", "ads_bind", "active_weapon", "profile_order", "profile_names",
    "hipfire_en", "stp_crouch", "stp_stand", nullptr,
};
const char *const WEAPON_NAMES[] = {
    "AK47", "LR300", "MP5A4", "THOMPSON", "Custom_SMG", "T1_SMG", "HMLMG", "M249", "SAR",
    "M39", "P250", "M92", "PROTOTYPE_17", "PYTHON", "REVOLVER", "MINIGUN", "SKS", nullptr,
};
const char *const WEAPON_FIELDS[] = {
    "bind", "sight", "muzzle", "burst", "gas", "extmag", "laser", "target", "clicker", "hipfire", "sil", "boost", "firemode", "burst_delay", nullptr,
};

enum class UploadState : uint8_t { Idle, Receiving };

nvs_handle_t preferences = 0;
bool storage_ready = false;
UploadState upload_state = UploadState::Idle;
pm_transaction_owner_t upload_owner = PM_TRANSACTION_OWNER_INIT;
FILE *upload_file = nullptr;
char upload_slot = 'a';
uint32_t upload_expected_length = 0;
uint32_t upload_expected_crc = 0;
uint32_t upload_received = 0;
UploadState firmware_upload_state = UploadState::Idle;
pm_transaction_owner_t firmware_upload_owner = PM_TRANSACTION_OWNER_INIT;
FILE *firmware_upload_file = nullptr;
char firmware_upload_slot = 'a';
uint32_t firmware_upload_expected_length = 0;
uint32_t firmware_upload_expected_crc = 0;
uint32_t firmware_upload_received = 0;
LegacyMotionCallback legacy_motion = nullptr;
ProtocolOutputCallback protocol_output = nullptr;
StateProtocolRoute current_route = StateProtocolRoute::DirectUart;
std::atomic<uint32_t> route_generations[STATE_PROTOCOL_ROUTE_COUNT] = {};
std::atomic<bool> route_stream_active[STATE_PROTOCOL_ROUTE_COUNT] = {};
StateProtocolRoute command_route = StateProtocolRoute::DirectUart;
uint32_t command_generation = 0;

static_assert(STATE_PROTOCOL_ROUTE_COUNT == PM_TRANSACTION_ROUTE_COUNT,
              "transaction owner route count must match state protocol routes");

struct EventRecord {
    uint32_t sequence = 0;
    size_t length = 0;
    char line[EVENT_LINE_MAX] = {};
};

struct HotParameterCacheEntry {
    bool valid = false;
    char key[PARAM_KEY_MAX_LEN + 1] = {};
    char value[HOT_PARAMETER_CACHE_VALUE_MAX + 1] = {};
};

struct EventSubscriber {
    bool active = false;
    ProtocolOutputCallback output = nullptr;
    uint32_t acknowledged = 0;
    uint32_t in_flight = 0;
    uint32_t last_sent_ms = 0;
    bool needs_snapshot = false;
};

struct BindCaptureState {
    bool armed = false;
    uint32_t token = 0;
};

struct GamepadCaptureState {
    bool active = false;
    StateProtocolRoute route = StateProtocolRoute::DirectUart;
    uint32_t token = 0;
    uint8_t target = 0;
    uint32_t deadline_ms = 0;
};

struct PendingGamepadCaptureEvent {
    bool valid = false;
    StateProtocolRoute route = StateProtocolRoute::DirectUart;
    uint32_t token = 0;
    uint16_t source = 0;
    uint8_t target = 0;
};

struct PendingBindEvent {
    bool valid = false;
    uint32_t token = 0;
    uint8_t usage = 0;
    uint8_t route = 0;
    char label[BIND_LABEL_MAX_LEN + 1] = {};
};

EventSubscriber event_subscribers[STATE_PROTOCOL_ROUTE_COUNT] = {};
ProtocolOutputCallback event_outputs[STATE_PROTOCOL_ROUTE_COUNT] = {};
BindCaptureState bind_captures[STATE_PROTOCOL_ROUTE_COUNT] = {};
PendingBindEvent pending_bind_events[STATE_PROTOCOL_ROUTE_COUNT] = {};
GamepadCaptureState gamepad_capture = {};
PendingGamepadCaptureEvent pending_gamepad_capture_event = {};
EventRecord event_ring[EVENT_RING_DEPTH] = {};
size_t event_ring_head = 0;
size_t event_ring_count = 0;
uint32_t event_sequence = 0;
uint32_t event_boot_id = 0;
portMUX_TYPE event_mux = portMUX_INITIALIZER_UNLOCKED;
bool runtime_event_dirty = false;
bool parameter_event_dirty = false;
bool metadata_event_dirty = false;
bool host_event_dirty = false;
bool mapping_event_dirty = false;
char pending_metadata_changed[32] = {};
char pending_parameter_key[PARAM_KEY_MAX_LEN + 1] = {};
char pending_parameter_value[PARAM_VALUE_MAX_LEN + 1] = {};
bool last_runtime_valid = false;
bool last_runtime_enabled = true;
bool last_runtime_streaming = false;
bool last_runtime_crouching = false;
bool last_runtime_keyboard_crouch = false;
bool last_runtime_keyboard_ads = false;
char last_runtime_profile[64] = {};
char active_game[8] = "RUST";
bool input_mode_joystick = false;
state_protocol_input_mode_apply_fn input_mode_apply_callback = nullptr;
void *input_mode_apply_context = nullptr;
state_protocol_gamepad_mapping_apply_fn mapping_apply_callback = nullptr;
void *mapping_apply_context = nullptr;
state_protocol_gamepad_usb_bind_apply_fn gamepad_usb_bind_apply_callback = nullptr;
void *gamepad_usb_bind_apply_context = nullptr;
state_protocol_joystick_enabled_apply_fn joystick_enabled_apply_callback = nullptr;
bool pending_joystick_enabled = true;
char gamepad_usb_toggle_bind[BIND_LABEL_MAX_LEN + 1] = "F8";
pm_gamepad_mapping_t confirmed_gamepad_mapping = {};

cJSON *load_and_validate_archive(const char *path,
                                 pm_gamepad_mapping_t &mapping,
                                 uint32_t &version);
bool inject_confirmed_mapping(cJSON *root);
char last_runtime_game[8] = {};
bool last_runtime_input_mode_joystick = false;
ApexRuntimeSnapshot last_apex_snapshot = {};
bool last_apex_snapshot_valid = false;
bool last_apex_input_mode_joystick = false;

// These values are deliberately coalesced.  A profile bind can generate a
// burst of HID reports while the user is testing it; committing each report
// synchronously in the USB callback stalls the HID host and loses the next
// click.  The latest value is copied and committed by the mouse task below.
portMUX_TYPE runtime_persist_mux = portMUX_INITIALIZER_UNLOCKED;
bool pending_macro_enabled_valid = false;
bool pending_macro_enabled = true;
bool pending_active_profile_valid = false;
char pending_active_profile[64] = {};
bool pending_input_mode_valid = false;
bool pending_input_mode_joystick = false;
struct PendingHotCommit {
    bool valid = false;
    char game[8] = {};
    char key[PARAM_KEY_MAX_LEN + 1] = {};
    char value[PARAM_VALUE_MAX_LEN + 1] = {};
};
PendingHotCommit pending_hot_commits[PENDING_HOT_COMMIT_DEPTH] = {};
void schedule_hot_parameter_commit(const char *key, const char *value);
void schedule_hot_parameter_commit_for_game(const char *game,
                                            const char *key,
                                            const char *value);
void flush_pending_hot_parameter_commits();
HotParameterCacheEntry hot_parameter_cache[HOT_PARAMETER_CACHE_CAPACITY] = {};
char hot_parameter_cache_game[8] = {};
portMUX_TYPE profile_reload_mux = portMUX_INITIALIZER_UNLOCKED;
bool profile_reload_pending = false;
bool profile_reload_in_progress = false;

void schedule_profile_reload()
{
    portENTER_CRITICAL(&profile_reload_mux);
    profile_reload_pending = true;
    portEXIT_CRITICAL(&profile_reload_mux);
}

bool begin_profile_reload()
{
    bool pending = false;
    portENTER_CRITICAL(&profile_reload_mux);
    pending = profile_reload_pending;
    if (pending) {
        profile_reload_pending = false;
        profile_reload_in_progress = true;
    }
    portEXIT_CRITICAL(&profile_reload_mux);
    return pending;
}

void finish_profile_reload()
{
    portENTER_CRITICAL(&profile_reload_mux);
    profile_reload_in_progress = false;
    portEXIT_CRITICAL(&profile_reload_mux);
}

bool profile_reload_blocks_events()
{
    bool blocked = false;
    portENTER_CRITICAL(&profile_reload_mux);
    blocked = profile_reload_pending || profile_reload_in_progress;
    portEXIT_CRITICAL(&profile_reload_mux);
    return blocked;
}

void protocol_print(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    // USBH STATUS includes both USB-host health and BLE transport metrics.
    // Keep enough room for the complete line plus its newline: truncating the
    // newline leaves every PM1 client waiting forever and desynchronizes the
    // following command. This remains a fixed stack buffer—no heap work is
    // introduced on the physical HID/event path.
    char output[1280] = {};
    const int written = vsnprintf(output, sizeof(output), format, arguments);
    va_end(arguments);
    if (written <= 0) {
        return;
    }
    const size_t length = static_cast<size_t>(written >= static_cast<int>(sizeof(output))
        ? sizeof(output) - 1 : written);
    if (protocol_output != nullptr) {
        protocol_output(reinterpret_cast<const uint8_t *>(output), length);
    } else {
        ESP_LOGW(TAG, "PM1 response dropped: no RP2040 transport");
    }
}

size_t route_index(StateProtocolRoute route) {
    const size_t index = static_cast<size_t>(route);
    return index < STATE_PROTOCOL_ROUTE_COUNT ? index : 0u;
}

uint8_t route_id(StateProtocolRoute route) {
    return static_cast<uint8_t>(route);
}

void encode_event_field(const char *value, char *output, size_t output_size)
{
    if (value == nullptr || output == nullptr || output_size == 0) return;
    size_t written = 0;
    const size_t input_length = strlen(value);
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char *>(output), output_size - 1, &written,
                              reinterpret_cast<const unsigned char *>(value), input_length) != 0) {
        output[0] = '\0';
        return;
    }
    output[written] = '\0';
}

uint32_t mapping_crc32(const uint8_t *bytes, size_t length)
{
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < length; ++index) {
        crc ^= bytes[index];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^
                  (UINT32_C(0xedb88320) &
                   static_cast<uint32_t>(-static_cast<int32_t>(crc & 1U)));
        }
    }
    return ~crc;
}

bool encode_gamepad_mapping(const pm_gamepad_mapping_t &mapping,
                            char *encoded, size_t encoded_capacity,
                            uint32_t &crc)
{
    uint8_t bytes[PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE] = {};
    const size_t length = pm_gamepad_mapping_encode(
        &mapping, bytes, sizeof(bytes));
    if (length == 0 || encoded == nullptr || encoded_capacity == 0) {
        return false;
    }
    size_t encoded_length = 0;
    if (mbedtls_base64_encode(
            reinterpret_cast<unsigned char *>(encoded),
            encoded_capacity - 1, &encoded_length, bytes, length) != 0 ||
        encoded_length >= encoded_capacity) {
        return false;
    }
    encoded[encoded_length] = '\0';
    crc = mapping_crc32(bytes, length);
    return true;
}

EventSubscriber &subscriber_for(StateProtocolRoute route) {
    return event_subscribers[route_index(route)];
}

bool command_route_cancelled()
{
    return route_generations[route_index(command_route)].load(std::memory_order_acquire) != command_generation;
}

bool any_command_stream_active()
{
    for (size_t index = 0; index < STATE_PROTOCOL_ROUTE_COUNT; ++index) {
        if (route_stream_active[index].load(std::memory_order_acquire)) return true;
    }
    return false;
}

const EventRecord *find_event(uint32_t sequence) {
    for (size_t offset = 0; offset < event_ring_count; ++offset) {
        const size_t index = (event_ring_head + offset) % EVENT_RING_DEPTH;
        if (event_ring[index].sequence == sequence) return &event_ring[index];
    }
    return nullptr;
}

void pump_subscriber(StateProtocolRoute route)
{
    if (route_stream_active[route_index(route)].load(std::memory_order_acquire)) return;
    EventSubscriber &subscriber = subscriber_for(route);
    if (!subscriber.active || subscriber.output == nullptr) return;

    EventRecord record = {};
    bool should_send = false;
    portENTER_CRITICAL(&event_mux);
    const uint32_t now = esp_log_timestamp();
    if (subscriber.in_flight != 0) {
        const EventRecord *pending = find_event(subscriber.in_flight);
        if (pending == nullptr) {
            subscriber.in_flight = 0;
            subscriber.needs_snapshot = true;
        } else if (now - subscriber.last_sent_ms >= EVENT_RETRY_MS) {
            record = *pending;
            subscriber.last_sent_ms = now;
            should_send = true;
        }
    } else if (subscriber.needs_snapshot) {
        // The normal history is no longer complete for this route.  Prefer
        // the newest explicit runtime snapshot and do not replay a partial
        // archive of stale fragments first.
        for (size_t offset = event_ring_count; offset > 0; --offset) {
            const size_t index = (event_ring_head + offset - 1) % EVENT_RING_DEPTH;
            if (strstr(event_ring[index].line, " mode=snapshot ") != nullptr) {
                record = event_ring[index];
                subscriber.in_flight = record.sequence;
                subscriber.last_sent_ms = now;
                subscriber.needs_snapshot = false;
                should_send = true;
                break;
            }
        }
        if (!should_send) {
            // state_protocol_flush_events() will create the snapshot on its
            // next pass.  Mark the cursor at the current tail so old events
            // cannot be emitted once the snapshot is appended.
            subscriber.acknowledged = event_sequence;
        }
    } else {
        for (size_t offset = 0; offset < event_ring_count; ++offset) {
            const size_t index = (event_ring_head + offset) % EVENT_RING_DEPTH;
            if (event_ring[index].sequence > subscriber.acknowledged) {
                record = event_ring[index];
                subscriber.in_flight = record.sequence;
                subscriber.last_sent_ms = now;
                should_send = true;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&event_mux);

    if (should_send) {
        subscriber.output(reinterpret_cast<const uint8_t *>(record.line), record.length);
    }
}

void append_event_line(const char *line, size_t length)
{
    if (line == nullptr || length == 0 || length >= EVENT_LINE_MAX) return;
    portENTER_CRITICAL(&event_mux);
    if (event_ring_count == EVENT_RING_DEPTH) {
        event_ring_head = (event_ring_head + 1) % EVENT_RING_DEPTH;
        --event_ring_count;
        for (auto &subscriber : event_subscribers) {
            if (subscriber.active && subscriber.acknowledged + 1 < event_ring[event_ring_head].sequence) {
                subscriber.needs_snapshot = true;
                subscriber.in_flight = 0;
            }
        }
    }
    const size_t index = (event_ring_head + event_ring_count) % EVENT_RING_DEPTH;
    EventRecord &record = event_ring[index];
    record.sequence = ++event_sequence;
    record.length = length;
    memcpy(record.line, line, length);
    record.line[length] = '\0';
    ++event_ring_count;
    portEXIT_CRITICAL(&event_mux);

    for (size_t index = 0; index < STATE_PROTOCOL_ROUTE_COUNT; ++index) {
        pump_subscriber(static_cast<StateProtocolRoute>(index));
    }
}

void emit_runtime_event(bool snapshot)
{
    if (active_game[0] == 'A') {
        ApexRuntimeSnapshot apex = last_apex_snapshot;
        const bool changed = apex_runtime_take_runtime_change(&apex);
        const bool input_changed = !last_apex_snapshot_valid ||
            input_mode_joystick != last_apex_input_mode_joystick;
        if (!snapshot && !changed && !input_changed) return;
        if (changed) {
            last_apex_snapshot = apex;
            last_apex_snapshot_valid = true;
        }
        if (!last_apex_snapshot_valid) return;
        const ApexRuntimeSnapshot &current = last_apex_snapshot;
        char line[EVENT_LINE_MAX] = {};
        const int written = snprintf(line, sizeof(line),
            "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32 " type=runtime mode=%s ctx=1 input=%s enabled=1 streaming=0 active_b64= crouch=0 k_crouch=0 k_ads=0 phase=%u jitter=%u armor_armed=%u lmb=%u rmb=%u shift=%u e=%u space=%u w=%u keys_released=%u\n",
            event_boot_id, event_sequence + 1, snapshot ? "snapshot" : "change",
            input_mode_joystick ? "joystick" : "mouse", current.phase, current.jitter_active ? 1u : 0u, current.armor_armed ? 1u : 0u,
            current.lmb ? 1u : 0u, current.rmb ? 1u : 0u, current.shift ? 1u : 0u,
            current.e ? 1u : 0u, current.space ? 1u : 0u, current.w ? 1u : 0u,
            current.keys_released ? 1u : 0u);
        if (written > 0 && static_cast<size_t>(written) < sizeof(line)) append_event_line(line, static_cast<size_t>(written));
        last_apex_input_mode_joystick = input_mode_joystick;
        return;
    }
    const bool enabled = profile_runtime_macro_enabled();
    const bool streaming = profile_runtime_is_streaming();
    const bool crouching = profile_runtime_is_crouching();
    const bool keyboard_crouch = profile_runtime_keyboard_crouch();
    const bool keyboard_ads = profile_runtime_keyboard_ads();
    const char *active_profile = profile_runtime_active_profile();
    if (!snapshot && last_runtime_valid && enabled == last_runtime_enabled && streaming == last_runtime_streaming &&
        crouching == last_runtime_crouching && keyboard_crouch == last_runtime_keyboard_crouch &&
        keyboard_ads == last_runtime_keyboard_ads && strcmp(active_profile, last_runtime_profile) == 0 &&
        strcmp(active_game, last_runtime_game) == 0 && input_mode_joystick == last_runtime_input_mode_joystick) {
        return;
    }
    char active_b64[128] = {};
    encode_event_field(active_profile, active_b64, sizeof(active_b64));
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(line, sizeof(line),
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32 " type=runtime mode=%s ctx=%u game=%s input=%s enabled=%u streaming=%u active_b64=%s crouch=%u k_crouch=%u k_ads=%u\n",
        event_boot_id, event_sequence + 1, snapshot ? "snapshot" : "change",
        active_game[0] == 'A' ? 1u : 0u,
        active_game[0] == 'A' ? "apex" : "rust", input_mode_joystick ? "joystick" : "mouse",
        enabled ? 1u : 0u, streaming ? 1u : 0u, active_b64, crouching ? 1u : 0u, keyboard_crouch ? 1u : 0u,
        keyboard_ads ? 1u : 0u);
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) append_event_line(line, static_cast<size_t>(written));
    last_runtime_valid = true;
    last_runtime_enabled = enabled;
    last_runtime_streaming = streaming;
    last_runtime_crouching = crouching;
    last_runtime_keyboard_crouch = keyboard_crouch;
    last_runtime_keyboard_ads = keyboard_ads;
    strncpy(last_runtime_profile, active_profile, sizeof(last_runtime_profile) - 1);
    last_runtime_profile[sizeof(last_runtime_profile) - 1] = '\0';
    strncpy(last_runtime_game, active_game, sizeof(last_runtime_game) - 1);
    last_runtime_game[sizeof(last_runtime_game) - 1] = '\0';
    last_runtime_input_mode_joystick = input_mode_joystick;
}

void emit_parameter_event(const char *key, const char *value)
{
    char key_b64[128] = {};
    char value_b64[768] = {};
    encode_event_field(key, key_b64, sizeof(key_b64));
    encode_event_field(value, value_b64, sizeof(value_b64));
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(line, sizeof(line),
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32 " type=param ctx=%u key_b64=%s value_b64=%s\n",
        event_boot_id, event_sequence + 1, active_game[0] == 'A' ? 1u : 0u,
        key_b64, value_b64);
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) append_event_line(line, static_cast<size_t>(written));
}

void emit_bind_capture_event(const PendingBindEvent &event)
{
    char label_b64[128] = {};
    encode_event_field(event.label, label_b64, sizeof(label_b64));
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(line, sizeof(line),
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32
        " type=%s a=%" PRIu32 " b=%u c=%u d=%s\n",
        event_boot_id, event_sequence + 1, EVENT_BIND_CAPTURE, event.token, event.usage,
        event.route, label_b64);
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) {
        append_event_line(line, static_cast<size_t>(written));
    }
}

void emit_gamepad_capture_event(const PendingGamepadCaptureEvent &event)
{
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(
        line, sizeof(line),
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32
        " type=%s a=%" PRIu32 " b=%u c=%u d=\n",
        event_boot_id, event_sequence + 1, EVENT_BIND_CAPTURE,
        event.token, static_cast<unsigned>(event.source),
        static_cast<unsigned>(event.target));
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) {
        append_event_line(line, static_cast<size_t>(written));
    }
}

void emit_gamepad_mapping_event()
{
    pm_gamepad_mapping_t mapping = {};
    portENTER_CRITICAL(&event_mux);
    mapping = confirmed_gamepad_mapping;
    portEXIT_CRITICAL(&event_mux);
    char encoded[4 * ((PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE + 2) / 3) + 1] = {};
    uint32_t crc = 0;
    if (!encode_gamepad_mapping(mapping, encoded, sizeof(encoded), crc)) return;
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(
        line, sizeof(line),
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32
        " type=%s a=%" PRIu32 " b=%" PRIu32 " d=%s\n",
        event_boot_id, event_sequence + 1, EVENT_GAMEPAD_MAPPING,
        mapping.revision, crc, encoded);
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) {
        append_event_line(line, static_cast<size_t>(written));
    }
}

void emit_metadata_event(const char *changed)
{
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(line, sizeof(line),
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32 " type=metadata changed=%s ctx=%u game=%s input=%s\n",
        event_boot_id, event_sequence + 1, changed == nullptr ? "unknown" : changed,
        active_game[0] == 'A' ? 1u : 0u,
        active_game[0] == 'A' ? "apex" : "rust", input_mode_joystick ? "joystick" : "mouse");
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) append_event_line(line, static_cast<size_t>(written));
}

void emit_host_event()
{
    const HostBridgeStatus status = host_bridge_status();
    char line[EVENT_LINE_MAX] = {};
    const int written = snprintf(line, sizeof(line),
        // Unsolicited host state is latency-sensitive and consumed by the UI.
        // Keep high-volume counters in the on-demand H diagnostic response;
        // streaming that full line delays ACKs and used to exceed the bridge's
        // all-or-nothing fragment window.
        "PM1 EVENT boot=%" PRIu32 " seq=%" PRIu32 " type=host ready=%u active=%u addr=%u iface=%u buttons=%u events=%" PRIu32
        " kbd_active=%u kbd_addr=%u kbd_iface=%u kbd_reports=%" PRIu32 " kbd_sources=%u"
        " heap_int=%" PRIu32 " heap_int_largest=%" PRIu32 " heap_dma=%" PRIu32 " heap_ext=%" PRIu32
        " ble_radio=%u ble_sync=%u ble_adv=%u ble_conn=%u ble_auth=%u ble_owner=%u ble_window=%u"
        " reset_reason=%" PRIu32 "\n",
        event_boot_id, event_sequence + 1, status.ready ? 1u : 0u, status.mouse_active ? 1u : 0u,
        status.address, status.interface_number, status.button_count, status.event_count,
        status.keyboard_active ? 1u : 0u, status.keyboard_address,
        status.keyboard_interface_number, status.keyboard_report_count,
        status.keyboard_source_count, status.internal_heap_bytes,
        status.largest_internal_block_bytes, status.dma_heap_bytes,
        status.external_heap_bytes,
        status.ble_radio_running ? 1u : 0u,
        status.ble_host_synced ? 1u : 0u,
        status.ble_advertising ? 1u : 0u,
        status.ble_connected ? 1u : 0u,
        status.ble_authorized ? 1u : 0u,
        status.ble_owner_present ? 1u : 0u,
        status.ble_pairing_window_open ? 1u : 0u,
        status.reset_reason);
    if (written > 0 && static_cast<size_t>(written) < sizeof(line)) append_event_line(line, static_cast<size_t>(written));
}

void send_error(const char *code, const char *detail)
{
    protocol_print("PM1 ERROR %s %s\n", code, detail);
}

void skip_spaces(char *&value)
{
    while (*value == ' ' || *value == '\t') {
        ++value;
    }
}

bool parse_uint32(char *&value, uint32_t &output)
{
    skip_spaces(value);
    if (*value < '0' || *value > '9') {
        return false;
    }
    char *end = nullptr;
    const unsigned long parsed = strtoul(value, &end, 10);
    if (end == value || parsed > UINT32_MAX) {
        return false;
    }
    value = end;
    output = static_cast<uint32_t>(parsed);
    return true;
}

bool active_game_is_apex() { return active_game[0] == 'A'; }

const char *path_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? APEX_SLOT_B_PATH : APEX_SLOT_A_PATH;
    return slot == 'b' ? RUST_SLOT_B_PATH : RUST_SLOT_A_PATH;
}

const char *length_key_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? "apex_b_len" : "apex_a_len";
    return slot == 'b' ? "rust_b_len" : "rust_a_len";
}

const char *crc_key_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? "apex_b_crc" : "apex_a_crc";
    return slot == 'b' ? "rust_b_crc" : "rust_a_crc";
}

const char *version_key_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? "apex_b_ver" : "apex_a_ver";
    return slot == 'b' ? "rust_b_ver" : "rust_a_ver";
}

const char *active_archive_key() { return active_game_is_apex() ? "active_apex" : "active_rust"; }

const char *firmware_path_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? APEX_FIRMWARE_SLOT_B_PATH : APEX_FIRMWARE_SLOT_A_PATH;
    return slot == 'b' ? RUST_FIRMWARE_SLOT_B_PATH : RUST_FIRMWARE_SLOT_A_PATH;
}

const char *firmware_length_key_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? "fw_apex_b_len" : "fw_apex_a_len";
    return slot == 'b' ? "fw_rust_b_len" : "fw_rust_a_len";
}

const char *firmware_crc_key_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? "fw_apex_b_crc" : "fw_apex_a_crc";
    return slot == 'b' ? "fw_rust_b_crc" : "fw_rust_a_crc";
}

const char *firmware_version_key_for_slot(char slot)
{
    if (active_game_is_apex()) return slot == 'b' ? "fw_apex_b_ver" : "fw_apex_a_ver";
    return slot == 'b' ? "fw_rust_b_ver" : "fw_rust_a_ver";
}

const char *active_firmware_key() { return active_game_is_apex() ? "fw_active_apex" : "fw_active_rust"; }

static void map_nvs_key(const char *key, char *mapped, size_t max_len)
{
    const size_t len = strlen(key);
    if (len <= 15) {
        strncpy(mapped, key, max_len - 1);
        mapped[max_len - 1] = '\0';
        return;
    }
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        hash = (hash ^ static_cast<uint8_t>(key[i])) * 16777619u;
    }
    snprintf(mapped, max_len, "%.9s_%05x", key, (unsigned)(hash & 0xFFFFF));
}

bool nvs_string(const char *key, char *output, size_t output_size)
{
    char mkey[16] = {};
    map_nvs_key(key, mkey, sizeof(mkey));
    size_t length = output_size;
    return nvs_get_str(preferences, mkey, output, &length) == ESP_OK;
}

bool nvs_has_string(const char *key)
{
    char mkey[16] = {};
    map_nvs_key(key, mkey, sizeof(mkey));
    size_t length = 0;
    return nvs_get_str(preferences, mkey, nullptr, &length) == ESP_OK;
}

void nvs_game_key(const char *base, const char *game, char *output, size_t output_size)
{
    if (output == nullptr || output_size == 0) return;
    snprintf(output, output_size, "%s_%s", base == nullptr ? "param" : base, game == nullptr ? "rust" : game);
}

void hot_parameter_path_for_game(const char *game, const char *base, char *output, size_t output_size)
{
    if (output == nullptr || output_size == 0) return;
    snprintf(output, output_size, "%s/pm-hot-%s-%s.cfg", MOUNT_POINT,
             game == nullptr ? "rust" : game, base == nullptr ? "param" : base);
}

void hot_parameter_path(const char *base, char *output, size_t output_size)
{
    hot_parameter_path_for_game(active_game_is_apex() ? "apex" : "rust", base, output, output_size);
}

bool hot_parameter_key_is_safe(const char *key)
{
    if (key == nullptr || *key == '\0' || strlen(key) > PARAM_KEY_MAX_LEN) return false;
    for (const char *cursor = key; *cursor != '\0'; ++cursor) {
        const char value = *cursor;
        if (!(isalnum(static_cast<unsigned char>(value)) || value == '_' || value == '-')) return false;
    }
    return true;
}

const char *active_hot_parameter_game()
{
    return active_game_is_apex() ? "apex" : "rust";
}

void hot_parameter_cache_prepare(const char *game)
{
    if (game == nullptr || strcmp(hot_parameter_cache_game, game) == 0) return;
    memset(hot_parameter_cache, 0, sizeof(hot_parameter_cache));
    strncpy(hot_parameter_cache_game, game, sizeof(hot_parameter_cache_game) - 1);
    hot_parameter_cache_game[sizeof(hot_parameter_cache_game) - 1] = '\0';
}

HotParameterCacheEntry *hot_parameter_cache_lookup(const char *game, const char *key)
{
    if (game == nullptr || key == nullptr || strcmp(hot_parameter_cache_game, game) != 0) return nullptr;
    for (auto &entry : hot_parameter_cache) {
        if (entry.valid && strcmp(entry.key, key) == 0) return &entry;
    }
    return nullptr;
}

void hot_parameter_cache_store(const char *game, const char *key, const char *value)
{
    if (game == nullptr || !hot_parameter_key_is_safe(key) || value == nullptr) return;
    hot_parameter_cache_prepare(game);
    HotParameterCacheEntry *entry = hot_parameter_cache_lookup(game, key);
    if (strlen(value) > HOT_PARAMETER_CACHE_VALUE_MAX) {
        if (entry != nullptr) entry->valid = false;
        return;
    }
    if (entry == nullptr) {
        for (auto &candidate : hot_parameter_cache) {
            if (!candidate.valid) {
                entry = &candidate;
                break;
            }
        }
    }
    if (entry == nullptr) return;
    entry->valid = true;
    strncpy(entry->key, key, sizeof(entry->key) - 1);
    entry->key[sizeof(entry->key) - 1] = '\0';
    strncpy(entry->value, value, sizeof(entry->value) - 1);
    entry->value[sizeof(entry->value) - 1] = '\0';
}

bool hot_parameter_string(const char *base, char *output, size_t output_size)
{
    if (!hot_parameter_key_is_safe(base) || output == nullptr || output_size == 0) return false;
    const char *game = active_hot_parameter_game();
    hot_parameter_cache_prepare(game);
    if (HotParameterCacheEntry *entry = hot_parameter_cache_lookup(game, base)) {
        const size_t count = strlen(entry->value);
        if (count >= output_size) return false;
        memcpy(output, entry->value, count + 1);
        return true;
    }
    char path[PARAM_KEY_MAX_LEN + 64] = {};
    hot_parameter_path(base, path, sizeof(path));
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    const size_t count = fread(output, 1, output_size, file);
    const bool valid = !ferror(file) && count < output_size;
    fclose(file);
    if (!valid) return false;
    output[count] = '\0';
    hot_parameter_cache_store(game, base, output);
    return true;
}

bool hot_parameter_string_for_game(const char *game, const char *base,
                                   char *output, size_t output_size)
{
    if (game == nullptr || !hot_parameter_key_is_safe(base) ||
        output == nullptr || output_size == 0) {
        return false;
    }
    if (strcmp(game, active_hot_parameter_game()) == 0) {
        return hot_parameter_string(base, output, output_size);
    }
    char path[PARAM_KEY_MAX_LEN + 64] = {};
    hot_parameter_path_for_game(game, base, path, sizeof(path));
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    const size_t count = fread(output, 1, output_size, file);
    const bool valid = !ferror(file) && count < output_size;
    fclose(file);
    if (!valid) return false;
    output[count] = '\0';
    return true;
}

bool global_parameter_key(const char *key)
{
    return key != nullptr &&
           (strcmp(key, GAMEPAD_USB_TOGGLE_BIND_KEY) == 0 ||
            strcmp(key, JOYSTICK_ENABLED_KEY) == 0);
}

bool hot_parameter_file_present_for_game(const char *game, const char *base)
{
    if (!hot_parameter_key_is_safe(base)) return false;
    char path[PARAM_KEY_MAX_LEN + 64] = {};
    hot_parameter_path_for_game(game, base, path, sizeof(path));
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    fclose(file);
    return true;
}

bool hot_parameter_has_string(const char *base)
{
    const char *game = active_hot_parameter_game();
    hot_parameter_cache_prepare(game);
    return hot_parameter_cache_lookup(game, base) != nullptr ||
        hot_parameter_file_present_for_game(game, base);
}

esp_err_t hot_parameter_set_string_for_game(const char *game, const char *base, const char *value)
{
    if (!hot_parameter_key_is_safe(base) || value == nullptr || strlen(value) > PARAM_VALUE_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    char path[PARAM_KEY_MAX_LEN + 64] = {};
    hot_parameter_path_for_game(game, base, path, sizeof(path));
    char temporary[PARAM_KEY_MAX_LEN + 72] = {};
    snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    FILE *file = fopen(temporary, "wb");
    if (file == nullptr) return ESP_FAIL;
    const size_t length = strlen(value);
    const bool written = fwrite(value, 1, length, file) == length && fflush(file) == 0;
    const bool closed = fclose(file) == 0;
    if (!written || !closed) {
        remove(temporary);
        return ESP_FAIL;
    }
    if (rename(temporary, path) != 0) {
        remove(path);
        if (rename(temporary, path) != 0) {
            remove(temporary);
            return ESP_FAIL;
        }
    }
    if (game != nullptr && strcmp(game, active_hot_parameter_game()) == 0) {
        hot_parameter_cache_store(game, base, value);
    }
    return ESP_OK;
}

esp_err_t hot_parameter_set_string(const char *base, const char *value)
{
    return hot_parameter_set_string_for_game(active_game_is_apex() ? "apex" : "rust", base, value);
}

char configured_active_slot()
{
    char slot[4] = {};
    return nvs_string(active_archive_key(), slot, sizeof(slot)) && strcmp(slot, "b") == 0 ? 'b' : 'a';
}

char configured_firmware_slot()
{
    char slot[4] = {};
    return nvs_string(active_firmware_key(), slot, sizeof(slot)) && strcmp(slot, "b") == 0 ? 'b' : 'a';
}

uint32_t nvs_u32(const char *key)
{
    uint32_t value = 0;
    nvs_get_u32(preferences, key, &value);
    return value;
}

uint8_t nvs_u8(const char *key)
{
    uint8_t value = 0;
    nvs_get_u8(preferences, key, &value);
    return value;
}

bool legacy_file_present(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    fclose(file);
    return true;
}

void migrate_legacy_rust_storage()
{
    bool changed = false;
    const char *legacy_archive_paths[2] = {SLOT_A_PATH, SLOT_B_PATH};
    const char *rust_archive_paths[2] = {RUST_SLOT_A_PATH, RUST_SLOT_B_PATH};
    const char *legacy_firmware_paths[2] = {FIRMWARE_SLOT_A_PATH, FIRMWARE_SLOT_B_PATH};
    const char *rust_firmware_paths[2] = {RUST_FIRMWARE_SLOT_A_PATH, RUST_FIRMWARE_SLOT_B_PATH};
    for (size_t index = 0; index < 2; ++index) {
        if (!legacy_file_present(rust_archive_paths[index]) && legacy_file_present(legacy_archive_paths[index])) {
            if (rename(legacy_archive_paths[index], rust_archive_paths[index]) == 0) changed = true;
        }
        if (!legacy_file_present(rust_firmware_paths[index]) && legacy_file_present(legacy_firmware_paths[index])) {
            if (rename(legacy_firmware_paths[index], rust_firmware_paths[index]) == 0) changed = true;
        }
    }
    char value[8] = {};
    if (!nvs_has_string("active_rust") && nvs_string("active", value, sizeof(value))) {
        changed = nvs_set_str(preferences, "active_rust", value) == ESP_OK || changed;
    }
    memset(value, 0, sizeof(value));
    if (!nvs_has_string("fw_active_rust") && nvs_string("fw_active", value, sizeof(value))) {
        changed = nvs_set_str(preferences, "fw_active_rust", value) == ESP_OK || changed;
    }
    const char *legacy_archive_keys[3] = {"a_len", "a_crc", "a_ver"};
    const char *rust_archive_keys[3] = {"rust_a_len", "rust_a_crc", "rust_a_ver"};
    const char *legacy_archive_b_keys[3] = {"b_len", "b_crc", "b_ver"};
    const char *rust_archive_b_keys[3] = {"rust_b_len", "rust_b_crc", "rust_b_ver"};
    const char *legacy_firmware_keys[3] = {"fwa_len", "fwa_crc", "fwa_ver"};
    const char *rust_firmware_keys[3] = {"fw_rust_a_len", "fw_rust_a_crc", "fw_rust_a_ver"};
    const char *legacy_firmware_b_keys[3] = {"fwb_len", "fwb_crc", "fwb_ver"};
    const char *rust_firmware_b_keys[3] = {"fw_rust_b_len", "fw_rust_b_crc", "fw_rust_b_ver"};
    const char **legacy_sets[4] = {legacy_archive_keys, legacy_archive_b_keys, legacy_firmware_keys, legacy_firmware_b_keys};
    const char **rust_sets[4] = {rust_archive_keys, rust_archive_b_keys, rust_firmware_keys, rust_firmware_b_keys};
    for (size_t set = 0; set < 4; ++set) {
        for (size_t index = 0; index < 3; ++index) {
            uint32_t legacy_value = 0;
            uint32_t rust_value = 0;
            if (nvs_get_u32(preferences, legacy_sets[set][index], &legacy_value) == ESP_OK &&
                nvs_get_u32(preferences, rust_sets[set][index], &rust_value) != ESP_OK) {
                if (nvs_set_u32(preferences, rust_sets[set][index], legacy_value) == ESP_OK) changed = true;
            }
        }
    }
    if (changed) (void)nvs_commit(preferences);
}

bool migrate_hot_parameter_value_to_littlefs(const char *game, const char *base, bool &changed)
{
    char scoped_key[PARAM_KEY_MAX_LEN + 16] = {};
    nvs_game_key(base, game, scoped_key, sizeof(scoped_key));
    const char *stored_key = scoped_key;
    char value[PARAM_VALUE_MAX_LEN + 1] = {};
    const bool scoped_present = nvs_string(scoped_key, value, sizeof(value));
    if (!scoped_present && strcmp(game, "rust") == 0 && nvs_string(base, value, sizeof(value))) {
        // Versions before game-scoped storage used the unqualified key for Rust.
        stored_key = base;
    } else if (!scoped_present) {
        return true;
    }
    if (!hot_parameter_file_present_for_game(game, base) &&
        hot_parameter_set_string_for_game(game, base, value) != ESP_OK) {
        ESP_LOGE(TAG, "cannot migrate hot parameter %s to LittleFS", base);
        return false;
    }
    char mapped[16] = {};
    map_nvs_key(stored_key, mapped, sizeof(mapped));
    const esp_err_t erased = nvs_erase_key(preferences, mapped);
    if (erased == ESP_OK) changed = true;
    else if (erased != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "cannot remove legacy hot parameter %s: %s", base, esp_err_to_name(erased));
        return false;
    }
    return true;
}

void migrate_hot_parameters_to_littlefs()
{
    bool changed = false;
    const char *games[] = {"rust", "apex"};
    for (const char *game : games) {
        if (strcmp(game, "apex") == 0) {
            for (size_t index = 0; index < apex_parameter_count(); ++index) {
                const apex_parameter_definition_t *definition = apex_parameter_at(index);
                if (definition == nullptr ||
                    !migrate_hot_parameter_value_to_littlefs(game, definition->storage_key, changed)) return;
            }
        } else {
            for (size_t index = 0; PARAM_KEYS[index] != nullptr; ++index) {
                if (!migrate_hot_parameter_value_to_littlefs(game, PARAM_KEYS[index], changed)) return;
            }
            // joystick_enabled used to be Rust-scoped. Keep that value
            // available long enough for state_protocol_init() to migrate it
            // into the global device namespace.
            if (!migrate_hot_parameter_value_to_littlefs(
                    game, JOYSTICK_ENABLED_KEY, changed)) return;
        }
        if (strcmp(game, "rust") == 0) {
            char key[PARAM_KEY_MAX_LEN + 1] = {};
            for (size_t weapon = 0; WEAPON_NAMES[weapon] != nullptr; ++weapon) {
                for (size_t field = 0; WEAPON_FIELDS[field] != nullptr; ++field) {
                    snprintf(key, sizeof(key), "w_%s_%s", WEAPON_NAMES[weapon], WEAPON_FIELDS[field]);
                    if (!migrate_hot_parameter_value_to_littlefs(game, key, changed)) return;
                }
            }
        }
    }
    if (changed && nvs_commit(preferences) != ESP_OK) {
        ESP_LOGE(TAG, "cannot commit hot parameter migration");
    }
}

void remove_hot_parameter_files()
{
    const char *games[] = {"rust", "apex"};
    for (const char *game : games) {
        if (strcmp(game, "apex") == 0) {
            for (size_t index = 0; index < apex_parameter_count(); ++index) {
                const apex_parameter_definition_t *definition = apex_parameter_at(index);
                if (definition == nullptr) continue;
                char path[PARAM_KEY_MAX_LEN + 64] = {};
                hot_parameter_path_for_game(game, definition->storage_key, path, sizeof(path));
                remove(path);
            }
        } else {
            for (size_t index = 0; PARAM_KEYS[index] != nullptr; ++index) {
                char path[PARAM_KEY_MAX_LEN + 64] = {};
                hot_parameter_path_for_game(game, PARAM_KEYS[index], path, sizeof(path));
                remove(path);
            }
        }
        if (strcmp(game, "rust") == 0) {
            char key[PARAM_KEY_MAX_LEN + 1] = {};
            for (size_t weapon = 0; WEAPON_NAMES[weapon] != nullptr; ++weapon) {
                for (size_t field = 0; WEAPON_FIELDS[field] != nullptr; ++field) {
                    snprintf(key, sizeof(key), "w_%s_%s", WEAPON_NAMES[weapon], WEAPON_FIELDS[field]);
                    char path[PARAM_KEY_MAX_LEN + 64] = {};
                    hot_parameter_path_for_game(game, key, path, sizeof(path));
                    remove(path);
                }
            }
        }
    }
    char global_path[PARAM_KEY_MAX_LEN + 64] = {};
    hot_parameter_path_for_game(
        GLOBAL_PARAMETER_GAME, GAMEPAD_USB_TOGGLE_BIND_KEY,
        global_path, sizeof(global_path));
    remove(global_path);
    hot_parameter_path_for_game(
        GLOBAL_PARAMETER_GAME, JOYSTICK_ENABLED_KEY,
        global_path, sizeof(global_path));
    remove(global_path);
    memset(hot_parameter_cache, 0, sizeof(hot_parameter_cache));
    hot_parameter_cache_game[0] = '\0';
}

uint32_t crc32_update(uint32_t crc, uint8_t value)
{
    crc ^= value;
    for (uint8_t index = 0; index < 8; ++index) {
        crc = (crc & 1u) ? (crc >> 1u) ^ 0xEDB88320u : crc >> 1u;
    }
    return crc;
}

bool crc32_file(const char *path, uint32_t &result)
{
    FILE *source = fopen(path, "rb");
    if (source == nullptr) {
        return false;
    }
    uint32_t crc = 0xFFFFFFFFu;
    uint8_t buffer[128];
    size_t count = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), source)) != 0) {
        for (size_t index = 0; index < count; ++index) {
            crc = crc32_update(crc, buffer[index]);
        }
    }
    const bool read_ok = !ferror(source);
    fclose(source);
    result = ~crc;
    return read_ok;
}

bool file_size(const char *path, uint32_t &size)
{
    FILE *source = fopen(path, "rb");
    if (source == nullptr) {
        return false;
    }
    const bool valid = fseek(source, 0, SEEK_END) == 0;
    const long result = valid ? ftell(source) : -1;
    fclose(source);
    if (result < 0 || static_cast<unsigned long>(result) > UINT32_MAX) {
        return false;
    }
    size = static_cast<uint32_t>(result);
    return true;
}

bool slot_is_valid(char slot)
{
    if (!storage_ready || nvs_u8(version_key_for_slot(slot)) != 1) {
        return false;
    }
    uint32_t size = 0;
    uint32_t crc = 0;
    return file_size(path_for_slot(slot), size) && size == nvs_u32(length_key_for_slot(slot)) &&
           crc32_file(path_for_slot(slot), crc) && crc == nvs_u32(crc_key_for_slot(slot));
}

bool active_archive(char &slot, uint32_t &length, uint32_t &crc)
{
    slot = configured_active_slot();
    if (!slot_is_valid(slot)) {
        return false;
    }
    length = nvs_u32(length_key_for_slot(slot));
    crc = nvs_u32(crc_key_for_slot(slot));
    return true;
}

bool firmware_slot_is_valid(char slot)
{
    if (!storage_ready || nvs_u8(firmware_version_key_for_slot(slot)) != 1) {
        return false;
    }
    uint32_t size = 0;
    uint32_t crc = 0;
    return file_size(firmware_path_for_slot(slot), size) && size == nvs_u32(firmware_length_key_for_slot(slot)) &&
           crc32_file(firmware_path_for_slot(slot), crc) && crc == nvs_u32(firmware_crc_key_for_slot(slot));
}

bool active_firmware(char &slot, uint32_t &length, uint32_t &crc)
{
    slot = configured_firmware_slot();
    if (!firmware_slot_is_valid(slot)) {
        return false;
    }
    length = nvs_u32(firmware_length_key_for_slot(slot));
    crc = nvs_u32(firmware_crc_key_for_slot(slot));
    return true;
}

bool provision_bundled_release_firmware()
{
#if defined(PM_RELEASE_BUILD)
    if (active_game_is_apex() || !storage_ready) return false;
    char slot = 'a';
    uint32_t length = 0;
    uint32_t crc = 0;
    if (active_firmware(slot, length, crc)) return true;
    uint32_t bundled_length = 0;
    uint32_t bundled_crc = 0;
    if (!file_size(RUST_FIRMWARE_SLOT_A_PATH, bundled_length) ||
        !crc32_file(RUST_FIRMWARE_SLOT_A_PATH, bundled_crc)) {
        ESP_LOGE(TAG, "release PMFW bundle is missing or unreadable");
        return false;
    }
    if (nvs_set_u32(preferences, "fw_rust_a_len", bundled_length) != ESP_OK ||
        nvs_set_u32(preferences, "fw_rust_a_crc", bundled_crc) != ESP_OK ||
        nvs_set_u8(preferences, "fw_rust_a_ver", 1) != ESP_OK ||
        nvs_set_str(preferences, "fw_active_rust", "a") != ESP_OK ||
        nvs_commit(preferences) != ESP_OK) {
        ESP_LOGE(TAG, "cannot provision bundled release PMFW metadata");
        return false;
    }
    ESP_LOGI(TAG, "provisioned bundled release PMFW: %u bytes",
             static_cast<unsigned>(bundled_length));
    return true;
#else
    return false;
#endif
}

void reset_upload(bool remove_file)
{
    if (upload_file != nullptr) {
        fclose(upload_file);
        upload_file = nullptr;
    }
    if (remove_file && storage_ready) {
        remove(path_for_slot(upload_slot));
    }
    upload_state = UploadState::Idle;
    pm_transaction_owner_reset(&upload_owner);
    upload_expected_length = 0;
    upload_expected_crc = 0;
    upload_received = 0;
}

void reset_firmware_upload(bool remove_file)
{
    if (firmware_upload_file != nullptr) {
        fclose(firmware_upload_file);
        firmware_upload_file = nullptr;
    }
    if (remove_file && storage_ready) {
        remove(firmware_path_for_slot(firmware_upload_slot));
    }
    firmware_upload_state = UploadState::Idle;
    pm_transaction_owner_reset(&firmware_upload_owner);
    firmware_upload_expected_length = 0;
    firmware_upload_expected_crc = 0;
    firmware_upload_received = 0;
}

bool base64_payload_valid(const char *payload)
{
    const size_t length = strlen(payload);
    if (length == 0 || length % 4 != 0) {
        return false;
    }
    for (size_t index = 0; index < length; ++index) {
        const unsigned char value = static_cast<unsigned char>(payload[index]);
        if (!(isalnum(value) || value == '+' || value == '/' || value == '=')) {
            return false;
        }
        if (value == '=' && index + 2 < length) {
            return false;
        }
    }
    return true;
}

bool littlefs_info(size_t &total, size_t &used)
{
    return storage_ready && esp_littlefs_info(PARTITION_LABEL, &total, &used) == ESP_OK;
}

void send_capabilities()
{
    size_t total = 0;
    size_t used = 0;
    if (!littlefs_info(total, used)) {
        send_error("STORAGE", "LittleFS unavailable");
        return;
    }
    char slot = 'a';
    uint32_t length = 0;
    uint32_t crc = 0;
    const bool has_archive = active_archive(slot, length, crc);
    protocol_print("PM1 CAPS %u %u %u %u\n", static_cast<unsigned>(total), static_cast<unsigned>(total - used),
                   has_archive ? static_cast<unsigned>(length) : 0u,
                   has_archive ? static_cast<unsigned>(crc) : 0u);
}

void start_upload(char *payload)
{
    size_t total = 0;
    size_t used = 0;
    if (!littlefs_info(total, used)) {
        send_error("STORAGE", "LittleFS unavailable");
        return;
    }
    // A desktop HID timeout may happen after W was accepted but before the
    // final E response reached the host. The next save is authoritative and
    // replaces that incomplete transaction instead of getting stuck forever.
    if (upload_state != UploadState::Idle) {
        if (!pm_transaction_owned_by(&upload_owner, route_id(current_route))) {
            send_error("BUSY", "archive upload belongs to another route");
            return;
        }
        reset_upload(true);
    }
    uint32_t length = 0;
    uint32_t crc = 0;
    if (!parse_uint32(payload, length) || !parse_uint32(payload, crc)) {
        send_error("ARGUMENT", "W requires length and crc");
        return;
    }
    skip_spaces(payload);
    if (*payload != '\0' || length == 0) {
        send_error("ARGUMENT", "invalid archive metadata");
        return;
    }
    if (length > total - used) {
        send_error("SPACE", "archive exceeds free storage");
        return;
    }
    upload_slot = configured_active_slot() == 'a' ? 'b' : 'a';
    remove(path_for_slot(upload_slot));
    upload_file = fopen(path_for_slot(upload_slot), "wb");
    if (upload_file == nullptr) {
        send_error("WRITE", "cannot open inactive slot");
        return;
    }
    if (!pm_transaction_try_acquire(&upload_owner, route_id(current_route))) {
        fclose(upload_file);
        upload_file = nullptr;
        remove(path_for_slot(upload_slot));
        send_error("BUSY", "archive upload belongs to another route");
        return;
    }
    upload_expected_length = length;
    upload_expected_crc = crc;
    upload_received = 0;
    upload_state = UploadState::Receiving;
    protocol_print("PM1 READY %c\n", upload_slot);
}

void append_upload(char *payload)
{
    if (upload_state != UploadState::Receiving || upload_file == nullptr ||
        !pm_transaction_owned_by(&upload_owner, route_id(current_route))) {
        send_error("STATE", "no upload active");
        return;
    }
    skip_spaces(payload);
    if (!base64_payload_valid(payload)) {
        reset_upload(true);
        send_error("BASE64", "invalid data");
        return;
    }
    uint8_t decoded[PM1_MAX_DECODED_CHUNK + 1] = {};
    size_t decoded_length = 0;
    const int result = mbedtls_base64_decode(decoded, sizeof(decoded), &decoded_length,
                                              reinterpret_cast<const unsigned char *>(payload), strlen(payload));
    if (result != 0 || decoded_length == 0 || decoded_length > PM1_MAX_DECODED_CHUNK) {
        reset_upload(true);
        send_error("BASE64", "invalid decoded length");
        return;
    }
    if (upload_received > upload_expected_length || decoded_length > upload_expected_length - upload_received ||
        fwrite(decoded, 1, decoded_length, upload_file) != decoded_length || fflush(upload_file) != 0) {
        reset_upload(true);
        send_error("WRITE", "cannot append archive");
        return;
    }
    upload_received += static_cast<uint32_t>(decoded_length);
    protocol_print("PM1 NEXT %u\n", static_cast<unsigned>(upload_received));
}

void finalize_upload()
{
    if (upload_state != UploadState::Receiving ||
        !pm_transaction_owned_by(&upload_owner, route_id(current_route))) {
        send_error("STATE", "no upload active");
        return;
    }
    fclose(upload_file);
    upload_file = nullptr;
    uint32_t calculated_crc = 0;
    if (upload_received != upload_expected_length || !crc32_file(path_for_slot(upload_slot), calculated_crc) ||
        calculated_crc != upload_expected_crc) {
        reset_upload(true);
        send_error("CRC", "archive validation failed");
        return;
    }
    pm_gamepad_mapping_t restored_mapping = {};
    uint32_t archive_version = 0;
    cJSON *validated_archive = load_and_validate_archive(
        path_for_slot(upload_slot), restored_mapping, archive_version);
    if (validated_archive == nullptr) {
        reset_upload(true);
        send_error("ARGUMENT", "archive JSON validation failed");
        return;
    }
    cJSON_Delete(validated_archive);
    pm_gamepad_mapping_t previous_mapping = {};
    portENTER_CRITICAL(&event_mux);
    previous_mapping = confirmed_gamepad_mapping;
    portEXIT_CRITICAL(&event_mux);
    if (mapping_apply_callback == nullptr ||
        !mapping_apply_callback(&restored_mapping, mapping_apply_context)) {
        reset_upload(true);
        send_error("STATE", "archive mapping apply failed");
        return;
    }
    uint8_t mapping_slot = GAMEPAD_STORE_NO_SLOT;
    uint8_t previous_mapping_slot = GAMEPAD_STORE_NO_SLOT;
    if (!gamepad_store_stage(&restored_mapping, &mapping_slot,
                             &previous_mapping_slot)) {
        (void)mapping_apply_callback(&previous_mapping, mapping_apply_context);
        reset_upload(true);
        send_error("WRITE", "cannot stage archive mapping");
        return;
    }
    const char *slot_value = upload_slot == 'b' ? "b" : "a";
    if (nvs_set_u32(preferences, length_key_for_slot(upload_slot), upload_expected_length) != ESP_OK ||
        nvs_set_u32(preferences, crc_key_for_slot(upload_slot), upload_expected_crc) != ESP_OK ||
        nvs_set_u8(preferences, version_key_for_slot(upload_slot),
                   static_cast<uint8_t>(archive_version)) != ESP_OK ||
        nvs_set_str(preferences, active_archive_key(), slot_value) != ESP_OK || nvs_commit(preferences) != ESP_OK) {
        (void)mapping_slot;
        gamepad_store_rollback_stage(previous_mapping_slot);
        (void)mapping_apply_callback(&previous_mapping, mapping_apply_context);
        reset_upload(true);
        send_error("WRITE", "cannot commit archive metadata");
        return;
    }
    portENTER_CRITICAL(&event_mux);
    confirmed_gamepad_mapping = restored_mapping;
    mapping_event_dirty = true;
    gamepad_capture = {};
    pending_gamepad_capture_event = {};
    for (size_t route = 0; route < STATE_PROTOCOL_ROUTE_COUNT; ++route) {
        bind_captures[route] = {};
        pending_bind_events[route] = {};
    }
    portEXIT_CRITICAL(&event_mux);
    // Replace any pre-restore coalesced mutation. The redundant background
    // commit is intentional: it cannot revive the stale pre-restore mapping.
    gamepad_store_schedule(&restored_mapping);
    const uint32_t length = upload_expected_length;
    const uint32_t crc = upload_expected_crc;
    reset_upload(false);
    protocol_print("PM1 SAVED %u %u\n", static_cast<unsigned>(length), static_cast<unsigned>(crc));
}

void send_firmware_capabilities()
{
    char slot = 'a';
    uint32_t length = 0;
    uint32_t crc = 0;
    const bool available = active_firmware(slot, length, crc);
    protocol_print("PM1 FW %u %u\n", available ? static_cast<unsigned>(length) : 0u,
                   available ? static_cast<unsigned>(crc) : 0u);
}

void send_active_profile_firmware()
{
    if (!storage_ready) {
        send_error("STORAGE", "LittleFS unavailable");
        return;
    }
    char slot = 'a';
    uint32_t length = 0;
    uint32_t crc = 0;
    if (!active_firmware(slot, length, crc)) {
        protocol_print("PM1 FW_EMPTY\n");
        return;
    }
    FILE *source = fopen(firmware_path_for_slot(slot), "rb");
    if (source == nullptr) {
        send_error("READ", "active profile firmware cannot open");
        return;
    }
    protocol_print("PM1 FWDATA %u %u\n", static_cast<unsigned>(length), static_cast<unsigned>(crc));
    uint8_t raw[PM1_MAX_DECODED_CHUNK];
    size_t count = 0;
    while ((count = fread(raw, 1, sizeof(raw), source)) != 0) {
        if (command_route_cancelled()) {
            fclose(source);
            return;
        }
        unsigned char encoded[((PM1_MAX_DECODED_CHUNK + 2) / 3) * 4 + 1] = {};
        size_t encoded_length = 0;
        if (mbedtls_base64_encode(encoded, sizeof(encoded), &encoded_length, raw, count) != 0) {
            fclose(source);
            send_error("BASE64", "cannot encode profile firmware");
            return;
        }
        protocol_print("F %.*s\n", static_cast<int>(encoded_length), encoded);
    }
    const bool read_ok = !ferror(source);
    fclose(source);
    if (!read_ok) {
        send_error("READ", "profile firmware read failed");
        return;
    }
    protocol_print("PM1 FWEND\n");
}

void apply_runtime_parameters()
{
    char value[PARAM_VALUE_MAX_LEN + 1] = {};
    if (active_game_is_apex()) {
        for (size_t index = 0; index < apex_parameter_count(); ++index) {
            const apex_parameter_definition_t *definition = apex_parameter_at(index);
            if (definition == nullptr) continue;
            if (!hot_parameter_string(definition->storage_key, value, sizeof(value))) {
                strncpy(value, definition->default_value, sizeof(value) - 1);
                value[sizeof(value) - 1] = '\0';
            }
            apex_runtime_apply_parameter(definition->field_id, value);
            vTaskDelay(1);
        }
        return;
    }
    for (size_t index = 0; PARAM_KEYS[index] != nullptr; ++index) {
        if (hot_parameter_string(PARAM_KEYS[index], value, sizeof(value))) {
            profile_runtime_apply_parameter(PARAM_KEYS[index], value);
        }
        vTaskDelay(1);
    }
    char key[PARAM_KEY_MAX_LEN + 1] = {};
    for (size_t weapon = 0; WEAPON_NAMES[weapon] != nullptr; ++weapon) {
        for (size_t field = 0; WEAPON_FIELDS[field] != nullptr; ++field) {
            snprintf(key, sizeof(key), "w_%s_%s", WEAPON_NAMES[weapon], WEAPON_FIELDS[field]);
            if (hot_parameter_string(key, value, sizeof(value))) {
                profile_runtime_apply_parameter(key, value);
            }
            vTaskDelay(1);
        }
    }
}

bool load_active_profile_firmware()
{
    if (active_game_is_apex()) {
        profile_runtime_unload();
        apply_runtime_parameters();
        state_protocol_mark_metadata_changed("context");
        state_protocol_mark_runtime_changed();
        return true;
    }
    char slot = 'a';
    uint32_t length = 0;
    uint32_t crc = 0;
    if (!active_firmware(slot, length, crc)) {
        profile_runtime_unload();
        return false;
    }
    if (!profile_runtime_load_file(firmware_path_for_slot(slot))) {
        return false;
    }
    apply_runtime_parameters();
    state_protocol_mark_metadata_changed("profiles");
    state_protocol_mark_runtime_changed();
    return true;
}

void clear_legacy_controller_state()
{
    // Preserve the validated prepared package currently selected by the
    // controller, but discard every old archive and configuration key.  This
    // is deliberately namespace-scoped: other ESP32 applications' NVS data
    // cannot be affected.
    char active_slot = 'a';
    uint32_t firmware_length = 0;
    uint32_t firmware_crc = 0;
    const bool keep_firmware = active_firmware(active_slot, firmware_length, firmware_crc);
    if (nvs_erase_all(preferences) != ESP_OK) {
        send_error("WRITE", "cannot clear controller settings");
        return;
    }
    if (keep_firmware) {
        const char *slot_value = active_slot == 'b' ? "b" : "a";
        if (nvs_set_u32(preferences, firmware_length_key_for_slot(active_slot), firmware_length) != ESP_OK ||
            nvs_set_u32(preferences, firmware_crc_key_for_slot(active_slot), firmware_crc) != ESP_OK ||
            nvs_set_u8(preferences, firmware_version_key_for_slot(active_slot), 1) != ESP_OK ||
            nvs_set_str(preferences, active_firmware_key(), slot_value) != ESP_OK) {
            send_error("WRITE", "cannot preserve prepared package");
            return;
        }
    }
    if (nvs_commit(preferences) != ESP_OK) {
        send_error("WRITE", "cannot commit controller reset");
        return;
    }
    pm_gamepad_mapping_t default_mapping = {};
    pm_gamepad_mapping_defaults(&default_mapping);
    if (mapping_apply_callback != nullptr) {
        (void)mapping_apply_callback(&default_mapping,
                                     mapping_apply_context);
    }
    portENTER_CRITICAL(&event_mux);
    confirmed_gamepad_mapping = default_mapping;
    mapping_event_dirty = true;
    gamepad_capture = {};
    pending_gamepad_capture_event = {};
    for (size_t route = 0; route < STATE_PROTOCOL_ROUTE_COUNT; ++route) {
        bind_captures[route] = {};
        pending_bind_events[route] = {};
    }
    portEXIT_CRITICAL(&event_mux);
    gamepad_store_schedule(&default_mapping);
    remove(SLOT_A_PATH);
    remove(SLOT_B_PATH);
    remove_hot_parameter_files();
    strncpy(gamepad_usb_toggle_bind, DEFAULT_GAMEPAD_USB_TOGGLE_BIND,
            sizeof(gamepad_usb_toggle_bind) - 1);
    gamepad_usb_toggle_bind[sizeof(gamepad_usb_toggle_bind) - 1] = '\0';
    if (gamepad_usb_bind_apply_callback != nullptr) {
        (void)gamepad_usb_bind_apply_callback(
            gamepad_usb_toggle_bind, gamepad_usb_bind_apply_context);
    }
    pending_joystick_enabled = true;
    if (joystick_enabled_apply_callback != nullptr) {
        joystick_enabled_apply_callback(true);
    }
    if (keep_firmware) {
        remove(firmware_path_for_slot(active_slot == 'a' ? 'b' : 'a'));
        profile_runtime_reset_configuration();
    } else {
        remove(FIRMWARE_SLOT_A_PATH);
        remove(FIRMWARE_SLOT_B_PATH);
        profile_runtime_unload();
    }
    protocol_print("PM1 RESET complete package=%u\n", keep_firmware ? 1u : 0u);
}

void start_firmware_upload(char *payload)
{
    size_t total = 0;
    size_t used = 0;
    if (!littlefs_info(total, used)) {
        send_error("STORAGE", "LittleFS unavailable");
        return;
    }
    if (firmware_upload_state != UploadState::Idle) {
        if (!pm_transaction_owned_by(&firmware_upload_owner, route_id(current_route))) {
            send_error("BUSY", "profile upload belongs to another route");
            return;
        }
        reset_firmware_upload(true);
    }
    uint32_t length = 0;
    uint32_t crc = 0;
    if (!parse_uint32(payload, length) || !parse_uint32(payload, crc)) {
        send_error("ARGUMENT", "U requires length and crc");
        return;
    }
    skip_spaces(payload);
    if (*payload != '\0' || length == 0) {
        send_error("ARGUMENT", "invalid profile firmware metadata");
        return;
    }
    firmware_upload_slot = configured_firmware_slot() == 'a' ? 'b' : 'a';
    // The inactive slot is disposable.  Free it before checking capacity so
    // replacing a package never needs room for three package copies.
    remove(firmware_path_for_slot(firmware_upload_slot));
    if (!littlefs_info(total, used) || length > total - used) {
        send_error("SPACE", "profile firmware exceeds free storage");
        return;
    }
    firmware_upload_file = fopen(firmware_path_for_slot(firmware_upload_slot), "wb");
    if (firmware_upload_file == nullptr) {
        send_error("WRITE", "cannot open inactive profile firmware slot");
        return;
    }
    if (!pm_transaction_try_acquire(&firmware_upload_owner, route_id(current_route))) {
        fclose(firmware_upload_file);
        firmware_upload_file = nullptr;
        remove(firmware_path_for_slot(firmware_upload_slot));
        send_error("BUSY", "profile upload belongs to another route");
        return;
    }
    firmware_upload_expected_length = length;
    firmware_upload_expected_crc = crc;
    firmware_upload_received = 0;
    firmware_upload_state = UploadState::Receiving;
    protocol_print("PM1 FW_READY %c\n", firmware_upload_slot);
}

void append_firmware_upload(char *payload)
{
    if (firmware_upload_state != UploadState::Receiving || firmware_upload_file == nullptr ||
        !pm_transaction_owned_by(&firmware_upload_owner, route_id(current_route))) {
        send_error("STATE", "no profile firmware upload active");
        return;
    }
    skip_spaces(payload);
    if (!base64_payload_valid(payload)) {
        reset_firmware_upload(true);
        send_error("BASE64", "invalid profile firmware data");
        return;
    }
    uint8_t decoded[PM1_MAX_DECODED_CHUNK + 1] = {};
    size_t decoded_length = 0;
    const int result = mbedtls_base64_decode(decoded, sizeof(decoded), &decoded_length,
                                              reinterpret_cast<const unsigned char *>(payload), strlen(payload));
    if (result != 0 || decoded_length == 0 || decoded_length > PM1_MAX_DECODED_CHUNK ||
        firmware_upload_received > firmware_upload_expected_length ||
        decoded_length > firmware_upload_expected_length - firmware_upload_received ||
        fwrite(decoded, 1, decoded_length, firmware_upload_file) != decoded_length || fflush(firmware_upload_file) != 0) {
        reset_firmware_upload(true);
        send_error("WRITE", "cannot append profile firmware");
        return;
    }
    firmware_upload_received += static_cast<uint32_t>(decoded_length);
    protocol_print("PM1 FW_NEXT %u\n", static_cast<unsigned>(firmware_upload_received));
}

void finalize_firmware_upload()
{
    if (firmware_upload_state != UploadState::Receiving || firmware_upload_file == nullptr ||
        !pm_transaction_owned_by(&firmware_upload_owner, route_id(current_route))) {
        send_error("STATE", "no profile firmware upload active");
        return;
    }
    fclose(firmware_upload_file);
    firmware_upload_file = nullptr;
    uint32_t calculated_crc = 0;
    if (firmware_upload_received != firmware_upload_expected_length ||
        !crc32_file(firmware_path_for_slot(firmware_upload_slot), calculated_crc) ||
        calculated_crc != firmware_upload_expected_crc ||
        !profile_runtime_load_file(firmware_path_for_slot(firmware_upload_slot))) {
        reset_firmware_upload(true);
        // profile_runtime_load_file clears the in-memory tables before it
        // validates. Restore the already committed slot on a rejected update.
        load_active_profile_firmware();
        send_error("CRC", "profile firmware validation failed");
        return;
    }
    const char *slot_value = firmware_upload_slot == 'b' ? "b" : "a";
    if (nvs_set_u32(preferences, firmware_length_key_for_slot(firmware_upload_slot), firmware_upload_expected_length) != ESP_OK ||
        nvs_set_u32(preferences, firmware_crc_key_for_slot(firmware_upload_slot), firmware_upload_expected_crc) != ESP_OK ||
        nvs_set_u8(preferences, firmware_version_key_for_slot(firmware_upload_slot), 1) != ESP_OK ||
        nvs_set_str(preferences, active_firmware_key(), slot_value) != ESP_OK || nvs_commit(preferences) != ESP_OK) {
        reset_firmware_upload(true);
        load_active_profile_firmware();
        send_error("WRITE", "cannot commit profile firmware metadata");
        return;
    }
    apply_runtime_parameters();
    state_protocol_mark_metadata_changed("profiles");
    state_protocol_mark_runtime_changed();
    const uint32_t length = firmware_upload_expected_length;
    const uint32_t crc = firmware_upload_expected_crc;
    reset_firmware_upload(false);
    protocol_print("PM1 FW_SAVED %u %u\n", static_cast<unsigned>(length), static_cast<unsigned>(crc));
}

void send_active_archive()
{
    if (!storage_ready) {
        send_error("STORAGE", "LittleFS unavailable");
        return;
    }
    char slot = 'a';
    uint32_t length = 0;
    uint32_t crc = 0;
    if (!active_archive(slot, length, crc)) {
        protocol_print("PM1 EMPTY\n");
        return;
    }
    (void)length;
    (void)crc;
    pm_gamepad_mapping_t archived_mapping = {};
    uint32_t archive_version = 0;
    cJSON *root = load_and_validate_archive(
        path_for_slot(slot), archived_mapping, archive_version);
    if (root == nullptr || !inject_confirmed_mapping(root)) {
        cJSON_Delete(root);
        send_error("READ", "active archive validation failed");
        return;
    }
    char *serialized = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (serialized == nullptr) {
        send_error("READ", "active archive serialization failed");
        return;
    }
    const size_t serialized_length = strlen(serialized);
    if (serialized_length == 0 || serialized_length > UINT32_MAX) {
        cJSON_free(serialized);
        send_error("READ", "active archive length invalid");
        return;
    }
    const uint32_t serialized_crc = mapping_crc32(
        reinterpret_cast<const uint8_t *>(serialized), serialized_length);
    protocol_print("PM1 DATA %u %u\n",
                   static_cast<unsigned>(serialized_length),
                   static_cast<unsigned>(serialized_crc));
    for (size_t offset = 0; offset < serialized_length;) {
        if (command_route_cancelled()) {
            cJSON_free(serialized);
            return;
        }
        const size_t count = serialized_length - offset > PM1_MAX_DECODED_CHUNK
            ? PM1_MAX_DECODED_CHUNK : serialized_length - offset;
        unsigned char encoded[((PM1_MAX_DECODED_CHUNK + 2) / 3) * 4 + 1] = {};
        size_t encoded_length = 0;
        if (mbedtls_base64_encode(
                encoded, sizeof(encoded), &encoded_length,
                reinterpret_cast<const unsigned char *>(serialized + offset),
                count) != 0) {
            cJSON_free(serialized);
            send_error("BASE64", "cannot encode archive");
            return;
        }
        protocol_print("D %.*s\n", static_cast<int>(encoded_length), encoded);
        offset += count;
    }
    cJSON_free(serialized);
    protocol_print("PM1 END\n");
}

bool decode_neutral_parameter_key(const char *wire_key, uint8_t &context, uint16_t &field,
                                  char *legacy_key, size_t legacy_key_size)
{
    if (wire_key == nullptr || strncmp(wire_key, "c", 1) != 0 || legacy_key == nullptr || legacy_key_size == 0) {
        return false;
    }
    char *end = nullptr;
    const unsigned long parsed_context = strtoul(wire_key + 1, &end, 10);
    if (end == wire_key + 1 || *end != '.' || end[1] != 'f') return false;
    const unsigned long parsed_field = strtoul(end + 2, &end, 10);
    if (*end != '\0' || parsed_context > 1 || parsed_field > UINT16_MAX) return false;
    context = static_cast<uint8_t>(parsed_context);
    field = static_cast<uint16_t>(parsed_field);
    const char *mapped = nullptr;
    if (context == 1) {
        const apex_parameter_definition_t *definition = apex_parameter_find(field);
        if (definition != nullptr) mapped = definition->storage_key;
    } else {
        switch (field) {
            case 0: mapped = "sensitivity"; break;
            case 1: mapped = "ads_sensitivity"; break;
            case 2: mapped = "fov"; break;
            case 3: mapped = "crouch_enabled"; break;
            case 4: mapped = "crouch_bind"; break;
            case 5: mapped = "ads_bind"; break;
            case 6: mapped = "active_weapon"; break;
            default: break;
        }
    }
    if (mapped == nullptr) return false;
    strncpy(legacy_key, mapped, legacy_key_size - 1);
    legacy_key[legacy_key_size - 1] = '\0';
    return true;
}

bool base64_payload_decodes(const char *payload, bool allow_empty)
{
    if (payload == nullptr) return false;
    const size_t length = strlen(payload);
    if (length == 0) return allow_empty;
    if (!base64_payload_valid(payload)) return false;
    uint8_t decoded[1] = {};
    size_t decoded_length = 0;
    const int result = mbedtls_base64_decode(
        decoded, sizeof(decoded), &decoded_length,
        reinterpret_cast<const unsigned char *>(payload), length);
    return result == 0 || result == MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
}

bool decode_mapping_base64(const char *encoded,
                           pm_gamepad_mapping_t &mapping)
{
    if (encoded == nullptr || !base64_payload_valid(encoded)) return false;
    uint8_t bytes[PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE + 1] = {};
    size_t decoded_length = 0;
    if (mbedtls_base64_decode(
            bytes, sizeof(bytes), &decoded_length,
            reinterpret_cast<const unsigned char *>(encoded),
            strlen(encoded)) != 0 ||
        decoded_length == 0 ||
        decoded_length > PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE) {
        return false;
    }
    return pm_gamepad_mapping_decode(bytes, decoded_length, &mapping);
}

bool json_string(const cJSON *object, const char *key)
{
    return cJSON_IsString(cJSON_GetObjectItemCaseSensitive(object, key));
}

bool validate_archive_vault(const cJSON *root)
{
    const cJSON *vault = cJSON_GetObjectItemCaseSensitive(root, "macro_vault");
    if (!cJSON_IsObject(vault)) return false;
    const cJSON *index = cJSON_GetObjectItemCaseSensitive(vault, "index_pvault");
    if (index == nullptr || (!cJSON_IsNull(index) &&
        (!cJSON_IsString(index) ||
         !base64_payload_decodes(cJSON_GetStringValue(index), true)))) {
        return false;
    }
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(vault, "pack_files");
    if (!cJSON_IsArray(files)) return false;
    const cJSON *file = nullptr;
    cJSON_ArrayForEach(file, files) {
        if (!cJSON_IsObject(file) || !json_string(file, "path") ||
            !json_string(file, "contents")) {
            return false;
        }
        const char *path = cJSON_GetStringValue(
            cJSON_GetObjectItemCaseSensitive(file, "path"));
        const char *contents = cJSON_GetStringValue(
            cJSON_GetObjectItemCaseSensitive(file, "contents"));
        if (path == nullptr || strncmp(path, "packs/", 6) != 0 ||
            strstr(path, "..") != nullptr || strchr(path, '\\') != nullptr ||
            !base64_payload_decodes(contents, true)) {
            return false;
        }
    }
    const cJSON *presets = cJSON_GetObjectItemCaseSensitive(root, "presets");
    if (presets == nullptr) return true;
    if (!cJSON_IsObject(presets)) return false;
    const cJSON *preset = nullptr;
    cJSON_ArrayForEach(preset, presets) {
        if (!cJSON_IsObject(preset)) return false;
    }
    return true;
}

bool validate_archive_json(cJSON *root, pm_gamepad_mapping_t &mapping,
                           uint32_t &version)
{
    if (!cJSON_IsObject(root) || !json_string(root, "created_at_utc") ||
        !validate_archive_vault(root)) {
        return false;
    }
    const cJSON *format = cJSON_GetObjectItemCaseSensitive(
        root, "format_version");
    if (!cJSON_IsNumber(format) || format->valuedouble != format->valueint ||
        format->valueint < 1 || format->valueint > 3) {
        return false;
    }
    version = static_cast<uint32_t>(format->valueint);
    if (version == 1) {
        if (!cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(
                root, "control_state"))) {
            return false;
        }
        pm_gamepad_mapping_defaults(&mapping);
        return true;
    }
    const cJSON *context = cJSON_GetObjectItemCaseSensitive(root, "context");
    const cJSON *control = cJSON_GetObjectItemCaseSensitive(root, "control_state");
    const cJSON *apex = cJSON_GetObjectItemCaseSensitive(root, "apex_settings");
    if (!cJSON_IsString(context)) return false;
    const char *context_value = cJSON_GetStringValue(context);
    const bool primary = strcmp(context_value, "Primary") == 0;
    const bool secondary = strcmp(context_value, "Secondary") == 0;
    if ((!primary && !secondary) ||
        (primary && (!cJSON_IsObject(control) || !cJSON_IsNull(apex))) ||
        (secondary && (!cJSON_IsNull(control) || !cJSON_IsObject(apex)))) {
        return false;
    }
    if (version == 2) {
        pm_gamepad_mapping_defaults(&mapping);
        return true;
    }
    const cJSON *encoded = cJSON_GetObjectItemCaseSensitive(
        root, "gamepad_mapping_b64");
    return cJSON_IsString(encoded) &&
           decode_mapping_base64(cJSON_GetStringValue(encoded), mapping);
}

cJSON *load_and_validate_archive(const char *path,
                                 pm_gamepad_mapping_t &mapping,
                                 uint32_t &version)
{
    FILE *file = fopen(path, "rb");
    if (file == nullptr || fseek(file, 0, SEEK_END) != 0) {
        if (file != nullptr) fclose(file);
        return nullptr;
    }
    const long measured = ftell(file);
    if (measured <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return nullptr;
    }
    const size_t length = static_cast<size_t>(measured);
    char *json = static_cast<char *>(malloc(length + 1));
    if (json == nullptr) {
        fclose(file);
        return nullptr;
    }
    const bool read = fread(json, 1, length, file) == length;
    fclose(file);
    if (!read) {
        free(json);
        return nullptr;
    }
    json[length] = '\0';
    cJSON *root = cJSON_ParseWithLength(json, length + 1);
    free(json);
    if (root == nullptr || !validate_archive_json(root, mapping, version)) {
        cJSON_Delete(root);
        return nullptr;
    }
    return root;
}

bool inject_confirmed_mapping(cJSON *root)
{
    pm_gamepad_mapping_t mapping = {};
    portENTER_CRITICAL(&event_mux);
    mapping = confirmed_gamepad_mapping;
    portEXIT_CRITICAL(&event_mux);
    char encoded[4 * ((PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE + 2) / 3) + 1] = {};
    uint32_t ignored_crc = 0;
    if (!encode_gamepad_mapping(mapping, encoded, sizeof(encoded),
                                ignored_crc)) {
        return false;
    }
    const cJSON *previous_version = cJSON_GetObjectItemCaseSensitive(
        root, "format_version");
    const bool legacy = cJSON_IsNumber(previous_version) &&
                        previous_version->valueint == 1;
    if (legacy) {
        cJSON *context = cJSON_CreateString("Primary");
        cJSON *apex = cJSON_CreateNull();
        if (context == nullptr || apex == nullptr) {
            cJSON_Delete(context);
            cJSON_Delete(apex);
            return false;
        }
        if (cJSON_HasObjectItem(root, "context")) {
            cJSON_ReplaceItemInObjectCaseSensitive(root, "context", context);
        } else {
            cJSON_AddItemToObject(root, "context", context);
        }
        if (cJSON_HasObjectItem(root, "apex_settings")) {
            cJSON_ReplaceItemInObjectCaseSensitive(root, "apex_settings", apex);
        } else {
            cJSON_AddItemToObject(root, "apex_settings", apex);
        }
    }
    cJSON *version = cJSON_CreateNumber(3);
    cJSON *snapshot = cJSON_CreateString(encoded);
    if (version == nullptr || snapshot == nullptr) {
        cJSON_Delete(version);
        cJSON_Delete(snapshot);
        return false;
    }
    if (cJSON_HasObjectItem(root, "format_version")) {
        cJSON_ReplaceItemInObjectCaseSensitive(root, "format_version", version);
    } else {
        cJSON_AddItemToObject(root, "format_version", version);
    }
    if (cJSON_HasObjectItem(root, "gamepad_mapping_b64")) {
        cJSON_ReplaceItemInObjectCaseSensitive(
            root, "gamepad_mapping_b64", snapshot);
    } else {
        cJSON_AddItemToObject(root, "gamepad_mapping_b64", snapshot);
    }
    return true;
}

void schedule_hot_parameter_commit(const char *key, const char *value)
{
    schedule_hot_parameter_commit_for_game(
        global_parameter_key(key) ? GLOBAL_PARAMETER_GAME
                                  : active_hot_parameter_game(),
        key, value);
}

void schedule_hot_parameter_commit_for_game(const char *game,
                                            const char *key,
                                            const char *value)
{
    // Capture the scope now. The active game may change before the deferred
    // worker reaches LittleFS.
    if (key == nullptr || value == nullptr) return;
    portENTER_CRITICAL(&runtime_persist_mux);
    PendingHotCommit *slot = nullptr;
    for (auto &candidate : pending_hot_commits) {
        if (candidate.valid && strcmp(candidate.game, game) == 0 &&
            strcmp(candidate.key, key) == 0) {
            slot = &candidate;
            break;
        }
        if (slot == nullptr && !candidate.valid) slot = &candidate;
    }
    if (slot != nullptr) {
        slot->valid = true;
        strncpy(slot->game, game, sizeof(slot->game) - 1);
        slot->game[sizeof(slot->game) - 1] = '\0';
        strncpy(slot->key, key, sizeof(slot->key) - 1);
        slot->key[sizeof(slot->key) - 1] = '\0';
        strncpy(slot->value, value, sizeof(slot->value) - 1);
        slot->value[sizeof(slot->value) - 1] = '\0';
    }
    portEXIT_CRITICAL(&runtime_persist_mux);
}

void flush_pending_hot_parameter_commits()
{
    if (!storage_ready || preferences == 0) return;
    // This table contains up to 32 values of 512 bytes each.  Keeping the
    // snapshot on the worker stack caused the mouse task to overflow as soon
    // as the event channel started flushing runtime state.  The function is
    // called by one worker, so a static scratch buffer is sufficient; the
    // source table is still copied under runtime_persist_mux below.
    static PendingHotCommit pending[PENDING_HOT_COMMIT_DEPTH] = {};
    portENTER_CRITICAL(&runtime_persist_mux);
    memcpy(pending, pending_hot_commits, sizeof(pending));
    memset(pending_hot_commits, 0, sizeof(pending_hot_commits));
    portEXIT_CRITICAL(&runtime_persist_mux);
    for (const auto &entry : pending) {
        if (entry.valid) {
            if (hot_parameter_set_string_for_game(
                    entry.game, entry.key, entry.value) != ESP_OK) {
                schedule_hot_parameter_commit_for_game(
                    entry.game, entry.key, entry.value);
            }
        }
    }
}

void apply_hot_parameter_to_runtime(bool neutral, uint8_t neutral_context,
                                    uint16_t neutral_field, const char *key,
                                    const char *value)
{
    if (global_parameter_key(key)) {
        if (strcmp(key, GAMEPAD_USB_TOGGLE_BIND_KEY) == 0) {
            strncpy(gamepad_usb_toggle_bind, value,
                    sizeof(gamepad_usb_toggle_bind) - 1);
            gamepad_usb_toggle_bind[sizeof(gamepad_usb_toggle_bind) - 1] = '\0';
            if (gamepad_usb_bind_apply_callback != nullptr) {
                (void)gamepad_usb_bind_apply_callback(
                    gamepad_usb_toggle_bind, gamepad_usb_bind_apply_context);
            }
        } else if (strcmp(key, JOYSTICK_ENABLED_KEY) == 0) {
            pending_joystick_enabled =
                value[0] == 't' || value[0] == 'T' || value[0] == '1';
            if (joystick_enabled_apply_callback != nullptr) {
                joystick_enabled_apply_callback(pending_joystick_enabled);
            }
        }
        return;
    }
    if (active_game_is_apex()) {
        if (neutral && neutral_context == 1) {
            apex_runtime_apply_parameter(neutral_field, value);
        }
    } else {
        profile_runtime_apply_parameter(key, value);
    }
}

void set_hot_param(char *payload)
{
    skip_spaces(payload);
    if (*payload == '\0') {
        send_error("ARGUMENT", "S requires key and value");
        return;
    }
    char *wire_key = payload;
    char *key = wire_key;
    char *value = payload;
    while (*value != '\0' && *value != ' ' && *value != '\t') {
        ++value;
    }
    if (*value == '\0') {
        send_error("ARGUMENT", "S requires a value after the key");
        return;
    }
    *value++ = '\0';
    skip_spaces(value);
    if (strlen(key) > PARAM_KEY_MAX_LEN || strlen(value) > PARAM_VALUE_MAX_LEN) {
        send_error("ARGUMENT", "key or value too long");
        return;
    }
    char neutral_key[PARAM_KEY_MAX_LEN + 1] = {};
    uint8_t neutral_context = 0;
    uint16_t neutral_field = 0;
    const bool neutral = decode_neutral_parameter_key(key, neutral_context, neutral_field,
                                                      neutral_key, sizeof(neutral_key));
    if (key[0] == 'c' && key[1] >= '0' && key[1] <= '9') {
        if (!neutral || (neutral_context == 1) != active_game_is_apex()) {
            send_error("ARGUMENT", "unknown or inactive neutral parameter");
            return;
        }
        key = neutral_key;
    }
    char previous[PARAM_VALUE_MAX_LEN + 1] = {};
    if (!hot_parameter_key_is_safe(key)) {
        send_error("ARGUMENT", "unsafe parameter key");
        return;
    }
    const bool global = global_parameter_key(key);
    const bool has_previous = global
        ? hot_parameter_string_for_game(
              GLOBAL_PARAMETER_GAME, key, previous, sizeof(previous))
        : hot_parameter_string(key, previous, sizeof(previous));
    if (has_previous && strcmp(previous, value) == 0) {
        // The persisted value can already match while the volatile runtime
        // has just been reset (for example after booting directly into the
        // Apex context). Reapply it to RAM, but avoid another flash commit.
        apply_hot_parameter_to_runtime(neutral, neutral_context, neutral_field, key, value);
        state_protocol_mark_runtime_changed();
        protocol_print("PM1 PARAM_OK %s\n", wire_key);
        return;
    }
    if (!global) {
        hot_parameter_cache_store(active_hot_parameter_game(), key, value);
    }
    schedule_hot_parameter_commit(key, value);
    apply_hot_parameter_to_runtime(neutral, neutral_context, neutral_field, key, value);
    state_protocol_mark_parameter_changed(wire_key, value);
    state_protocol_mark_runtime_changed();
    protocol_print("PM1 PARAM_OK %s\n", wire_key);
}

const char *rust_default_parameter_value(const char *key)
{
    if (key == nullptr) return nullptr;
    const char *value = nullptr;
    if (strcmp(key, "sensitivity") == 0) value = "0.7";
    else if (strcmp(key, "ads_sensitivity") == 0) value = "0.7";
    else if (strcmp(key, "fov") == 0) value = "90";
    else if (strcmp(key, "crouch_enabled") == 0) value = "1";
    else if (strcmp(key, "crouch_bind") == 0) value = "Left Ctrl";
    else if (strcmp(key, "humanizer_enabled") == 0) value = "0";
    else if (strcmp(key, "humanizer_strength") == 0) value = "1.0";
    else if (strcmp(key, "cycle_bind") == 0) value = "Left Alt";
    else if (strcmp(key, "toggle_bind") == 0) value = "Unbound";
    else if (strcmp(key, "macro_enabled") == 0) value = "1";
    else if (strcmp(key, "ads_only") == 0) value = "1";
    else if (strcmp(key, "ads_bind") == 0) value = "Mouse Right";
    else if (strcmp(key, "hipfire_en") == 0) value = "0";
    else if (strcmp(key, "stp_crouch") == 0) value = "100";
    else if (strcmp(key, "stp_stand") == 0) value = "100";
    else if (strcmp(key, "active_weapon") == 0) value = profile_runtime_active_profile();
    return value;
}

bool rust_default_parameter(const char *key, char *output, size_t output_size)
{
    if (output == nullptr || output_size == 0) return false;
    const char *value = rust_default_parameter_value(key);
    if (value == nullptr || *value == '\0') return false;
    strncpy(output, value, output_size - 1);
    output[output_size - 1] = '\0';
    return true;
}

bool send_hot_param_if_present(const char *key)
{
    char value[PARAM_VALUE_MAX_LEN + 1] = {};
    if (hot_parameter_string(key, value, sizeof(value))) {
        protocol_print("%s %s\n", key, value);
        return true;
    }
    if (rust_default_parameter(key, value, sizeof(value))) {
        protocol_print("%s %s\n", key, value);
        return true;
    }
    return false;
}

void send_apex_effective_parameter(size_t index)
{
    const apex_parameter_definition_t *definition = apex_parameter_at(index);
    if (definition == nullptr) return;
    char value[PARAM_VALUE_MAX_LEN + 1] = {};
    if (!hot_parameter_string(definition->storage_key, value, sizeof(value))) {
        strncpy(value, definition->default_value, sizeof(value) - 1);
        value[sizeof(value) - 1] = '\0';
    }
    // Keep the host-facing key neutral. The catalog maps it back to the
    // game-scoped storage name inside set_hot_param.
    protocol_print("c1.f%02u %s\n", static_cast<unsigned>(definition->field_id), value);
}

void send_hot_params()
{
    if (command_route_cancelled()) return;
    if (active_game_is_apex()) {
        protocol_print("PM1 PARAMS %u\n",
                       static_cast<unsigned>(apex_parameter_count() + 2U));
        for (size_t index = 0; index < apex_parameter_count(); ++index) {
            if (command_route_cancelled()) return;
            send_apex_effective_parameter(index);
            if ((index & 0x0Fu) == 0) vTaskDelay(1);
        }
        protocol_print("%s %s\n", GAMEPAD_USB_TOGGLE_BIND_KEY,
                       gamepad_usb_toggle_bind);
        protocol_print("%s %u\n", JOYSTICK_ENABLED_KEY,
                       pending_joystick_enabled ? 1U : 0U);
        protocol_print("PM1 PARAMS END\n");
        return;
    }
    uint32_t count = 0;
    for (size_t index = 0; PARAM_KEYS[index] != nullptr; ++index) {
        if (command_route_cancelled()) return;
        if (hot_parameter_has_string(PARAM_KEYS[index]) ||
            rust_default_parameter_value(PARAM_KEYS[index]) != nullptr) {
            ++count;
        }
        if ((index & 0x0Fu) == 0) vTaskDelay(1);
    }
    char key[PARAM_KEY_MAX_LEN + 1] = {};
    for (size_t weapon = 0; WEAPON_NAMES[weapon] != nullptr; ++weapon) {
        for (size_t field = 0; WEAPON_FIELDS[field] != nullptr; ++field) {
            if (command_route_cancelled()) return;
            snprintf(key, sizeof(key), "w_%s_%s", WEAPON_NAMES[weapon], WEAPON_FIELDS[field]);
            if (hot_parameter_has_string(key)) {
                ++count;
            }
            if ((field & 0x0Fu) == 0) vTaskDelay(1);
        }
    }
    protocol_print("PM1 PARAMS %u\n", static_cast<unsigned>(count + 2U));
    protocol_print("%s %s\n", GAMEPAD_USB_TOGGLE_BIND_KEY,
                   gamepad_usb_toggle_bind);
    protocol_print("%s %u\n", JOYSTICK_ENABLED_KEY,
                   pending_joystick_enabled ? 1U : 0U);
    for (size_t index = 0; PARAM_KEYS[index] != nullptr; ++index) {
        if (command_route_cancelled()) return;
        send_hot_param_if_present(PARAM_KEYS[index]);
        if ((index & 0x0Fu) == 0) vTaskDelay(1);
    }
    for (size_t weapon = 0; WEAPON_NAMES[weapon] != nullptr; ++weapon) {
        for (size_t field = 0; WEAPON_FIELDS[field] != nullptr; ++field) {
            if (command_route_cancelled()) return;
            snprintf(key, sizeof(key), "w_%s_%s", WEAPON_NAMES[weapon], WEAPON_FIELDS[field]);
            send_hot_param_if_present(key);
            if ((field & 0x0Fu) == 0) vTaskDelay(1);
        }
    }
    protocol_print("PM1 PARAMS END\n");
}

void send_host_status()
{
    const HostBridgeStatus status = host_bridge_status();
    protocol_print("USBH STATUS ready=%u active=%u addr=%u iface=%u buttons=%u events=%" PRIu32 " last=%" PRIu32 " kbd_active=%u kbd_addr=%u kbd_iface=%u kbd_reports=%" PRIu32 " kbd_sources=%u"
                   " kbd_boot_raw=%" PRIu32 " kbd_nkro_raw=%" PRIu32
                   " kbd_boot_err=%" PRIu32 " kbd_nkro_err=%" PRIu32
                   " attaches=%" PRIu32 " detaches=%" PRIu32 " open_fail=%" PRIu32 " start_fail=%" PRIu32
                   " transfer_err=%" PRIu32 " transfer_recover_ok=%" PRIu32 " transfer_recover_fail=%" PRIu32
                   " mouse_reports=%" PRIu32 " mouse_q_drop=%" PRIu32
                   " keyboard_q_drop=%" PRIu32 " mouse_q_high=%" PRIu32 " keyboard_q_high=%" PRIu32
                   " unsupported_reports=%" PRIu32 " unsupported_ifaces=%" PRIu32 " max_age_us=%" PRIu32
                   " boot_recovery=%u boot_retries=%u boot_recovery_fail=%" PRIu32
                   " runtime_root_recovery=%" PRIu32 " root_power_off=%" PRIu32 " usb_preinit=%u"
                   " hid_tx_ready=%u hid_link_ready=%u hid_probe_attempts=%" PRIu32
                   " kbd_led=%u kbd_led_out=%u kbd_led_rx=%" PRIu32 " kbd_led_ok=%" PRIu32 " kbd_led_fail=%" PRIu32
                   " heap_int=%" PRIu32 " heap_int_largest=%" PRIu32
                   " heap_dma=%" PRIu32 " heap_ext=%" PRIu32
                   " ble_radio=%u ble_sync=%u ble_adv=%u ble_conn=%u ble_auth=%u ble_owner=%u ble_window=%u"
                   " ble_connects=%" PRIu32 " ble_disconnects=%" PRIu32
                   " ble_rx_bytes=%" PRIu32 " ble_rx_lines=%" PRIu32 " ble_rx_drop=%" PRIu32
                   " ble_rx_oversize=%" PRIu32 " ble_commands=%" PRIu32 " ble_cmd_q_high=%" PRIu32
                   " ble_cmd_p95_ms=%" PRIu32 " ble_cmd_p99_ms=%" PRIu32 " ble_reconnects=%" PRIu32
                   " ble_tx_bytes=%" PRIu32 " ble_reply_drop=%" PRIu32 " ble_event_drop=%" PRIu32
                   " ble_security_reject=%" PRIu32 " ble_alloc_fail=%" PRIu32
                   " ble_start_fail=%" PRIu32 " ble_error_stage=%" PRIu32 " ble_error=%" PRId32
                   " reset_reason=%" PRIu32
                   " kbd_supersede_drop=%" PRIu32 " kbd_stale_events=%" PRIu32
                   " apex_movement_blocked=%" PRIu32
                   " kbd_raw_e=%" PRIu32 " kbd_norm_e=%" PRIu32 "\n",
                   status.ready ? 1u : 0u, status.mouse_active ? 1u : 0u, status.address,
                   status.interface_number, status.button_count, status.event_count, status.last_event,
                   status.keyboard_active ? 1u : 0u, status.keyboard_address,
                   status.keyboard_interface_number, status.keyboard_report_count,
                   status.keyboard_source_count,
                   status.bloody_boot_raw_report_count,
                   status.bloody_nkro_raw_report_count,
                   status.bloody_boot_transfer_error_count,
                   status.bloody_nkro_transfer_error_count,
                   status.device_attach_count, status.device_detach_count, status.open_failure_count,
                   status.start_failure_count, status.transfer_error_count,
                   status.transfer_recovery_success_count, status.transfer_recovery_failure_count,
                   status.mouse_report_count,
                   status.mouse_queue_drop_count, status.keyboard_queue_drop_count,
                   status.mouse_queue_high_water, status.keyboard_queue_high_water,
                   status.unsupported_report_count, status.unsupported_interface_count,
                   status.maximum_report_age_us, status.startup_recovery_phase,
                   status.startup_recovery_attempt_count, status.startup_recovery_failure_count,
                   status.runtime_root_recovery_count,
                   status.root_port_power_off_count,
                   status.usb_preinit_line_state,
                   status.dedicated_hid_tx_to_rp_ready ? 1u : 0u,
                   status.dedicated_hid_link_ready ? 1u : 0u,
                   status.dedicated_hid_probe_attempt_count,
                   status.keyboard_led_state, status.keyboard_led_out_endpoint,
                   status.keyboard_led_update_count,
                   status.keyboard_led_apply_count, status.keyboard_led_failure_count,
                   status.internal_heap_bytes, status.largest_internal_block_bytes,
                   status.dma_heap_bytes, status.external_heap_bytes,
                   status.ble_radio_running ? 1u : 0u,
                   status.ble_host_synced ? 1u : 0u,
                   status.ble_advertising ? 1u : 0u,
                   status.ble_connected ? 1u : 0u,
                   status.ble_authorized ? 1u : 0u,
                   status.ble_owner_present ? 1u : 0u,
                   status.ble_pairing_window_open ? 1u : 0u,
                   status.ble_connect_count, status.ble_disconnect_count,
                   status.ble_rx_byte_count, status.ble_rx_line_count,
                   status.ble_rx_drop_count, status.ble_rx_oversize_count,
                   status.ble_command_count, status.ble_command_queue_high_water,
                   status.ble_command_latency_p95_ms,
                   status.ble_command_latency_p99_ms,
                   status.ble_reconnect_count, status.ble_tx_byte_count,
                   status.ble_tx_reply_drop_count, status.ble_tx_event_drop_count,
                   status.ble_security_reject_count,
                   status.ble_allocation_failure_count,
                   status.ble_start_failure_count,
                   status.ble_last_start_error_stage,
                   status.ble_last_start_error_code,
                   status.reset_reason,
                   status.keyboard_supersede_drop_count,
                   status.keyboard_stale_event_count,
                   apex_runtime_movement_blocked_count(),
                   status.kbd_raw_e_press_count,
                   status.kbd_norm_e_press_count);
}

void send_runtime_status()
{
    protocol_print("PM1 RUNTIME game=%s input=%s enabled=%u streaming=%u active=%s crouch=%u k_crouch=%u k_ads=%u kin_last_us=%" PRIu32 " kin_max_us=%" PRIu32 " kin_late=%" PRIu32 " kin_ticks=%" PRIu32 " rand_prepare_us=%" PRIu32 " rand_prepare_max_us=%" PRIu32 "\n",
                   active_game[0] == 'A' ? "APEX" : "RUST", input_mode_joystick ? "JOYSTICK" : "MOUSE",
                   profile_runtime_macro_enabled() ? 1u : 0u,
                   profile_runtime_is_streaming() ? 1u : 0u,
                   profile_runtime_active_profile(),
                   profile_runtime_is_crouching() ? 1u : 0u,
                   profile_runtime_keyboard_crouch() ? 1u : 0u,
                   profile_runtime_keyboard_ads() ? 1u : 0u,
                   profile_runtime_kinematic_last_us(), profile_runtime_kinematic_max_us(),
                   profile_runtime_kinematic_late_ticks(), profile_runtime_kinematic_total_ticks(),
                   profile_runtime_randomization_prepare_last_us(),
                   profile_runtime_randomization_prepare_max_us());
}

bool apply_context_value(const char *key, char *value)
{
    if (key == nullptr || value == nullptr || *value == '\0' || strchr(value, ' ') != nullptr || strchr(value, '\t') != nullptr) {
        send_error("ARGUMENT", "SET requires a supported value");
        return false;
    }
    if (strcmp(key, "CTX") == 0) {
        if (strcmp(value, "0") != 0 && strcmp(value, "1") != 0) {
            send_error("ARGUMENT", "CTX must be 0 or 1");
            return false;
        }
        const char *selected_game = value[0] == '1' ? "APEX" : "RUST";
        if (strcmp(active_game, selected_game) == 0) {
            // An explicit context selection is also a recovery operation.
            // Reload the controller-owned values even when the selected
            // context did not change, so volatile state cannot remain at
            // defaults after a reset or interrupted restore.
            schedule_profile_reload();
            protocol_print("PM1 PARAM_OK ctx %s\n", value);
            return true;
        }
        if (upload_state != UploadState::Idle || firmware_upload_state != UploadState::Idle) {
            send_error("BUSY", "cannot switch context during an upload");
            return false;
        }
        state_protocol_flush_runtime_persistence();
        if (nvs_set_str(preferences, "active_game", selected_game) != ESP_OK || nvs_commit(preferences) != ESP_OK) {
            send_error("WRITE", "cannot store active context");
            return false;
        }
        strncpy(active_game, selected_game, sizeof(active_game) - 1);
        active_game[sizeof(active_game) - 1] = '\0';
        apex_runtime_reset();
        schedule_profile_reload();
        protocol_print("PM1 PARAM_OK ctx %s\n", value);
        return true;
    }
    if (strcmp(key, "INPUT_MODE") == 0) {
        bool joystick = false;
        if (strcmp(value, "JOYSTICK") == 0) joystick = true;
        else if (strcmp(value, "MOUSE") != 0) {
            send_error("ARGUMENT", "INPUT_MODE must be MOUSE or JOYSTICK");
            return false;
        }
        if (input_mode_joystick == joystick) {
            protocol_print("PM1 PARAM_OK input_mode %s\n", joystick ? "JOYSTICK" : "MOUSE");
            return true;
        }
        if (input_mode_apply_callback == nullptr ||
            !input_mode_apply_callback(joystick, input_mode_apply_context)) {
            send_error("STATE", "cannot apply input mode");
            return false;
        }
        input_mode_joystick = joystick;
        portENTER_CRITICAL(&runtime_persist_mux);
        pending_input_mode_joystick = joystick;
        pending_input_mode_valid = true;
        portEXIT_CRITICAL(&runtime_persist_mux);
        state_protocol_mark_metadata_changed("input");
        state_protocol_mark_runtime_changed();
        protocol_print("PM1 PARAM_OK input_mode %s\n", joystick ? "JOYSTICK" : "MOUSE");
        return true;
    }
    send_error("ARGUMENT", "unsupported SET key");
    return false;
}

bool gamepad_capture_expired(uint32_t now)
{
    return gamepad_capture.active &&
           static_cast<int32_t>(now - gamepad_capture.deadline_ms) >= 0;
}

void send_gamepad_snapshot()
{
    pm_gamepad_mapping_t mapping = {};
    portENTER_CRITICAL(&event_mux);
    mapping = confirmed_gamepad_mapping;
    portEXIT_CRITICAL(&event_mux);
    char encoded[4 * ((PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE + 2) / 3) + 1] = {};
    uint32_t crc = 0;
    if (!encode_gamepad_mapping(mapping, encoded, sizeof(encoded), crc)) {
        send_error("STATE", "cannot encode mapping");
        return;
    }
    protocol_print("PM1 ZJ %" PRIu32 " %" PRIu32 " %s\n",
                   mapping.revision, crc, encoded);
}

void mutate_gamepad_mapping(char *payload)
{
    if (upload_state != UploadState::Idle ||
        firmware_upload_state != UploadState::Idle) {
        send_error("BUSY", "destructive transaction active");
        return;
    }
    uint32_t expected_revision = 0;
    uint32_t operation = 0;
    uint32_t target = 0;
    uint32_t source = 0;
    if (!parse_uint32(payload, expected_revision) ||
        !parse_uint32(payload, operation) ||
        !parse_uint32(payload, target) ||
        !parse_uint32(payload, source)) {
        send_error("ARGUMENT", "invalid ZK fields");
        return;
    }
    skip_spaces(payload);
    if (*payload != '\0' || operation > UINT8_MAX || target > UINT8_MAX ||
        source > UINT16_MAX) {
        send_error("ARGUMENT", "invalid ZK fields");
        return;
    }
    pm_gamepad_mapping_t current = {};
    portENTER_CRITICAL(&event_mux);
    current = confirmed_gamepad_mapping;
    portEXIT_CRITICAL(&event_mux);
    pm_gamepad_mapping_t next = {};
    pm_gamepad_validation_t validation = {};
    if (!pm_gamepad_mapping_mutate(
            &current, expected_revision, static_cast<uint8_t>(operation),
            static_cast<uint8_t>(target), static_cast<uint16_t>(source),
            &next, &validation)) {
        send_error(validation.error == PM_GAMEPAD_VALIDATION_STALE_REVISION
                       ? "STALE" : "ARGUMENT",
                   "mapping mutation rejected");
        return;
    }
    if (mapping_apply_callback == nullptr ||
        !mapping_apply_callback(&next, mapping_apply_context)) {
        send_error("STATE", "mapping apply failed");
        return;
    }
    // Runtime first, then the authoritative RAM snapshot, then low-priority
    // persistence. Physical HID never waits for NVS.
    portENTER_CRITICAL(&event_mux);
    confirmed_gamepad_mapping = next;
    mapping_event_dirty = true;
    portEXIT_CRITICAL(&event_mux);
    gamepad_store_schedule(&next);
    protocol_print("PM1 ZK %" PRIu32 "\n", next.revision);
}

void arm_bind_capture(char *payload)
{
    skip_spaces(payload);
    char *end = nullptr;
    const unsigned long token = strtoul(payload, &end, 10);
    if (end == payload || token == 0 || token > UINT32_MAX) {
        send_error("ARGUMENT", "ZD requires nonzero token");
        return;
    }
    payload = end;
    skip_spaces(payload);
    if (*payload != '\0') {
        end = nullptr;
        const unsigned long target = strtoul(payload, &end, 10);
        if (end == payload || *end != '\0' || target == 0 ||
            target > PM_GAMEPAD_TARGET_COUNT) {
            send_error("ARGUMENT", "invalid ZD target");
            return;
        }
        bool busy = false;
        const uint32_t now = esp_log_timestamp();
        portENTER_CRITICAL(&event_mux);
        if (gamepad_capture_expired(now)) gamepad_capture = {};
        if (gamepad_capture.active || pending_gamepad_capture_event.valid) {
            busy = true;
        } else {
            gamepad_capture.active = true;
            gamepad_capture.route = current_route;
            gamepad_capture.token = static_cast<uint32_t>(token);
            gamepad_capture.target = static_cast<uint8_t>(target);
            gamepad_capture.deadline_ms = now + CAPTURE_TIMEOUT_MS;
            pending_gamepad_capture_event = {};
        }
        portEXIT_CRITICAL(&event_mux);
        if (busy) {
            send_error("BUSY", "capture owned by another route");
            return;
        }
        protocol_print("PM1 ZD %" PRIu32 " %u\n",
                       static_cast<uint32_t>(token),
                       static_cast<unsigned>(target));
        return;
    }

    // Legacy per-route capture remains available while clients migrate Apex
    // and Rust string binding fields to target-aware numeric capture.
    const size_t route = route_index(current_route);
    portENTER_CRITICAL(&event_mux);
    bind_captures[route].armed = true;
    bind_captures[route].token = static_cast<uint32_t>(token);
    pending_bind_events[route] = {};
    portEXIT_CRITICAL(&event_mux);
    protocol_print("PM1 ZD %" PRIu32 "\n", static_cast<uint32_t>(token));
}

void cancel_bind_capture()
{
    bool denied = false;
    bool cancelled_gamepad = false;
    const uint32_t now = esp_log_timestamp();
    portENTER_CRITICAL(&event_mux);
    if (gamepad_capture_expired(now)) gamepad_capture = {};
    GamepadCaptureState &capture = gamepad_capture;
    if (capture.active) {
        if (capture.route == current_route) {
            capture = {};
            pending_gamepad_capture_event = {};
            cancelled_gamepad = true;
        } else {
            denied = true;
        }
    }
    if (pending_gamepad_capture_event.valid &&
        pending_gamepad_capture_event.route == current_route) {
        pending_gamepad_capture_event = {};
        cancelled_gamepad = true;
    }
    if (cancelled_gamepad) {
        const size_t route = route_index(current_route);
        bind_captures[route] = {};
        pending_bind_events[route] = {};
    }
    portEXIT_CRITICAL(&event_mux);
    if (denied) {
        send_error("BUSY", "capture belongs to another route");
        return;
    }
    if (cancelled_gamepad) {
        protocol_print("PM1 ZF\n");
        return;
    }
    const size_t route = route_index(current_route);
    portENTER_CRITICAL(&event_mux);
    bind_captures[route] = {};
    pending_bind_events[route] = {};
    portEXIT_CRITICAL(&event_mux);
    protocol_print("PM1 ZF\n");
}

void subscribe_events()
{
    uint32_t ready_sequence = 0;
    portENTER_CRITICAL(&event_mux);
    EventSubscriber &subscriber = subscriber_for(current_route);
    subscriber.active = true;
    subscriber.output = event_outputs[route_index(current_route)] != nullptr
        ? event_outputs[route_index(current_route)] : protocol_output;
    subscriber.acknowledged = event_sequence;
    subscriber.in_flight = 0;
    // Event records are formatted and appended only by background_flush_task.
    // Keeping a single producer makes the sequence embedded in a frame match
    // the ring record even when a command and a physical HID edge arrive in
    // the same scheduler tick.
    subscriber.needs_snapshot = true;
    ready_sequence = event_sequence;
    portEXIT_CRITICAL(&event_mux);
    protocol_print("PM1 EVENTS READY boot=%" PRIu32 " seq=%" PRIu32 "\n", event_boot_id, ready_sequence);
}

void acknowledge_event(char *payload)
{
    skip_spaces(payload);
    char *end = nullptr;
    const uint32_t boot = static_cast<uint32_t>(strtoul(payload, &end, 10));
    if (end == payload) return;
    skip_spaces(end);
    const uint32_t sequence = static_cast<uint32_t>(strtoul(end, &end, 10));
    EventSubscriber &subscriber = subscriber_for(current_route);
    if (boot != event_boot_id || !subscriber.active) return;
    if (sequence >= subscriber.acknowledged) {
        subscriber.acknowledged = sequence;
        if (subscriber.in_flight <= sequence) subscriber.in_flight = 0;
        pump_subscriber(current_route);
    }
}

void send_profile_runtime_trace(bool include_records)
{
    const ProfileRuntimeTraceStats stats = profile_runtime_trace_stats();
    protocol_print("PM1 TRACE BEGIN enabled=%u shots=%" PRIu32
                   " dropped=%" PRIu32 " outputs=%" PRIu32
                   " transport_failures=%" PRIu32 " physical=%" PRIu32
                   " sum_x=%" PRId64 " sum_y=%" PRId64
                   " physical_x=%" PRId64 " physical_y=%" PRId64
                   " last_x=%d last_y=%d\n",
                   stats.enabled ? 1u : 0u, stats.shot_count,
                   stats.shot_dropped, stats.output_count,
                   stats.output_transport_failures, stats.physical_count,
                   stats.output_sum_x, stats.output_sum_y,
                   stats.physical_sum_x, stats.physical_sum_y,
                   static_cast<int>(stats.last_output_x),
                   static_cast<int>(stats.last_output_y));
    if (include_records) {
        ProfileRuntimeTraceShot shot = {};
        const size_t count = profile_runtime_trace_shot_count();
        for (size_t index = 0; index < count; ++index) {
            if (!profile_runtime_trace_shot_at(index, &shot)) continue;
            protocol_print(
                "PM1 TRACE SHOT index=%u time_us=%" PRIu32
                " seq=%" PRIu32 " shot=%u ticks=%u stance=%u human=%u semi=%u burst=%u"
                " raw_x=%.5f raw_y=%.5f coeff=%.7f sens=%.5f ads=%.5f"
                " fov=%.3f sight=%.5f recoil=%.5f delta_x=%" PRId32
                " delta_y=%" PRId32 " canonical_x=%" PRId32
                " canonical_y=%" PRId32 " target_x=%" PRId32
                " target_y=%" PRId32 " endpoint_x=%.5f endpoint_y=%.5f"
                " wind_x=%.5f wind_y=%.5f\n",
                static_cast<unsigned>(index), shot.time_us,
                shot.spray_sequence, static_cast<unsigned>(shot.shot_index),
                static_cast<unsigned>(shot.smoothing_ticks),
                static_cast<unsigned>(shot.stance),
                static_cast<unsigned>(shot.humanizer),
                static_cast<unsigned>(shot.semi_auto),
                static_cast<unsigned>(shot.burst),
                static_cast<double>(shot.raw_x), static_cast<double>(shot.raw_y),
                static_cast<double>(shot.coefficient),
                static_cast<double>(shot.sensitivity),
                static_cast<double>(shot.ads_sensitivity),
                static_cast<double>(shot.fov),
                static_cast<double>(shot.sight_multiplier),
                static_cast<double>(shot.recoil_multiplier), shot.delta_x,
                shot.delta_y, shot.canonical_x, shot.canonical_y,
                shot.target_x, shot.target_y,
                static_cast<double>(shot.endpoint_x),
                static_cast<double>(shot.endpoint_y),
                static_cast<double>(shot.wind_x),
                static_cast<double>(shot.wind_y));
        }
    }
    protocol_print("PM1 TRACE END\n");
}

void process_profile_runtime_trace(char *payload)
{
    skip_spaces(payload);
    if (*payload == '\0' || strcasecmp(payload, "STATUS") == 0) {
        send_profile_runtime_trace(false);
    } else if (strcasecmp(payload, "ON") == 0) {
        profile_runtime_trace_clear();
        profile_runtime_trace_enable(true);
        protocol_print("PM1 TRACE OK enabled=1\n");
    } else if (strcasecmp(payload, "OFF") == 0) {
        profile_runtime_trace_enable(false);
        protocol_print("PM1 TRACE OK enabled=0\n");
    } else if (strcasecmp(payload, "CLEAR") == 0) {
        profile_runtime_trace_clear();
        protocol_print("PM1 TRACE OK cleared=1\n");
    } else if (strcasecmp(payload, "DUMP") == 0) {
        send_profile_runtime_trace(true);
    } else {
        send_error("ARGUMENT", "TR expects ON, OFF, CLEAR, STATUS, or DUMP");
    }
}

void process_command(char *command)
{
    if (command[0] == '\0') {
        return;
    }
    if (strcmp(command, OP_EVENT_SUBSCRIBE) == 0) {
        subscribe_events();
    } else if (strcmp(command, OP_EVENT_UNSUBSCRIBE) == 0) {
        EventSubscriber &subscriber = subscriber_for(current_route);
        subscriber.active = false;
        subscriber.output = nullptr;
        subscriber.in_flight = 0;
    } else if (strncmp(command, OP_EVENT_ACK, 2) == 0 && command[2] == ' ') {
        acknowledge_event(&command[3]);
    } else if (strcmp(command, OP_GAMEPAD_SNAPSHOT) == 0) {
        send_gamepad_snapshot();
    } else if (strncmp(command, OP_GAMEPAD_MUTATE, 2) == 0 && command[2] == ' ') {
        mutate_gamepad_mapping(&command[3]);
    } else if (strncmp(command, OP_BIND_CAPTURE_START, 2) == 0 && command[2] == ' ') {
        arm_bind_capture(&command[3]);
    } else if (strcmp(command, OP_BIND_CAPTURE_CANCEL) == 0) {
        cancel_bind_capture();
    } else if (strncmp(command, OP_CONTEXT_SELECT, 2) == 0 && command[2] == ' ') {
        apply_context_value("CTX", &command[3]);
    } else if (strncmp(command, OP_INPUT_MODE_SELECT, 2) == 0 && command[2] == ' ') {
        apply_context_value("INPUT_MODE", &command[3]);
    } else if (command[0] == 'M' || command[0] == 'm') {
        char *value = &command[1];
        skip_spaces(value);
        char *end = nullptr;
        const long x = strtol(value, &end, 10);
        if (end == value) {
            send_error("ARGUMENT", "M requires x and y");
            return;
        }
        value = end;
        skip_spaces(value);
        const long y = strtol(value, &end, 10);
        if (end == value || legacy_motion == nullptr) {
            send_error("ARGUMENT", "M requires x and y");
            return;
        }
        legacy_motion(static_cast<int32_t>(x), static_cast<int32_t>(y));
    } else if (strncmp(command, OP_KINEMATIC_BENCH, 2) == 0 &&
               (command[2] == '\0' || command[2] == ' ' || command[2] == '\t')) {
        char *payload = &command[2];
        skip_spaces(payload);
        char *end = nullptr;
        const unsigned long requested = *payload == '\0' ? 512ul : strtoul(payload, &end, 10);
        if (*payload != '\0' && (end == payload || *end != '\0')) {
            send_error("ARGUMENT", "KIN BENCH requires an iteration count");
            return;
        }
        const ProfileRuntimeKinematicBenchmark benchmark =
            profile_runtime_run_kinematic_benchmark(static_cast<uint32_t>(requested));
        protocol_print("PM1 KIN BENCH iterations=%" PRIu32 " total_us=%" PRIu32
                       " max_us=%" PRIu32 " over_100us=%" PRIu32
                       " prepare_512_us=%" PRIu32 " checksum=%.3f\n",
                       benchmark.iterations, benchmark.total_us, benchmark.max_us,
                       benchmark.over_budget, benchmark.prepare_us,
                       static_cast<double>(benchmark.checksum));
    } else if (strcmp(command, "P") == 0 || strcmp(command, "p") == 0) {
        protocol_print("OK_SAKURA_V2\n");
    } else if (strcmp(command, "R") == 0 || strcmp(command, "r") == 0) {
        protocol_print("OK\n");
    } else if (strcmp(command, "Q") == 0 || strcmp(command, "q") == 0) {
        send_capabilities();
    } else if (command[0] == 'W' || command[0] == 'w') {
        start_upload(&command[1]);
    } else if (command[0] == 'D' || command[0] == 'd') {
        append_upload(&command[1]);
    } else if (strcmp(command, "E") == 0 || strcmp(command, "e") == 0) {
        finalize_upload();
    } else if (strcmp(command, "G") == 0 || strcmp(command, "g") == 0) {
        send_active_archive();
    } else if (strcmp(command, "H") == 0 || strcmp(command, "h") == 0) {
        send_host_status();
    } else if (strncmp(command, "TR", 2) == 0 &&
               (command[2] == '\0' || command[2] == ' ' || command[2] == '\t')) {
        process_profile_runtime_trace(&command[2]);
    } else if (strcmp(command, "T") == 0 || strcmp(command, "t") == 0) {
        send_runtime_status();
    } else if (strcmp(command, "V") == 0 || strcmp(command, "v") == 0) {
        send_firmware_capabilities();
    } else if (strcmp(command, "F") == 0 || strcmp(command, "f") == 0) {
        send_active_profile_firmware();
    } else if (command[0] == 'U' || command[0] == 'u') {
#if defined(PM_RELEASE_BUILD)
        send_error("COMMAND", "profile package upload is disabled in release firmware");
#else
        start_firmware_upload(&command[1]);
#endif
    } else if (command[0] == 'X' || command[0] == 'x') {
#if defined(PM_RELEASE_BUILD)
        send_error("COMMAND", "profile package upload is disabled in release firmware");
#else
        append_firmware_upload(&command[1]);
#endif
    } else if (strcmp(command, "Y") == 0 || strcmp(command, "y") == 0) {
#if defined(PM_RELEASE_BUILD)
        send_error("COMMAND", "profile package upload is disabled in release firmware");
#else
        finalize_firmware_upload();
#endif
    } else if (command[0] == 'S' || command[0] == 's') {
        set_hot_param(&command[1]);
    } else if (strcmp(command, "L") == 0 || strcmp(command, "l") == 0) {
        send_hot_params();
    } else if (strcmp(command, "Z") == 0 || strcmp(command, "z") == 0) {
        clear_legacy_controller_state();
    } else {
        send_error("COMMAND", "unsupported");
    }
}

} // namespace

bool state_protocol_init()
{
    // Runtime defaults must exist before controller-owned storage is loaded.
    // Resetting after load discards restored Apex bindings and feature flags.
    apex_runtime_reset();
    event_boot_id = static_cast<uint32_t>(esp_timer_get_time());
    if (event_boot_id == 0) event_boot_id = 1;
    esp_err_t result = nvs_flash_init();
    if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // Never erase NVS here: it holds the user's saved controller state.
        ESP_LOGE(TAG, "NVS needs recovery (%s); preservation mode refuses to erase it", esp_err_to_name(result));
        return false;
    }
    if (result != ESP_OK || nvs_open(NVS_NAMESPACE, NVS_READWRITE, &preferences) != ESP_OK) {
        ESP_LOGE(TAG, "NVS unavailable");
        return false;
    }
    if (!gamepad_store_init(static_cast<uint32_t>(preferences),
                            &confirmed_gamepad_mapping)) {
        ESP_LOGE(TAG, "gamepad mapping store unavailable");
        return false;
    }
    const esp_vfs_littlefs_conf_t config = {
        .base_path = MOUNT_POINT,
        .partition_label = PARTITION_LABEL,
        .partition = nullptr,
        .format_if_mount_failed = false,
        .read_only = false,
        .dont_mount = false,
        .grow_on_mount = true,
    };
    result = esp_vfs_littlefs_register(&config);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS unavailable (%s); existing data was not formatted", esp_err_to_name(result));
        return false;
    }
    storage_ready = true;
    migrate_legacy_rust_storage();
    provision_bundled_release_firmware();
    migrate_hot_parameters_to_littlefs();
    if (!hot_parameter_string_for_game(
            GLOBAL_PARAMETER_GAME, GAMEPAD_USB_TOGGLE_BIND_KEY,
            gamepad_usb_toggle_bind, sizeof(gamepad_usb_toggle_bind))) {
        strncpy(gamepad_usb_toggle_bind,
                DEFAULT_GAMEPAD_USB_TOGGLE_BIND,
                sizeof(gamepad_usb_toggle_bind) - 1);
        gamepad_usb_toggle_bind[sizeof(gamepad_usb_toggle_bind) - 1] = '\0';
    }
    char joystick_enabled_value[8] = {};
    if (!hot_parameter_string_for_game(
            GLOBAL_PARAMETER_GAME, JOYSTICK_ENABLED_KEY,
            joystick_enabled_value, sizeof(joystick_enabled_value))) {
        // Preserve installations that stored this hardware-wide switch in
        // the old Rust namespace, then make the migrated value authoritative
        // for both Rust and Apex.
        if (!hot_parameter_string_for_game(
                "rust", JOYSTICK_ENABLED_KEY,
                joystick_enabled_value, sizeof(joystick_enabled_value))) {
            strncpy(joystick_enabled_value, DEFAULT_JOYSTICK_ENABLED,
                    sizeof(joystick_enabled_value) - 1);
        }
        (void)hot_parameter_set_string_for_game(
            GLOBAL_PARAMETER_GAME, JOYSTICK_ENABLED_KEY,
            joystick_enabled_value);
    }
    pending_joystick_enabled =
        joystick_enabled_value[0] == 't' ||
        joystick_enabled_value[0] == 'T' ||
        joystick_enabled_value[0] == '1';
    char configured_game[sizeof(active_game)] = {};
    if (nvs_string("active_game", configured_game, sizeof(configured_game)) &&
        (strcmp(configured_game, "RUST") == 0 || strcmp(configured_game, "APEX") == 0)) {
        strncpy(active_game, configured_game, sizeof(active_game) - 1);
        active_game[sizeof(active_game) - 1] = '\0';
    }
    char configured_input[12] = {};
    if (nvs_string("input_mode", configured_input, sizeof(configured_input))) {
        input_mode_joystick = strcmp(configured_input, "JOYSTICK") == 0;
    }
    size_t total = 0;
    size_t used = 0;
    esp_littlefs_info(PARTITION_LABEL, &total, &used);
    ESP_LOGI(TAG, "PM1 storage ready: %u/%u bytes used", static_cast<unsigned>(used), static_cast<unsigned>(total));
    load_active_profile_firmware();
    return true;
}

void state_protocol_store_macro_enabled(bool enabled)
{
    portENTER_CRITICAL(&runtime_persist_mux);
    pending_macro_enabled = enabled;
    pending_macro_enabled_valid = true;
    portEXIT_CRITICAL(&runtime_persist_mux);
}

void state_protocol_store_active_profile(const char *profile)
{
    if (profile == nullptr || *profile == '\0') return;
    portENTER_CRITICAL(&runtime_persist_mux);
    strncpy(pending_active_profile, profile, sizeof(pending_active_profile) - 1);
    pending_active_profile[sizeof(pending_active_profile) - 1] = '\0';
    pending_active_profile_valid = true;
    portEXIT_CRITICAL(&runtime_persist_mux);
}

void state_protocol_flush_runtime_persistence()
{
    // Hot field writes are coalesced by key and committed from the low-priority
    // mouse task.  PM1 command handling only updates the RAM cache.
    flush_pending_hot_parameter_commits();
    if (!gamepad_store_flush()) {
        ESP_LOGW(TAG, "cannot persist coalesced gamepad mapping");
    }
    bool macro_valid = false;
    bool macro_value = true;
    bool profile_valid = false;
    char profile[sizeof(pending_active_profile)] = {};
    bool input_valid = false;
    bool input_joystick = false;
    portENTER_CRITICAL(&runtime_persist_mux);
    macro_valid = pending_macro_enabled_valid;
    macro_value = pending_macro_enabled;
    pending_macro_enabled_valid = false;
    profile_valid = pending_active_profile_valid;
    if (profile_valid) {
        strncpy(profile, pending_active_profile, sizeof(profile) - 1);
        profile[sizeof(profile) - 1] = '\0';
    }
    pending_active_profile_valid = false;
    input_valid = pending_input_mode_valid;
    input_joystick = pending_input_mode_joystick;
    pending_input_mode_valid = false;
    portEXIT_CRITICAL(&runtime_persist_mux);

    if ((!macro_valid && !profile_valid && !input_valid) ||
        !storage_ready || preferences == 0) {
        return;
    }
    bool failed = false;
    if (macro_valid) {
        const char *value = macro_value ? "1" : "0";
        failed = hot_parameter_set_string("macro_enabled", value) != ESP_OK || failed;
    }
    if (profile_valid) {
        failed = hot_parameter_set_string("active_weapon", profile) != ESP_OK || failed;
    }
    if (input_valid) {
        failed = nvs_set_str(preferences, "input_mode",
                             input_joystick ? "JOYSTICK" : "MOUSE") != ESP_OK ||
                 nvs_commit(preferences) != ESP_OK || failed;
    }
    if (failed) {
        ESP_LOGW(TAG, "cannot persist coalesced runtime state");
    }
}

void state_protocol_start(LegacyMotionCallback callback)
{
    legacy_motion = callback;
}

void state_protocol_set_input_mode_apply_callback(
    state_protocol_input_mode_apply_fn callback, void *context)
{
    input_mode_apply_callback = callback;
    input_mode_apply_context = context;
}

void state_protocol_set_gamepad_mapping_apply_callback(
    state_protocol_gamepad_mapping_apply_fn callback, void *context)
{
    mapping_apply_callback = callback;
    mapping_apply_context = context;
}

void state_protocol_set_gamepad_usb_bind_apply_callback(
    state_protocol_gamepad_usb_bind_apply_fn callback, void *context)
{
    gamepad_usb_bind_apply_callback = callback;
    gamepad_usb_bind_apply_context = context;
    if (callback != nullptr) {
        (void)callback(gamepad_usb_toggle_bind, context);
    }
}

void state_protocol_set_joystick_enabled_callback(
    state_protocol_joystick_enabled_apply_fn callback)
{
    joystick_enabled_apply_callback = callback;
}

void state_protocol_store_joystick_enabled(bool enabled)
{
    pending_joystick_enabled = enabled;
    const char *value = enabled ? "1" : "0";
    schedule_hot_parameter_commit_for_game(
        GLOBAL_PARAMETER_GAME, JOYSTICK_ENABLED_KEY, value);
    state_protocol_mark_parameter_changed(JOYSTICK_ENABLED_KEY, value);
    state_protocol_mark_runtime_changed();
}

bool state_protocol_copy_gamepad_mapping(pm_gamepad_mapping_t *mapping)
{
    if (mapping == nullptr) return false;
    portENTER_CRITICAL(&event_mux);
    *mapping = confirmed_gamepad_mapping;
    portEXIT_CRITICAL(&event_mux);
    return true;
}

void state_protocol_mark_runtime_changed()
{
    portENTER_CRITICAL(&event_mux);
    runtime_event_dirty = true;
    portEXIT_CRITICAL(&event_mux);
}

void state_protocol_set_event_output(StateProtocolRoute route,
                                      ProtocolOutputCallback output_callback)
{
    event_outputs[route_index(route)] = output_callback;
    EventSubscriber &subscriber = subscriber_for(route);
    if (subscriber.active) subscriber.output = output_callback;
}

void state_protocol_reset_route(StateProtocolRoute route)
{
    portENTER_CRITICAL(&event_mux);
    const size_t route_slot = route_index(route);
    EventSubscriber &subscriber = subscriber_for(route);
    subscriber.active = false;
    subscriber.output = nullptr;
    subscriber.acknowledged = event_sequence;
    subscriber.in_flight = 0;
    subscriber.last_sent_ms = 0;
    subscriber.needs_snapshot = false;
    bind_captures[route_slot] = {};
    pending_bind_events[route_slot] = {};
    if (gamepad_capture.active && gamepad_capture.route == route) {
        gamepad_capture = {};
    }
    if (pending_gamepad_capture_event.valid &&
        pending_gamepad_capture_event.route == route) {
        pending_gamepad_capture_event = {};
    }
    portEXIT_CRITICAL(&event_mux);
    if (upload_state != UploadState::Idle &&
        pm_transaction_owned_by(&upload_owner, route_id(route))) {
        reset_upload(true);
    }
    if (firmware_upload_state != UploadState::Idle &&
        pm_transaction_owned_by(&firmware_upload_owner, route_id(route))) {
        reset_firmware_upload(true);
    }
}

void state_protocol_cancel_route(StateProtocolRoute route)
{
    portENTER_CRITICAL(&event_mux);
    const size_t route_slot = route_index(route);
    bind_captures[route_slot] = {};
    pending_bind_events[route_slot] = {};
    if (gamepad_capture.active && gamepad_capture.route == route) {
        gamepad_capture = {};
    }
    if (pending_gamepad_capture_event.valid &&
        pending_gamepad_capture_event.route == route) {
        pending_gamepad_capture_event = {};
    }
    portEXIT_CRITICAL(&event_mux);
    route_generations[route_index(route)].fetch_add(1, std::memory_order_acq_rel);
}

void state_protocol_mark_parameter_changed(const char *key, const char *value)
{
    if (key == nullptr || value == nullptr) return;
    portENTER_CRITICAL(&event_mux);
    strncpy(pending_parameter_key, key, sizeof(pending_parameter_key) - 1);
    pending_parameter_key[sizeof(pending_parameter_key) - 1] = '\0';
    strncpy(pending_parameter_value, value, sizeof(pending_parameter_value) - 1);
    pending_parameter_value[sizeof(pending_parameter_value) - 1] = '\0';
    parameter_event_dirty = true;
    portEXIT_CRITICAL(&event_mux);
}

void state_protocol_mark_metadata_changed(const char *changed)
{
    portENTER_CRITICAL(&event_mux);
    strncpy(pending_metadata_changed, changed == nullptr ? "unknown" : changed, sizeof(pending_metadata_changed) - 1);
    pending_metadata_changed[sizeof(pending_metadata_changed) - 1] = '\0';
    metadata_event_dirty = true;
    portEXIT_CRITICAL(&event_mux);
}

void state_protocol_mark_host_changed()
{
    portENTER_CRITICAL(&event_mux);
    host_event_dirty = true;
    portEXIT_CRITICAL(&event_mux);
}

void state_protocol_capture_physical_binding(uint8_t usage, const char *label)
{
    if (usage == 0 || label == nullptr || *label == '\0') return;
    portENTER_CRITICAL(&event_mux);
    for (size_t route = 0; route < STATE_PROTOCOL_ROUTE_COUNT; ++route) {
        BindCaptureState &capture = bind_captures[route];
        if (!capture.armed) continue;
        PendingBindEvent &pending = pending_bind_events[route];
        pending.valid = true;
        pending.token = capture.token;
        pending.usage = usage;
        pending.route = static_cast<uint8_t>(route);
        strncpy(pending.label, label, sizeof(pending.label) - 1);
        pending.label[sizeof(pending.label) - 1] = '\0';
        capture = {};
    }
    portEXIT_CRITICAL(&event_mux);
}

void state_protocol_capture_physical_source(uint16_t source)
{
    if (source == 0 || source == PM_GAMEPAD_SOURCE_MOUSE_XY) return;
    const uint32_t now = esp_log_timestamp();
    portENTER_CRITICAL(&event_mux);
    if (gamepad_capture_expired(now)) gamepad_capture = {};
    if (gamepad_capture.active) {
        pending_gamepad_capture_event.valid = true;
        pending_gamepad_capture_event.route = gamepad_capture.route;
        pending_gamepad_capture_event.token = gamepad_capture.token;
        pending_gamepad_capture_event.source = source;
        pending_gamepad_capture_event.target = gamepad_capture.target;
        gamepad_capture = {};
    }
    portEXIT_CRITICAL(&event_mux);
}

void state_protocol_flush_events()
{
    // A multi-line command (L/G/F or an initial subscription snapshot) owns
    // the text response stream until its terminating line is sent.  Deferring
    // event emission here prevents a runtime line from being inserted into a
    // hot-parameter/archive response and shifting every subsequent field.
    if (any_command_stream_active()) return;
    // Context selection is acknowledged immediately, but the authoritative
    // runtime/metadata snapshot must not escape until the background worker
    // has restored the selected controller-owned profile.
    if (profile_reload_blocks_events()) return;
    bool runtime_dirty = false;
    bool parameter_dirty = false;
    bool metadata_dirty = false;
    bool host_dirty = false;
    bool mapping_dirty = false;
    bool snapshot_needed = false;
    PendingBindEvent bind_events[STATE_PROTOCOL_ROUTE_COUNT] = {};
    PendingGamepadCaptureEvent gamepad_capture_event = {};
    char key[sizeof(pending_parameter_key)] = {};
    char value[sizeof(pending_parameter_value)] = {};
    char metadata[sizeof(pending_metadata_changed)] = {};
    portENTER_CRITICAL(&event_mux);
    runtime_dirty = runtime_event_dirty;
    runtime_event_dirty = false;
    parameter_dirty = parameter_event_dirty;
    parameter_event_dirty = false;
    if (parameter_dirty) {
        strncpy(key, pending_parameter_key, sizeof(key) - 1);
        strncpy(value, pending_parameter_value, sizeof(value) - 1);
    }
    metadata_dirty = metadata_event_dirty;
    metadata_event_dirty = false;
    if (metadata_dirty) strncpy(metadata, pending_metadata_changed, sizeof(metadata) - 1);
    host_dirty = host_event_dirty;
    host_event_dirty = false;
    mapping_dirty = mapping_event_dirty;
    mapping_event_dirty = false;
    if (gamepad_capture_expired(esp_log_timestamp())) gamepad_capture = {};
    gamepad_capture_event = pending_gamepad_capture_event;
    pending_gamepad_capture_event = {};
    for (size_t route = 0; route < STATE_PROTOCOL_ROUTE_COUNT; ++route) {
        bind_events[route] = pending_bind_events[route];
        pending_bind_events[route] = {};
    }
    for (const auto &subscriber : event_subscribers) {
        snapshot_needed = snapshot_needed || (subscriber.active && subscriber.needs_snapshot);
    }
    portEXIT_CRITICAL(&event_mux);

    if (parameter_dirty) emit_parameter_event(key, value);
    if (metadata_dirty) emit_metadata_event(metadata);
    if (host_dirty) emit_host_event();
    for (const auto &bind_event : bind_events) {
        if (bind_event.valid) emit_bind_capture_event(bind_event);
    }
    if (gamepad_capture_event.valid) {
        emit_gamepad_capture_event(gamepad_capture_event);
    }
    if (runtime_dirty) emit_runtime_event(false);
    if (snapshot_needed) {
        emit_runtime_event(true);
        emit_gamepad_mapping_event();
    } else if (mapping_dirty) {
        emit_gamepad_mapping_event();
    }
    for (size_t index = 0; index < STATE_PROTOCOL_ROUTE_COUNT; ++index) {
        pump_subscriber(static_cast<StateProtocolRoute>(index));
    }
}

void state_protocol_process_pending_profile_reload()
{
    if (!begin_profile_reload()) return;
    const bool loaded = load_active_profile_firmware();
    finish_profile_reload();
    if (!loaded) {
        ESP_LOGE(TAG, "deferred profile reload failed for active game %s", active_game);
        // Still release clients waiting on the confirmed context.  The event
        // reason makes the failed restore distinguishable from a valid one.
        state_protocol_mark_metadata_changed("context_reload_failed");
        state_protocol_mark_runtime_changed();
    }
}

const char *state_protocol_active_game()
{
    return active_game;
}

bool state_protocol_input_mode_is_joystick()
{
    return input_mode_joystick;
}

bool state_protocol_joystick_is_enabled()
{
    return pending_joystick_enabled;
}

void state_protocol_process_line(const uint8_t *bytes, size_t length,
                                 StateProtocolRoute route,
                                 ProtocolOutputCallback output_callback)
{
    protocol_output = output_callback;
    current_route = route;
    command_route = route;
    command_generation = route_generations[route_index(route)].load(std::memory_order_acquire);
    if (bytes == nullptr || length == 0) {
        return;
    }
    if (length >= CMD_BUFFER_SIZE) {
        send_error("COMMAND", "line too long");
        return;
    }
    char command[CMD_BUFFER_SIZE] = {};
    memcpy(command, bytes, length);
    while (length > 0 && (command[length - 1] == '\r' || command[length - 1] == '\n')) {
        command[--length] = '\0';
    }
    if (command_route_cancelled()) return;
    route_stream_active[route_index(route)].store(true, std::memory_order_release);
    process_command(command);
    route_stream_active[route_index(route)].store(false, std::memory_order_release);
}
