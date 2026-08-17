// Production ESP-IDF USB Host bridge for the ESP32-S3 controller.
// USB HID input is forwarded over a dedicated hardware-flow-controlled UART2;
// the original UART1 remains isolated for PM1/control traffic.

#include "state_protocol.hpp"
#include "gamepad_runtime.hpp"
#include "gamepad_ui_passthrough.h"
#include "profile_runtime.hpp"
#include "apex_runtime.hpp"
#include "hid_keyboard_bindings.h"
#include "hid_keyboard_led_mailbox.h"
#include "hid_keyboard_led_protocol.h"
#include "hid_keyboard_report_descriptor.h"
#include "hid_keyboard_state.h"
#include "hid_lifecycle_state.h"
#include "usb_startup_recovery_state.h"
#include "ble_transport.hpp"

#include <limits.h>
#include <inttypes.h>
#include <atomic>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "usb/usb_host.h"
#include "usb/hid_host.h"
}

static const char *TAG = "periph_host";

static constexpr uart_port_t RP2040_UART = UART_NUM_1;
static constexpr uart_port_t HID_UART = UART_NUM_2;
static constexpr uart_port_t DESKTOP_UART = UART_NUM_0;
// Wiring: ESP32 GPIO17 (TX) -> RP2040 GP0 (RX),
// RP2040 GP1 (TX) -> ESP32 GPIO18 (RX).
static constexpr int RP2040_UART_TX_PIN = 17;
static constexpr int RP2040_UART_RX_PIN = 18;
// Dedicated physical-HID link. The original GPIO17/GPIO18 PIO-UART remains
// isolated for PM1/control traffic, so profile and archive transfers cannot
// occupy the mouse/keyboard wire.
static constexpr int HID_UART_TX_PIN = 16;
static constexpr int HID_UART_RX_PIN = 15;
static constexpr int HID_UART_RTS_PIN = 14;
static constexpr int HID_UART_CTS_PIN = 13;
static constexpr uint8_t HID_UART_PROBE = 0xD3;
static constexpr uint8_t HID_UART_PROBE_ACK = 0x3D;
// Temporary hardware fallback: the dedicated GPIO16 -> GP5 data path is not
// receiving bytes on the current assembly. Keep physical HID usable over the
// verified legacy GPIO17 -> GP0 path until that connection is repaired.
static constexpr bool HID_UART_USE_LEGACY_FALLBACK = false;
// A 13-byte mouse frame takes more than 1 ms at 115200 baud.  1 Mbit/s is
// exact for both UART clocks and prevents a 1000 Hz mouse from building lag.
static constexpr int RP2040_UART_BAUD = 1000000;

static constexpr uint8_t MOUSE_PACKET_START = 0xA5;
static constexpr uint8_t MOUSE_PACKET_PAYLOAD_LENGTH = 10;
static constexpr uint8_t MOUSE_EVENT_REPORT = 0x01;
static constexpr uint8_t MOUSE_EVENT_CONNECTED = 0x02;
static constexpr uint8_t MOUSE_EVENT_DISCONNECTED = 0x03;
static constexpr uint8_t MOUSE_EVENT_ERROR = 0x04;
static constexpr uint8_t MOUSE_EVENT_HEARTBEAT = 0x05;
static constexpr uint8_t KEYBOARD_PACKET_START = 0xB5;
static constexpr uint8_t KEYBOARD_PACKET_PAYLOAD_LENGTH = 8;
static constexpr uint8_t MOUSE_FLAG_REPORT_PROTOCOL = 1u << 1;
static constexpr size_t MOUSE_EVENT_QUEUE_LENGTH = 64;
static constexpr size_t KEYBOARD_EVENT_QUEUE_LENGTH = 64;
static constexpr UBaseType_t RELEASE_BACKLOG_LIMIT = 32;
static constexpr uint32_t MOUSE_HEARTBEAT_MS = 2000;
static constexpr uint32_t HID_CLOSE_RETRY_MS = 250;
static constexpr uint32_t HID_TRANSFER_RECOVERY_RETRY_MS = 250;
static constexpr uint8_t HID_TRANSFER_RECOVERY_MAX_ATTEMPTS = 3;
// A physical Lock-key report arms a cooperative IN pause before Windows can
// return the matching LED state through the RP2040. The normal path completes
// in a few milliseconds; this deadline is only a fail-safe for a broken
// reverse link and prevents an LED request from holding keyboard input.
static constexpr uint32_t KEYBOARD_LED_PAUSE_FAILSAFE_MS = 100;
// Prefer a distinct asynchronous interrupt-OUT endpoint when one exists.
// Otherwise mirror Windows and use SET_REPORT on EP0 without pausing IN.
static constexpr bool PHYSICAL_KEYBOARD_LED_INTERRUPT_OUT_ENABLED = true;
// Give the Corsair/Bloody pair four seconds to expose every expected HID
// interface.  If the set is incomplete, keep the root port logically off for
// three seconds before retrying.  The retry budget below makes the startup
// sequence: wait 4 s -> off 3 s -> on, at most three recovery cycles.
static constexpr uint32_t USB_STARTUP_ENUMERATION_TIMEOUT_MS = 4000;
static constexpr uint32_t USB_STARTUP_ROOT_PORT_OFF_MS = 3000;
static constexpr uint8_t USB_STARTUP_MAX_RECOVERY_ATTEMPTS = 3;
static constexpr uint8_t USB_STARTUP_EXPECTED_KEYBOARD_SOURCES = 2;
// Verified against the saved Windows USB trace. This keyboard exposes its
// reliable NKRO input on interface 2 and keeps interface 0 for LED control.
static constexpr uint16_t BLOODY_NARAKA_VID = 0x09DA;
static constexpr uint16_t BLOODY_NARAKA_PID = 0x79C6;
static constexpr uint8_t BLOODY_NARAKA_LED_INTERFACE = 0;
static constexpr uint8_t BLOODY_NARAKA_NKRO_INTERFACE = 2;

// UART1 carries only the reliable 0x5A control channel used by the desktop
// app through the RP2040 HID Feature Report. A5/B5 stay on UART2.
static constexpr uint8_t LINK_PACKET_START = 0x5A;
static constexpr uint8_t LINK_TYPE_COMMAND = 0x10;
static constexpr uint8_t LINK_TYPE_RESPONSE = 0x11;
static constexpr uint8_t LINK_TYPE_RESPONSE_ACK = 0x12;
static constexpr uint8_t LINK_TYPE_RESET = 0x13;
static constexpr uint8_t LINK_TYPE_RESET_ACK = 0x14;
static constexpr uint8_t LINK_TYPE_HID_UART_PROBE_ACK = 0x15;
static constexpr uint8_t LINK_FLAG_START = 1u << 0;
static constexpr uint8_t LINK_FLAG_END = 1u << 1;
static constexpr size_t LINK_MAX_PAYLOAD = 63;
static constexpr size_t LINK_MAX_PACKET = 5 + LINK_MAX_PAYLOAD;
static constexpr size_t LINK_FRAGMENT_DATA = 17;
// EVENT_LINE_MAX is 1024 bytes and the UART link carries 17 data bytes per
// fragment. Admission is deliberately all-or-nothing, so the queue must hold
// the largest legal event (ceil(1024 / 17) == 61). A 32-slot queue silently
// rejected full host diagnostics and left the subscriber retrying forever.
static constexpr UBaseType_t RP_EVENT_QUEUE_LENGTH = 64;
static constexpr size_t PM1_COMMAND_MAX = 384;
static constexpr size_t MAX_MOUSE_REPORT_LAYOUTS = 8;
static constexpr size_t MAX_LOCAL_USAGES = 16;
// Gaming mice commonly expose a boot-keyboard interface for macro buttons.
// Keep enough independent sources for that auxiliary interface plus the real
// keyboard (and its optional boot/NKRO companions) behind a one-level hub.
static constexpr size_t MAX_KEYBOARD_INTERFACES = 4;
static_assert(MAX_KEYBOARD_INTERFACES ==
              static_cast<size_t>(HID_LIFECYCLE_ROLE_COUNT - HID_LIFECYCLE_KEYBOARD));

struct MouseEvent {
    uint8_t type;
    uint8_t buttons;
    int32_t x;
    int32_t y;
    int32_t wheel;
    int32_t pan;
    uint8_t flags;
    int64_t received_us;
    bool physical;
};

struct KeyboardEvent {
    pm_hid_keyboard_report_t report;
    int64_t received_us;
    uint8_t source_index;
    bool disconnect;
};

struct HidEvent {
    hid_host_device_handle_t handle;
    hid_host_driver_event_t event;
};

enum class PmReplyRoute : uint8_t {
    Rp2040,
    DirectUart,
    Ble,
};

struct PmCommand {
    PmReplyRoute reply_route;
    size_t length;
    uint8_t data[PM1_COMMAND_MAX];
};

struct ResponseFragment {
    uint8_t flags;
    uint8_t length;
    uint8_t data[LINK_FRAGMENT_DATA];
};

struct HidInputField {
    bool valid;
    uint16_t bit_offset;
    uint8_t bit_size;
    int32_t logical_minimum;
};

struct MouseReportLayout {
    uint8_t report_id;
    uint16_t total_bits;
    HidInputField buttons[8];
    HidInputField x;
    HidInputField y;
    HidInputField wheel;
    HidInputField pan;
};

struct MouseReportDescriptor {
    bool uses_report_ids;
    uint8_t layout_count;
    MouseReportLayout layouts[MAX_MOUSE_REPORT_LAYOUTS];
};

struct HidGlobalState {
    uint16_t usage_page;
    int32_t logical_minimum;
    int32_t logical_maximum;
    uint8_t report_size;
    uint16_t report_count;
    uint8_t report_id;
};

struct HidUsage {
    uint16_t page;
    uint16_t usage;
};

struct HidLocalState {
    HidUsage usages[MAX_LOCAL_USAGES];
    uint8_t usage_count;
    bool has_range;
    HidUsage minimum;
    HidUsage maximum;
};

static QueueHandle_t mouse_events = nullptr;
static QueueHandle_t keyboard_events = nullptr;
static QueueHandle_t hid_events = nullptr;
static QueueHandle_t pm_commands = nullptr;
static QueueHandle_t rp_responses = nullptr;
static QueueHandle_t rp_event_responses = nullptr;
static QueueHandle_t rp_response_acks = nullptr;
static SemaphoreHandle_t rp_uart_mutex = nullptr;
static SemaphoreHandle_t desktop_uart_mutex = nullptr;
static SemaphoreHandle_t hid_uart_mutex = nullptr;
static TaskHandle_t gamepad_tx_task_handle = nullptr;
static gamepad_runtime_t gamepad_runtime = {};
static gamepad_ui_passthrough_t gamepad_ui_passthrough = {};
static portMUX_TYPE gamepad_runtime_mux = portMUX_INITIALIZER_UNLOCKED;
static char gamepad_usb_toggle_bind[49] = "F8";
static volatile bool rp_response_reset_requested = false;
static volatile bool rp_reset_ack_requested = false;
static PmCommand rp_command_assembly = {};
static bool rp_command_receiving = false;
static hid_host_device_handle_t active_mouse = nullptr;
static hid_host_device_handle_t active_keyboards[MAX_KEYBOARD_INTERFACES] = {};
static uint8_t active_mouse_addr = 0;
static uint8_t active_mouse_iface = 0;
static uint8_t active_keyboard_addrs[MAX_KEYBOARD_INTERFACES] = {};
static uint8_t active_keyboard_ifaces[MAX_KEYBOARD_INTERFACES] = {};
static bool active_keyboard_boot_interfaces[MAX_KEYBOARD_INTERFACES] = {};
static bool keyboard_bloody_boot_interfaces[MAX_KEYBOARD_INTERFACES] = {};
static uint8_t mouse_packet_sequence = 0;
static uint8_t keyboard_packet_sequence = 0;
static uint8_t control_packet_sequence = 0;
static std::atomic<bool> usb_host_ready{false};
static std::atomic<bool> host_status_dirty{false};
static std::atomic<uint32_t> usb_host_event_count{0};
static std::atomic<uint32_t> usb_host_last_event{0};
static std::atomic<uint32_t> device_attach_count{0};
static std::atomic<uint32_t> device_detach_count{0};
static std::atomic<uint32_t> open_failure_count{0};
static std::atomic<uint32_t> start_failure_count{0};
static std::atomic<uint32_t> transfer_error_count{0};
static std::atomic<uint32_t> transfer_recovery_success_count{0};
static std::atomic<uint32_t> transfer_recovery_failure_count{0};
static std::atomic<uint32_t> physical_mouse_report_count{0};
static std::atomic<uint32_t> physical_keyboard_report_count{0};
static std::atomic<uint32_t> bloody_boot_raw_report_count{0};
static std::atomic<uint32_t> bloody_nkro_raw_report_count{0};
static std::atomic<uint32_t> bloody_boot_transfer_error_count{0};
static std::atomic<uint32_t> bloody_nkro_transfer_error_count{0};
static std::atomic<uint32_t> mouse_queue_drop_count{0};
static std::atomic<uint32_t> keyboard_queue_drop_count{0};
// Counts drops caused specifically by the supersede-backlog purge path
// (release event arrives while queue >= RELEASE_BACKLOG_LIMIT). Kept
// separate from keyboard_queue_drop_count so we can distinguish the two
// drop mechanisms without changing any existing semantics.
static std::atomic<uint32_t> keyboard_supersede_drop_count{0};
// Counts keyboard events processed after sitting in the queue > 5 ms,
// which indicates the drain task was delayed (e.g. by apex_runtime load).
static std::atomic<uint32_t> keyboard_stale_event_count{0};
// Debug: counts every raw USB HID packet that contains keycode 0x08 (physical
// E key = Russian 'у') BEFORE normalize_keyboard_input, i.e. straight from the
// keyboard hardware. Compare with kbd_norm_e_press_count to locate the loss.
static std::atomic<uint32_t> kbd_raw_e_press_count{0};
// Debug: counts every time keycode 0x08 is present in the NORMALIZED report
// (after hid_keyboard_normalize_boot / pm_hid_keyboard_normalize_nkro).
// If this is lower than kbd_raw_e_press_count, normalize drops it.
// If equal to raw but the key still misses, loss is downstream.
static std::atomic<uint32_t> kbd_norm_e_press_count{0};
static std::atomic<uint32_t> mouse_queue_high_water{0};
static std::atomic<uint32_t> keyboard_queue_high_water{0};
static std::atomic<uint32_t> unsupported_report_count{0};
static std::atomic<uint32_t> unsupported_interface_count{0};
static std::atomic<uint32_t> maximum_report_age_us{0};
static std::atomic<uint8_t> usb_startup_recovery_phase{
    USB_STARTUP_RECOVERY_WAITING_FOR_TARGETS};
static std::atomic<uint8_t> usb_startup_recovery_attempt_count{0};
static std::atomic<uint32_t> usb_startup_recovery_failure_count{0};
// A runtime recovery deliberately removes power from every downstream USB
// peripheral. Keep separate counters so a simultaneous keyboard/mouse outage
// can be distinguished from a board brownout on the next H snapshot.
static std::atomic<uint32_t> runtime_root_recovery_count{0};
static std::atomic<uint32_t> root_port_power_off_count{0};
// Bit 0 = D- (GPIO19), bit 1 = D+ (GPIO20), bit 7 = GPIO sampling failure.
// Captured immediately before the USB PHY takes ownership of the pins.
static std::atomic<uint8_t> usb_preinit_line_state{0x80};
static std::atomic<bool> dedicated_hid_tx_to_rp_ready{false};
static std::atomic<bool> dedicated_hid_link_ready{false};
static std::atomic<uint32_t> dedicated_hid_probe_attempt_count{0};
static std::atomic<uint8_t> physical_keyboard_led_state{0};
static std::atomic<uint32_t> keyboard_led_update_count{0};
static std::atomic<uint32_t> keyboard_led_apply_count{0};
static std::atomic<uint32_t> keyboard_led_failure_count{0};
static MouseReportDescriptor active_mouse_descriptor = {};
static std::atomic<uint8_t> latest_physical_buttons{0};
static std::atomic<uint8_t> current_physical_buttons{0};
static std::atomic<bool> downstream_hid_mouse_neutral_requested{false};
static pm_hid_keyboard_report_t last_physical_keyboard_inputs[MAX_KEYBOARD_INTERFACES] = {};
static pm_hid_keyboard_report_t physical_keyboard_sources[MAX_KEYBOARD_INTERFACES] = {};
static pm_hid_keyboard_report_t last_runtime_physical_keyboard = {};
static hid_keyboard_layers_t keyboard_layers = {};
static bool keyboard_report_has_ids[MAX_KEYBOARD_INTERFACES] = {};
static uint8_t keyboard_report_ids[MAX_KEYBOARD_INTERFACES] = {};
static pm_hid_keyboard_nkro_layout_t
    keyboard_nkro_layouts[MAX_KEYBOARD_INTERFACES] = {};
static pm_hid_keyboard_led_parser_t keyboard_led_parser = {};
static pm_hid_keyboard_led_mailbox_t
    keyboard_led_mailboxes[MAX_KEYBOARD_INTERFACES] = {};
static uint8_t keyboard_interrupt_out_endpoints[MAX_KEYBOARD_INTERFACES] = {};
static uint32_t keyboard_led_out_generations[MAX_KEYBOARD_INTERFACES] = {};
static bool keyboard_led_output_supported[MAX_KEYBOARD_INTERFACES] = {};
enum KeyboardLedFlowState : uint8_t {
    KEYBOARD_LED_FLOW_IDLE = 0,
    KEYBOARD_LED_FLOW_PAUSE_REQUESTED,
    KEYBOARD_LED_FLOW_INPUT_PAUSED,
};
static KeyboardLedFlowState
    keyboard_led_flow_states[MAX_KEYBOARD_INTERFACES] = {};
static TickType_t keyboard_led_pause_deadlines[MAX_KEYBOARD_INTERFACES] = {};
static hid_lifecycle_slots_t hid_lifecycle = {};
static portMUX_TYPE hid_lifecycle_lock = portMUX_INITIALIZER_UNLOCKED;
static usb_startup_recovery_state_t usb_startup_recovery = {};

struct HidCloseState {
    TickType_t next_retry;
    uint32_t failures;
    uint32_t callback_generation;
    bool callback_seen;
};

static HidCloseState hid_close_states[HID_LIFECYCLE_ROLE_COUNT] = {};

struct HidTransferRecoveryState {
    TickType_t next_retry;
    uint8_t attempts;
    bool pending;
};

static HidTransferRecoveryState
    hid_transfer_recovery_states[HID_LIFECYCLE_ROLE_COUNT] = {};
static std::atomic<bool> runtime_root_recovery_requested{false};

static void saturating_add(std::atomic<uint32_t> &counter, uint32_t amount)
{
    uint32_t value = counter.load(std::memory_order_relaxed);
    while (value != UINT32_MAX) {
        const uint32_t next = amount > UINT32_MAX - value ? UINT32_MAX : value + amount;
        if (counter.compare_exchange_weak(value, next,
                                          std::memory_order_relaxed,
                                          std::memory_order_relaxed)) {
            return;
        }
    }
}

static void saturating_increment(std::atomic<uint32_t> &counter)
{
    saturating_add(counter, 1);
}

static void update_maximum(std::atomic<uint32_t> &counter, uint32_t candidate)
{
    uint32_t value = counter.load(std::memory_order_relaxed);
    while (candidate > value &&
           !counter.compare_exchange_weak(value, candidate,
                                          std::memory_order_relaxed,
                                          std::memory_order_relaxed)) {
    }
}

static void record_queue_high_water(QueueHandle_t queue,
                                    std::atomic<uint32_t> &counter)
{
    if (queue != nullptr) {
        update_maximum(counter, static_cast<uint32_t>(uxQueueMessagesWaiting(queue)));
    }
}

static void record_report_age(int64_t received_us)
{
    if (received_us <= 0) {
        return;
    }
    const int64_t age = esp_timer_get_time() - received_us;
    if (age > 0) {
        update_maximum(maximum_report_age_us,
                       static_cast<uint32_t>(age > UINT32_MAX ? UINT32_MAX : age));
    }
}

static uint8_t crc8(const uint8_t *data, size_t length)
{
    uint8_t crc = 0;
    for (size_t index = 0; index < length; ++index) {
        crc ^= data[index];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x07) : static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

static uint32_t hid_unsigned(const uint8_t *data, size_t length)
{
    uint32_t result = 0;
    for (size_t index = 0; index < length && index < sizeof(result); ++index) {
        result |= static_cast<uint32_t>(data[index]) << (index * 8);
    }
    return result;
}

static int32_t hid_signed(const uint8_t *data, size_t length)
{
    const uint32_t value = hid_unsigned(data, length);
    if (length == 0 || length >= sizeof(int32_t)) {
        return static_cast<int32_t>(value);
    }
    const uint32_t sign_bit = 1u << (length * 8 - 1);
    return static_cast<int32_t>((value ^ sign_bit) - sign_bit);
}

static void reset_local_state(HidLocalState *local)
{
    memset(local, 0, sizeof(*local));
}

static HidUsage hid_usage(const HidGlobalState &global, uint32_t raw, size_t item_length)
{
    return {
        .page = static_cast<uint16_t>(item_length == 4 ? raw >> 16 : global.usage_page),
        .usage = static_cast<uint16_t>(raw & 0xFFFFu),
    };
}

static MouseReportLayout *find_mouse_layout(MouseReportDescriptor *descriptor, uint8_t report_id, bool create)
{
    for (uint8_t index = 0; index < descriptor->layout_count; ++index) {
        if (descriptor->layouts[index].report_id == report_id) {
            return &descriptor->layouts[index];
        }
    }
    if (!create || descriptor->layout_count >= MAX_MOUSE_REPORT_LAYOUTS) {
        return nullptr;
    }
    MouseReportLayout *layout = &descriptor->layouts[descriptor->layout_count++];
    memset(layout, 0, sizeof(*layout));
    layout->report_id = report_id;
    return layout;
}

static bool usage_for_index(const HidLocalState &local, uint16_t index, HidUsage *usage)
{
    if (index < local.usage_count) {
        *usage = local.usages[index];
        return true;
    }
    if (!local.has_range || local.minimum.page != local.maximum.page) {
        return false;
    }
    const uint32_t candidate = static_cast<uint32_t>(local.minimum.usage) + index;
    if (candidate > local.maximum.usage) {
        return false;
    }
    *usage = {.page = local.minimum.page, .usage = static_cast<uint16_t>(candidate)};
    return true;
}

static void remember_mouse_field(MouseReportLayout *layout, const HidUsage &usage,
                                 uint16_t bit_offset, const HidGlobalState &global)
{
    HidInputField field = {
        .valid = true,
        .bit_offset = bit_offset,
        .bit_size = global.report_size,
        .logical_minimum = global.logical_minimum,
    };
    if (usage.page == 0x09 && usage.usage >= 1 && usage.usage <= 8) {
        layout->buttons[usage.usage - 1] = field;
    } else if (usage.page == 0x01 && usage.usage == 0x30) {
        layout->x = field;
    } else if (usage.page == 0x01 && usage.usage == 0x31) {
        layout->y = field;
    } else if (usage.page == 0x01 && usage.usage == 0x38) {
        layout->wheel = field;
    } else if (usage.page == 0x0C && usage.usage == 0x0238) {
        layout->pan = field;
    }
}

// Parses the standard short HID items needed for mouse input. Field offsets
// are learned from the descriptor, so report IDs, wheel/pan and Button 4..8
// no longer depend on a vendor-specific byte layout.
static bool parse_mouse_report_descriptor(const uint8_t *data, size_t length, MouseReportDescriptor *descriptor)
{
    if (data == nullptr || descriptor == nullptr) {
        return false;
    }
    memset(descriptor, 0, sizeof(*descriptor));
    HidGlobalState global = {};
    HidLocalState local = {};
    size_t index = 0;
    while (index < length) {
        const uint8_t prefix = data[index++];
        if (prefix == 0xFE) { // Long item: size, tag, payload.
            if (index + 2 > length) {
                break;
            }
            const size_t item_length = data[index];
            index += 2 + item_length;
            reset_local_state(&local);
            continue;
        }
        size_t item_length = prefix & 0x03u;
        if (item_length == 3) {
            item_length = 4;
        }
        if (index + item_length > length) {
            break;
        }
        const uint8_t item_type = (prefix >> 2) & 0x03u;
        const uint8_t item_tag = (prefix >> 4) & 0x0Fu;
        const uint32_t unsigned_value = hid_unsigned(&data[index], item_length);
        const int32_t signed_value = hid_signed(&data[index], item_length);
        index += item_length;

        if (item_type == 1) { // Global
            switch (item_tag) {
            case 0: global.usage_page = static_cast<uint16_t>(unsigned_value); break;
            case 1: global.logical_minimum = signed_value; break;
            case 2: global.logical_maximum = signed_value; break;
            case 7: global.report_size = static_cast<uint8_t>(unsigned_value); break;
            case 8:
                global.report_id = static_cast<uint8_t>(unsigned_value);
                descriptor->uses_report_ids = true;
                find_mouse_layout(descriptor, global.report_id, true);
                break;
            case 9: global.report_count = static_cast<uint16_t>(unsigned_value); break;
            default: break;
            }
            continue;
        }
        if (item_type == 2) { // Local
            const HidUsage usage = hid_usage(global, unsigned_value, item_length);
            if (item_tag == 0 && local.usage_count < MAX_LOCAL_USAGES) {
                local.usages[local.usage_count++] = usage;
            } else if (item_tag == 1) {
                local.minimum = usage;
                local.has_range = true;
            } else if (item_tag == 2) {
                local.maximum = usage;
            }
            continue;
        }
        if (item_type == 0) { // Main
            if (item_tag == 8) { // Input
                MouseReportLayout *layout = find_mouse_layout(descriptor, global.report_id, true);
                if (layout != nullptr) {
                    const bool constant = (unsigned_value & 0x01u) != 0;
                    const bool variable = (unsigned_value & 0x02u) != 0;
                    if (!constant && variable && global.report_size > 0 && global.report_size <= 32) {
                        for (uint16_t field = 0; field < global.report_count; ++field) {
                            HidUsage usage = {};
                            if (usage_for_index(local, field, &usage)) {
                                const uint32_t field_offset = static_cast<uint32_t>(layout->total_bits) +
                                    static_cast<uint32_t>(field) * global.report_size;
                                if (field_offset <= UINT16_MAX) {
                                    remember_mouse_field(layout, usage, static_cast<uint16_t>(field_offset), global);
                                }
                            }
                        }
                    }
                    const uint32_t next_offset = static_cast<uint32_t>(layout->total_bits) +
                        static_cast<uint32_t>(global.report_size) * global.report_count;
                    layout->total_bits = next_offset > UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(next_offset);
                }
            }
            reset_local_state(&local);
        }
    }
    for (uint8_t layout_index = 0; layout_index < descriptor->layout_count; ++layout_index) {
        const MouseReportLayout &layout = descriptor->layouts[layout_index];
        if (layout.x.valid || layout.y.valid || layout.wheel.valid || layout.pan.valid || layout.buttons[0].valid) {
            return true;
        }
    }
    return false;
}

static bool read_hid_field(const uint8_t *data, size_t length, const HidInputField &field, int32_t *value)
{
    if (!field.valid || field.bit_size == 0 || field.bit_size > 32 ||
        static_cast<size_t>(field.bit_offset) + field.bit_size > length * 8) {
        return false;
    }
    uint32_t raw = 0;
    for (uint8_t bit = 0; bit < field.bit_size; ++bit) {
        const size_t source_bit = static_cast<size_t>(field.bit_offset) + bit;
        raw |= static_cast<uint32_t>((data[source_bit / 8] >> (source_bit % 8)) & 1u) << bit;
    }
    if (field.logical_minimum < 0 && field.bit_size < 32) {
        const uint32_t sign_bit = 1u << (field.bit_size - 1);
        *value = static_cast<int32_t>((raw ^ sign_bit) - sign_bit);
    } else {
        *value = static_cast<int32_t>(raw);
    }
    return true;
}

static bool decode_mouse_report(const uint8_t *report, size_t report_length, MouseEvent *event)
{
    if (report == nullptr || event == nullptr || report_length == 0) {
        return false;
    }
    uint8_t report_id = 0;
    const uint8_t *payload = report;
    size_t payload_length = report_length;
    if (active_mouse_descriptor.uses_report_ids) {
        report_id = report[0];
        ++payload;
        --payload_length;
    }
    MouseReportLayout *layout = find_mouse_layout(&active_mouse_descriptor, report_id, false);
    if (layout == nullptr) {
        return false;
    }
    int32_t x = 0;
    int32_t y = 0;
    int32_t wheel = 0;
    int32_t pan = 0;
    uint8_t buttons = 0;
    bool button_data_seen = false;
    bool recognized = false;
    recognized |= read_hid_field(payload, payload_length, layout->x, &x);
    recognized |= read_hid_field(payload, payload_length, layout->y, &y);
    recognized |= read_hid_field(payload, payload_length, layout->wheel, &wheel);
    recognized |= read_hid_field(payload, payload_length, layout->pan, &pan);
    for (uint8_t button = 0; button < 8; ++button) {
        int32_t pressed = 0;
        if (read_hid_field(payload, payload_length, layout->buttons[button], &pressed)) {
            button_data_seen = true;
            recognized = true;
            if (pressed != 0) {
                buttons |= static_cast<uint8_t>(1u << button);
            }
        }
    }
    if (!recognized) {
        return false;
    }
    // Some composite/vendor mice split motion, wheel and button data into
    // different reports. A motion-only report must not be interpreted as an
    // LMB release, otherwise a held semi-auto click sequence becomes
    // intermittent. Preserve the last physical state until a report that
    // actually contains button bits arrives.
    if (!button_data_seen) {
        buttons = latest_physical_buttons.load(std::memory_order_relaxed);
    }
    *event = {MOUSE_EVENT_REPORT, buttons, x, y, wheel, pan,
              MOUSE_FLAG_REPORT_PROTOCOL, 0, false};
    return true;
}

static void write_rp_uart(const uint8_t *bytes, size_t length)
{
    if (rp_uart_mutex != nullptr) {
        xSemaphoreTake(rp_uart_mutex, portMAX_DELAY);
    }
    uart_write_bytes(RP2040_UART, reinterpret_cast<const char *>(bytes), length);
    if (rp_uart_mutex != nullptr) {
        xSemaphoreGive(rp_uart_mutex);
    }
}

static void send_control_frame_with_sequence(uint8_t type, const uint8_t *payload,
                                             size_t payload_length, uint8_t sequence)
{
    if (payload == nullptr || payload_length == 0 || payload_length > LINK_MAX_PAYLOAD) {
        return;
    }
    uint8_t packet[LINK_MAX_PACKET] = {};
    packet[0] = LINK_PACKET_START;
    packet[1] = static_cast<uint8_t>(payload_length);
    packet[2] = sequence;
    packet[3] = type;
    memcpy(&packet[4], payload, payload_length);
    packet[4 + payload_length] = crc8(&packet[1], 3 + payload_length);
    write_rp_uart(packet, 5 + payload_length);
}

static bool write_hid_uart(const uint8_t *bytes, size_t length)
{
    if (bytes == nullptr || length == 0) {
        return false;
    }
    if (HID_UART_USE_LEGACY_FALLBACK) {
        write_rp_uart(bytes, length);
        return true;
    }
    // Every A5/B5/D5 frame is copied atomically into UART2's TX ring. Physical
    // reports retain scheduler priority; this mutex only prevents byte-level
    // interleaving with the lower-priority gamepad task.
    if (hid_uart_mutex != nullptr) {
        xSemaphoreTake(hid_uart_mutex, portMAX_DELAY);
    }
    const int written = uart_write_bytes(
        HID_UART, reinterpret_cast<const char *>(bytes), length);
    if (hid_uart_mutex != nullptr) {
        xSemaphoreGive(hid_uart_mutex);
    }
    return written == static_cast<int>(length);
}

static bool gamepad_legacy_passthrough_enabled()
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    const bool enabled =
        gamepad_runtime_legacy_passthrough_enabled(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    return enabled;
}

static bool gamepad_effective_joystick_mode()
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    const bool joystick =
        gamepad_runtime.mode == GAMEPAD_RUNTIME_MODE_JOYSTICK;
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    return joystick;
}

static bool gamepad_native_ui_passthrough_active()
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    const bool active =
        gamepad_ui_passthrough_active(&gamepad_ui_passthrough);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    return active;
}

static void notify_gamepad_tx()
{
    if (gamepad_tx_task_handle != nullptr) {
        xTaskNotifyGive(gamepad_tx_task_handle);
    }
}

static void accept_keyboard_led_state(uint8_t led_mask)
{
    led_mask &= PM_HID_KEYBOARD_LED_MASK;
    physical_keyboard_led_state.store(led_mask, std::memory_order_release);
    portENTER_CRITICAL(&hid_lifecycle_lock);
    for (size_t index = 0; index < MAX_KEYBOARD_INTERFACES; ++index) {
        // Keep only the newest state. service_keyboard_led_output() submits it
        // immediately when this slot is an LED-capable physical keyboard.
        (void)pm_hid_keyboard_led_mailbox_update(
            &keyboard_led_mailboxes[index], led_mask);
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    saturating_increment(keyboard_led_update_count);
    dedicated_hid_link_ready.store(true, std::memory_order_release);
    host_status_dirty.store(true, std::memory_order_release);
}

static void service_dedicated_hid_uart()
{
    uint8_t response = 0;
    while (uart_read_bytes(HID_UART, &response, 1, 0) == 1) {
        if (keyboard_led_parser.length == 0 && response == HID_UART_PROBE_ACK) {
            dedicated_hid_tx_to_rp_ready.store(true, std::memory_order_release);
            dedicated_hid_link_ready.store(true, std::memory_order_release);
            host_status_dirty.store(true, std::memory_order_release);
            continue;
        }
        uint8_t led_mask = 0;
        if (pm_hid_keyboard_led_parser_consume(&keyboard_led_parser,
                                                response, &led_mask)) {
            accept_keyboard_led_state(led_mask);
        }
    }

    if (HID_UART_USE_LEGACY_FALLBACK ||
        dedicated_hid_link_ready.load(std::memory_order_acquire)) {
        return;
    }
    static TickType_t next_probe = 0;
    static TickType_t response_deadline = 0;
    static bool awaiting_response = false;
    const TickType_t now = xTaskGetTickCount();

    if (awaiting_response) {
        if (static_cast<int32_t>(now - response_deadline) < 0) {
            return;
        }
        awaiting_response = false;
        next_probe = now + pdMS_TO_TICKS(250);
    }
    if (static_cast<int32_t>(now - next_probe) < 0) {
        return;
    }

    (void)write_hid_uart(&HID_UART_PROBE, 1);
    dedicated_hid_probe_attempt_count.fetch_add(1, std::memory_order_relaxed);
    awaiting_response = true;
    response_deadline = now + pdMS_TO_TICKS(100);
}

static uint8_t crc8(const uint8_t *data, size_t length);

static bool send_keyboard_packet_unchecked(const uint8_t report[8])
{
    if (report == nullptr) return false;
    uint8_t packet[12] = {};
    packet[0] = KEYBOARD_PACKET_START;
    packet[1] = KEYBOARD_PACKET_PAYLOAD_LENGTH;
    packet[2] = keyboard_packet_sequence++;
    memcpy(&packet[3], report, 8);
    packet[11] = crc8(&packet[1], 10);
    return write_hid_uart(packet, sizeof(packet));
}

static void send_keyboard_packet(const uint8_t report[8])
{
    if (gamepad_legacy_passthrough_enabled()) {
        (void)send_keyboard_packet_unchecked(report);
    }
}

static bool enqueue_mouse_event(const MouseEvent &event, bool supersede_backlog = false)
{
    if (mouse_events == nullptr) {
        return false;
    }
    const UBaseType_t pending = uxQueueMessagesWaiting(mouse_events);
    if (supersede_backlog && pending >= RELEASE_BACKLOG_LIMIT) {
        saturating_add(mouse_queue_drop_count, static_cast<uint32_t>(pending));
        xQueueReset(mouse_events);
    }
    if (xQueueSend(mouse_events, &event, 0) != pdPASS) {
        if (!event.physical) {
            saturating_increment(mouse_queue_drop_count);
            return false;
        }
        // A physical release/current button state must never sit behind a
        // stale saturated backlog. Movement may be coalesced only here.
        const UBaseType_t stale = uxQueueMessagesWaiting(mouse_events);
        saturating_add(mouse_queue_drop_count, static_cast<uint32_t>(stale));
        xQueueReset(mouse_events);
        if (xQueueSend(mouse_events, &event, 0) != pdPASS) {
            saturating_increment(mouse_queue_drop_count);
            return false;
        }
    }
    record_queue_high_water(mouse_events, mouse_queue_high_water);
    return true;
}

static bool enqueue_legacy_motion(int32_t x, int32_t y)
{
    // The legacy desktop movement command retains its previous semantics.
    // Split oversized deltas so no individual UART packet saturates silently.
    bool accepted = true;
    while (x != 0 || y != 0) {
        const int32_t step_x = x > INT16_MAX ? INT16_MAX : (x < INT16_MIN ? INT16_MIN : x);
        const int32_t step_y = y > INT16_MAX ? INT16_MAX : (y < INT16_MIN ? INT16_MIN : y);
        accepted = enqueue_mouse_event({MOUSE_EVENT_REPORT,
                                        current_physical_buttons.load(std::memory_order_relaxed),
                                        step_x, step_y, 0, 0, 0, 0, false}) && accepted;
        x -= step_x;
        y -= step_y;
    }
    return accepted;
}

static int16_t clamp_int16(int32_t value, uint8_t *flags)
{
    if (value > INT16_MAX) {
        *flags |= 1u << 2;
        return INT16_MAX;
    }
    if (value < INT16_MIN) {
        *flags |= 1u << 2;
        return INT16_MIN;
    }
    return static_cast<int16_t>(value);
}

static int32_t saturating_add_int32_int16(int32_t value, int16_t overlay)
{
    const int64_t sum = static_cast<int64_t>(value) + overlay;
    if (sum > INT32_MAX) return INT32_MAX;
    if (sum < INT32_MIN) return INT32_MIN;
    return static_cast<int32_t>(sum);
}

static int8_t clamp_int8(int32_t value, uint8_t *flags)
{
    if (value > INT8_MAX) {
        *flags |= 1u << 2;
        return INT8_MAX;
    }
    if (value < INT8_MIN) {
        *flags |= 1u << 2;
        return INT8_MIN;
    }
    return static_cast<int8_t>(value);
}

static bool send_mouse_packet_unchecked(const MouseEvent &event)
{
    uint8_t flags = event.flags;
    const int16_t x = clamp_int16(event.x, &flags);
    const int16_t y = clamp_int16(event.y, &flags);
    const int8_t wheel = clamp_int8(event.wheel, &flags);
    const int8_t pan = clamp_int8(event.pan, &flags);
    uint8_t packet[13] = {
        MOUSE_PACKET_START,
        MOUSE_PACKET_PAYLOAD_LENGTH,
        mouse_packet_sequence++,
        event.type,
        event.buttons,
        static_cast<uint8_t>(x & 0xFF),
        static_cast<uint8_t>((static_cast<uint16_t>(x) >> 8) & 0xFF),
        static_cast<uint8_t>(y & 0xFF),
        static_cast<uint8_t>((static_cast<uint16_t>(y) >> 8) & 0xFF),
        static_cast<uint8_t>(wheel),
        static_cast<uint8_t>(pan),
        flags,
        0,
    };
    packet[12] = crc8(&packet[1], 11);
    return write_hid_uart(packet, sizeof(packet));
}

static bool send_mouse_packet(const MouseEvent &event)
{
    if (gamepad_legacy_passthrough_enabled()) {
        return send_mouse_packet_unchecked(event);
    }
    return false;
}

static uint8_t compose_apex_mouse_buttons(bool joystick_mode,
                                          uint8_t physical_buttons,
                                          uint8_t generated_buttons)
{
    // Physical LMB/RMB are represented by XInput triggers in Joystick mode.
    // Mirroring them into a generated HID release report would leave Windows
    // holding the last mouse-button state because physical releases remain on XInput.
    return joystick_mode
        ? generated_buttons
        : static_cast<uint8_t>(physical_buttons | generated_buttons);
}

static void release_downstream_hid_mouse_buttons()
{
    (void)send_mouse_packet_unchecked({
        MOUSE_EVENT_REPORT, 0, 0, 0, 0, 0,
        MOUSE_FLAG_REPORT_PROTOCOL, esp_timer_get_time(), false});
}

static void send_apex_mouse_packet(const MouseEvent &event,
                                   bool joystick_mode)
{
    if (joystick_mode) {
        // Joystick mode has no Apex motion generator. This unchecked route is
        // retained only to publish a pending neutral button report if a Mouse-
        // mode generated click was cancelled during a mode transition.
        (void)send_mouse_packet_unchecked(event);
        return;
    }
    // Preserve the established Mouse-mode jitter path unchanged.
    send_mouse_packet(event);
}

static void gamepad_runtime_on_keyboard_report(
    const pm_hid_keyboard_report_t &report)
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    (void)gamepad_runtime_on_keyboard(&gamepad_runtime, &report, false);
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (pending) notify_gamepad_tx();
}

static void gamepad_runtime_on_mouse_event(const MouseEvent &event)
{
    const bool disconnect = event.type == MOUSE_EVENT_DISCONNECTED;
    portENTER_CRITICAL(&gamepad_runtime_mux);
    (void)gamepad_runtime_on_mouse(
        &gamepad_runtime, event.buttons, event.x, event.y,
        event.wheel, event.pan, disconnect);
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (pending) notify_gamepad_tx();
}

static void gamepad_runtime_on_apex_output(const ApexGamepadOutput &output)
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    const bool applied = gamepad_runtime_set_apex_layer(
        &gamepad_runtime, &output);
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (applied && pending) notify_gamepad_tx();
}

static void release_generated_keyboard_state();

static bool apply_gamepad_input_mode(bool joystick, void *)
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    gamepad_ui_passthrough_init(&gamepad_ui_passthrough);
    const bool applied = gamepad_runtime_set_mode(&gamepad_runtime, joystick);
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (applied) {
        if (joystick) {
            // The previous firmware may have left a HID button held while its
            // physical release travelled through XInput. Entering Joystick
            // mode always publishes an unconditional downstream neutral.
            downstream_hid_mouse_neutral_requested.store(
                true, std::memory_order_release);
        }
        if (state_protocol_active_game() != nullptr &&
            state_protocol_active_game()[0] == 'A') {
            apex_runtime_set_joystick_output(
                joystick, esp_timer_get_time());
            apex_runtime_cancel_generated_output(esp_timer_get_time());
        }
        release_generated_keyboard_state();
        if (pending) notify_gamepad_tx();
    }
    return applied;
}

static void service_gamepad_runtime_keepalive(uint32_t now_ms)
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    bool native_request = false;
    const bool transition_requested =
        gamepad_ui_passthrough_peek_request(
            &gamepad_ui_passthrough, &native_request);
    const bool published = !transition_requested &&
        gamepad_runtime_service(&gamepad_runtime, now_ms);
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (published && pending) notify_gamepad_tx();
}

static void service_gamepad_ui_passthrough(bool apex_active, int64_t now_us)
{
    const bool joystick_configured =
        state_protocol_input_mode_is_joystick();
    bool requested_inventory = false;
    bool applied = false;

    portENTER_CRITICAL(&gamepad_runtime_mux);
    (void)gamepad_ui_passthrough_reconcile(
        &gamepad_ui_passthrough, apex_active, joystick_configured);
    if (gamepad_ui_passthrough_peek_request(
            &gamepad_ui_passthrough, &requested_inventory) &&
        !gamepad_runtime_has_pending_tx(&gamepad_runtime)) {
        applied = gamepad_runtime_set_inventory_layer(
            &gamepad_runtime, requested_inventory);
        if (applied) {
            gamepad_ui_passthrough_complete_request(
                &gamepad_ui_passthrough, requested_inventory);
        }
    }
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);

    if (!applied) return;
    if (apex_active) {
        apex_runtime_set_joystick_output(true, now_us);
        apex_runtime_cancel_generated_output(now_us);
    }
    release_generated_keyboard_state();
    if (pending) notify_gamepad_tx();
}

static bool apply_gamepad_mapping(const pm_gamepad_mapping_t *mapping, void *)
{
    if (mapping == nullptr) return false;
    portENTER_CRITICAL(&gamepad_runtime_mux);
    const bool applied = gamepad_runtime_set_mapping(&gamepad_runtime, mapping);
    const bool pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (applied && pending) notify_gamepad_tx();
    return applied;
}

static bool apply_gamepad_usb_toggle_bind(const char *bind, void *)
{
    if (bind == nullptr || *bind == '\0' ||
        strlen(bind) >= sizeof(gamepad_usb_toggle_bind)) {
        return false;
    }
    portENTER_CRITICAL(&gamepad_runtime_mux);
    strncpy(gamepad_usb_toggle_bind, bind,
            sizeof(gamepad_usb_toggle_bind) - 1);
    gamepad_usb_toggle_bind[sizeof(gamepad_usb_toggle_bind) - 1] = '\0';
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    return true;
}

static void apply_joystick_enabled(bool enabled)
{
    portENTER_CRITICAL(&gamepad_runtime_mux);
    const bool pending = gamepad_runtime_set_xinput_enabled(&gamepad_runtime, enabled);
    portEXIT_CRITICAL(&gamepad_runtime_mux);
    if (pending) notify_gamepad_tx();
}

static void gamepad_tx_task(void *)
{
    while (true) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (true) {
            // In native mouse mode A5/B5 physical snapshots drain first. In
            // joystick mode D5 *is* the physical output, so a continuously
            // reporting 1000 Hz mouse must never starve its own stick frame.
            const bool joystick_mode = gamepad_effective_joystick_mode();
            if (!joystick_mode &&
                ((mouse_events != nullptr &&
                  uxQueueMessagesWaiting(mouse_events) != 0U) ||
                 (keyboard_events != nullptr &&
                  uxQueueMessagesWaiting(keyboard_events) != 0U))) {
                vTaskDelay(1);
                notify_gamepad_tx();
                break;
            }

            gamepad_runtime_tx_frame_t frame = {};
            portENTER_CRITICAL(&gamepad_runtime_mux);
            const bool available =
                gamepad_runtime_take_tx_frame(&gamepad_runtime, &frame);
            portEXIT_CRITICAL(&gamepad_runtime_mux);
            if (!available) break;

            bool written = false;
            if (frame.kind == GAMEPAD_RUNTIME_TX_MOUSE) {
                written = send_mouse_packet_unchecked({
                    MOUSE_EVENT_REPORT, frame.mouse_buttons,
                    0, 0, 0, 0, MOUSE_FLAG_REPORT_PROTOCOL,
                    esp_timer_get_time(), false});
            } else if (frame.kind == GAMEPAD_RUNTIME_TX_KEYBOARD) {
                written = send_keyboard_packet_unchecked(frame.keyboard.bytes);
            } else if (frame.kind == GAMEPAD_RUNTIME_TX_GAMEPAD) {
                written = write_hid_uart(frame.gamepad_frame,
                                         sizeof(frame.gamepad_frame));
            }

            portENTER_CRITICAL(&gamepad_runtime_mux);
            (void)gamepad_runtime_complete_tx_frame(
                &gamepad_runtime, frame.token, written);
            const bool pending =
                gamepad_runtime_has_pending_tx(&gamepad_runtime);
            portEXIT_CRITICAL(&gamepad_runtime_mux);
            if (!written) {
                vTaskDelay(1);
            }
            if (pending) notify_gamepad_tx();
        }
    }
}

static bool enqueue_keyboard_event(const KeyboardEvent &event, bool supersede_backlog = false)
{
    if (keyboard_events == nullptr) {
        return false;
    }
    const UBaseType_t pending = uxQueueMessagesWaiting(keyboard_events);
    if (supersede_backlog && pending >= RELEASE_BACKLOG_LIMIT) {
        saturating_add(keyboard_queue_drop_count, static_cast<uint32_t>(pending));
        saturating_add(keyboard_supersede_drop_count, static_cast<uint32_t>(pending));
        ESP_LOGW("kbd_dbg", "supersede purge: dropped %u queued events",
                 static_cast<unsigned>(pending));
        xQueueReset(keyboard_events);
    }
    if (xQueueSend(keyboard_events, &event, 0) != pdPASS) {
        // Full boot reports are state snapshots. Retaining the newest state
        // is safer than retaining old transitions and losing a final release.
        const UBaseType_t stale = uxQueueMessagesWaiting(keyboard_events);
        saturating_add(keyboard_queue_drop_count, static_cast<uint32_t>(stale));
        xQueueReset(keyboard_events);
        if (xQueueSend(keyboard_events, &event, 0) != pdPASS) {
            saturating_increment(keyboard_queue_drop_count);
            return false;
        }
    }
    record_queue_high_water(keyboard_events, keyboard_queue_high_water);
    return true;
}

static bool keyboard_report_contains(const pm_hid_keyboard_report_t &report,
                                     uint8_t key)
{
    for (size_t index = 2; index < sizeof(report.bytes); ++index) {
        if (report.bytes[index] == key) {
            return true;
        }
    }
    return false;
}

static bool keyboard_report_has_pressed_keys(const pm_hid_keyboard_report_t &report)
{
    if (report.bytes[0] != 0) {
        return true;
    }
    for (size_t index = 2; index < sizeof(report.bytes); ++index) {
        if (report.bytes[index] != 0) {
            return true;
        }
    }
    return false;
}

static bool keyboard_report_releases(const pm_hid_keyboard_report_t &previous,
                                     const pm_hid_keyboard_report_t &current)
{
    if ((previous.bytes[0] & static_cast<uint8_t>(~current.bytes[0])) != 0) {
        return true;
    }
    for (size_t index = 2; index < sizeof(previous.bytes); ++index) {
        const uint8_t key = previous.bytes[index];
        if (key != 0 && !keyboard_report_contains(current, key)) {
            return true;
        }
    }
    return false;
}

static bool keyboard_report_presses_lock_key(
    const pm_hid_keyboard_report_t &previous,
    const pm_hid_keyboard_report_t &current)
{
    static constexpr uint8_t LOCK_KEYS[] = {0x39, 0x47, 0x53};
    for (const uint8_t key : LOCK_KEYS) {
        if (keyboard_report_contains(current, key) &&
            !keyboard_report_contains(previous, key)) {
            return true;
        }
    }
    return false;
}

static void enqueue_mouse_disconnect()
{
    if (mouse_events == nullptr) {
        return;
    }
    xQueueReset(mouse_events);
    const MouseEvent neutral = {
        MOUSE_EVENT_DISCONNECTED, 0, 0, 0, 0, 0,
        MOUSE_FLAG_REPORT_PROTOCOL, esp_timer_get_time(), true,
    };
    if (xQueueSend(mouse_events, &neutral, 0) != pdPASS) {
        saturating_increment(mouse_queue_drop_count);
    }
    record_queue_high_water(mouse_events, mouse_queue_high_water);
}

static void enqueue_keyboard_disconnect(uint8_t source_index)
{
    if (keyboard_events == nullptr || source_index >= MAX_KEYBOARD_INTERFACES) {
        return;
    }
    KeyboardEvent neutral = {};
    neutral.received_us = esp_timer_get_time();
    neutral.source_index = source_index;
    neutral.disconnect = true;
    memset(&last_physical_keyboard_inputs[source_index], 0,
           sizeof(last_physical_keyboard_inputs[source_index]));
    // A source disconnect must not erase queued state from another keyboard.
    // The generic newest-snapshot overflow policy remains safe because this
    // event identifies exactly which source becomes neutral.
    (void)enqueue_keyboard_event(neutral, false);
}

static void pm_protocol_output(const uint8_t *bytes, size_t length)
{
    if (rp_responses == nullptr || bytes == nullptr || length == 0) {
        return;
    }
    for (size_t offset = 0; offset < length; offset += LINK_FRAGMENT_DATA) {
        const size_t chunk_length = (length - offset) > LINK_FRAGMENT_DATA ? LINK_FRAGMENT_DATA : (length - offset);
        ResponseFragment fragment = {};
        fragment.flags = (offset == 0 ? LINK_FLAG_START : 0)
            | (offset + chunk_length == length ? LINK_FLAG_END : 0);
        fragment.length = static_cast<uint8_t>(chunk_length);
        memcpy(fragment.data, bytes + offset, chunk_length);
        // Back pressure here is intentional: an archive is streamed only as
        // fast as the desktop consumes it through HID.
        xQueueSend(rp_responses, &fragment, portMAX_DELAY);
    }
}

static void pm_protocol_event_output(const uint8_t *bytes, size_t length)
{
    if (rp_event_responses == nullptr || bytes == nullptr || length == 0) return;
    const size_t fragments = (length + LINK_FRAGMENT_DATA - 1) / LINK_FRAGMENT_DATA;
    // Admission is all-or-nothing: accepting only the first half of an event
    // would make the RP2040 acknowledge a fragment that can never be retried.
    if (uxQueueSpacesAvailable(rp_event_responses) < fragments) return;
    for (size_t offset = 0; offset < length; offset += LINK_FRAGMENT_DATA) {
        const size_t chunk_length = (length - offset) > LINK_FRAGMENT_DATA ? LINK_FRAGMENT_DATA : (length - offset);
        ResponseFragment fragment = {};
        fragment.flags = (offset == 0 ? LINK_FLAG_START : 0)
            | (offset + chunk_length == length ? LINK_FLAG_END : 0);
        fragment.length = static_cast<uint8_t>(chunk_length);
        memcpy(fragment.data, bytes + offset, chunk_length);
        xQueueSend(rp_event_responses, &fragment, 0);
    }
}

static void direct_uart_output(const uint8_t *bytes, size_t length)
{
    if (desktop_uart_mutex != nullptr) xSemaphoreTake(desktop_uart_mutex, portMAX_DELAY);
    uart_write_bytes(DESKTOP_UART, reinterpret_cast<const char *>(bytes), length);
    if (desktop_uart_mutex != nullptr) xSemaphoreGive(desktop_uart_mutex);
}

static void response_uart_task(void *)
{
    enum class ResponseStream : uint8_t { None, Event, Command };
    ResponseStream active_stream = ResponseStream::None;
    // Command replies (including SUBSCRIBE's READY) always get the first
    // slot.  Events remain independently queued and are selected once the
    // command response has been admitted, so an initial snapshot cannot
    // starve the request that enables it.
    bool prefer_event = false;
    while (true) {
        if (rp_response_reset_requested) {
            rp_response_reset_requested = false;
            xQueueReset(rp_response_acks);
            xQueueReset(rp_responses);
            xQueueReset(rp_event_responses);
            active_stream = ResponseStream::None;
            prefer_event = true;
            if (rp_reset_ack_requested) {
                rp_reset_ack_requested = false;
                const uint8_t acknowledgement = 1;
                send_control_frame_with_sequence(LINK_TYPE_RESET_ACK, &acknowledgement,
                                                 sizeof(acknowledgement), control_packet_sequence++);
            }
        }
        ResponseFragment fragment = {};
        bool received = false;
        if (active_stream == ResponseStream::Event) {
            // A context switch or parameter transaction can enqueue a
            // command response while an unsolicited event is being retried.
            // Finish the current event fragment, then give the command
            // stream the next slot; otherwise L/Q/S can sit behind a stale
            // event long enough for the desktop's reply deadline to expire.
            if (uxQueueMessagesWaiting(rp_responses) > 0) {
                active_stream = ResponseStream::None;
                prefer_event = false;
                continue;
            }
            received = xQueueReceive(rp_event_responses, &fragment, pdMS_TO_TICKS(20)) == pdPASS;
        } else if (active_stream == ResponseStream::Command) {
            received = xQueueReceive(rp_responses, &fragment, pdMS_TO_TICKS(20)) == pdPASS;
        } else if (prefer_event) {
            received = xQueueReceive(rp_event_responses, &fragment, 0) == pdPASS;
            if (received) {
                active_stream = ResponseStream::Event;
                prefer_event = false;
            } else if (xQueueReceive(rp_responses, &fragment, pdMS_TO_TICKS(20)) == pdPASS) {
                received = true;
                active_stream = ResponseStream::Command;
                prefer_event = true;
            }
        } else {
            received = xQueueReceive(rp_responses, &fragment, 0) == pdPASS;
            if (received) {
                active_stream = ResponseStream::Command;
                prefer_event = true;
            } else if (xQueueReceive(rp_event_responses, &fragment, pdMS_TO_TICKS(20)) == pdPASS) {
                received = true;
                active_stream = ResponseStream::Event;
                prefer_event = false;
            }
        }
        if (!received) {
            continue;
        }
        uint8_t payload[LINK_MAX_PAYLOAD] = {fragment.flags, fragment.length};
        memcpy(&payload[2], fragment.data, fragment.length);
        xQueueReset(rp_response_acks);
        // Retries must keep the same link sequence.  RP2040 uses the
        // sequence plus payload as the fragment identity, so assigning a new
        // sequence to a retry would make the same bytes appear as duplicates
        // and corrupt a long restore stream.
        const uint8_t sequence = control_packet_sequence++;
        // RP2040 acknowledges after Windows fetches the Feature Report.
        // If an ACK or fragment is dropped over UART, retransmit after 50ms.
        bool cancelled = false;
        bool acknowledged = false;
        bool dropped_event = false;
        uint32_t retry_count = 0;
        while (!acknowledged) {
            if (rp_response_reset_requested) {
                cancelled = true;
                break;
            }
            send_control_frame_with_sequence(LINK_TYPE_RESPONSE, payload, fragment.length + 2, sequence);
            uint8_t acknowledgement_sequence = 0;
            if (xQueueReceive(rp_response_acks, &acknowledgement_sequence, pdMS_TO_TICKS(50)) == pdPASS &&
                acknowledgement_sequence == sequence) {
                acknowledged = true;
                break;
            }
            // An unsolicited event must never hold the command response
            // stream hostage forever. If the bridge stopped accepting one
            // event fragment while a stale USB IN transfer is discarded,
            // reset only the RP link and let queued S/Q/L replies through.
            // The desktop observes the sequence gap and requests a fresh
            // runtime snapshot after the link is healthy again.
            if (active_stream == ResponseStream::Event && ++retry_count >= 20) {
                ESP_LOGW(TAG, "event fragment stalled; resetting RP2040 response link");
                const uint8_t reset = 1;
                send_control_frame_with_sequence(LINK_TYPE_RESET, &reset, sizeof(reset), control_packet_sequence++);
                xQueueReset(rp_response_acks);
                xQueueReset(rp_event_responses);
                active_stream = ResponseStream::None;
                prefer_event = false;
                dropped_event = true;
                break;
            }
        }
        if (dropped_event) {
            continue;
        }
        if ((fragment.flags & LINK_FLAG_END) != 0) {
            active_stream = ResponseStream::None;
        }
        if (cancelled) {
            rp_response_reset_requested = false;
            xQueueReset(rp_response_acks);
            xQueueReset(rp_responses);
            xQueueReset(rp_event_responses);
            active_stream = ResponseStream::None;
            prefer_event = true;
            if (rp_reset_ack_requested) {
                rp_reset_ack_requested = false;
                const uint8_t reset_acknowledgement = 1;
                send_control_frame_with_sequence(LINK_TYPE_RESET_ACK, &reset_acknowledgement,
                                                 sizeof(reset_acknowledgement), control_packet_sequence++);
            }
        }
    }
}

static void reset_rp_command_assembly()
{
    memset(&rp_command_assembly, 0, sizeof(rp_command_assembly));
    rp_command_receiving = false;
}

static void drop_queued_rp_commands()
{
    if (pm_commands == nullptr) return;
    PmCommand retained[4] = {};
    size_t retained_count = 0;
    PmCommand pending = {};
    while (xQueueReceive(pm_commands, &pending, 0) == pdPASS) {
        if (pending.reply_route != PmReplyRoute::Rp2040 && retained_count < 4) {
            retained[retained_count++] = pending;
        }
    }
    for (size_t index = 0; index < retained_count; ++index) {
        (void)xQueueSend(pm_commands, &retained[index], 0);
    }
}

static void drop_queued_ble_commands()
{
    if (pm_commands == nullptr) return;
    PmCommand retained[4] = {};
    size_t retained_count = 0;
    PmCommand pending = {};
    while (xQueueReceive(pm_commands, &pending, 0) == pdPASS) {
        if (pending.reply_route != PmReplyRoute::Ble && retained_count < 4) {
            retained[retained_count++] = pending;
        }
    }
    for (size_t index = 0; index < retained_count; ++index) {
        (void)xQueueSend(pm_commands, &retained[index], 0);
    }
}

static bool enqueue_ble_pm_command(const uint8_t *bytes, size_t length)
{
    if (pm_commands == nullptr || bytes == nullptr ||
        length >= PM1_COMMAND_MAX) {
        return false;
    }
    PmCommand command = {};
    command.reply_route = PmReplyRoute::Ble;
    command.length = length;
    if (length > 0) memcpy(command.data, bytes, length);
    return xQueueSend(pm_commands, &command, 0) == pdPASS;
}

static void reset_ble_pm_route()
{
    state_protocol_cancel_route(StateProtocolRoute::Ble);
    state_protocol_reset_route(StateProtocolRoute::Ble);
    drop_queued_ble_commands();
}

static void enqueue_pm_command_fragment(const uint8_t *payload, size_t payload_length)
{
    if (payload_length < 2) {
        return;
    }
    const uint8_t flags = payload[0];
    const uint8_t data_length = payload[1];
    if (data_length > LINK_FRAGMENT_DATA || static_cast<size_t>(data_length) + 2 > payload_length) {
        return;
    }
    if ((flags & LINK_FLAG_START) != 0) {
        rp_command_assembly.reply_route = PmReplyRoute::Rp2040;
        rp_command_assembly.length = 0;
        rp_command_receiving = true;
    }
    if (!rp_command_receiving || rp_command_assembly.length + data_length > sizeof(rp_command_assembly.data)) {
        reset_rp_command_assembly();
        return;
    }
    memcpy(rp_command_assembly.data + rp_command_assembly.length, payload + 2, data_length);
    rp_command_assembly.length += data_length;
    if ((flags & LINK_FLAG_END) != 0) {
        (void)xQueueSend(pm_commands, &rp_command_assembly, portMAX_DELAY);
        reset_rp_command_assembly();
    }
}

static void direct_uart_protocol_task(void *)
{
    PmCommand command = {};
    command.reply_route = PmReplyRoute::DirectUart;
    while (true) {
        uint8_t value = 0;
        if (uart_read_bytes(DESKTOP_UART, &value, 1, pdMS_TO_TICKS(100)) != 1) {
            continue;
        }
        if (value == '\r') {
            continue;
        }
        if (value == '\n') {
            if (command.length > 0) {
                xQueueSend(pm_commands, &command, portMAX_DELAY);
                command.length = 0;
            }
        } else if (command.length + 1 >= sizeof(command.data)) {
            static const char error[] = "PM1 ERROR COMMAND line too long\n";
            direct_uart_output(reinterpret_cast<const uint8_t *>(error), sizeof(error) - 1);
            command.length = 0;
        } else {
            command.data[command.length++] = value;
        }
    }
}

static void handle_control_packet(const uint8_t *packet, size_t length)
{
    if (length < 6 || packet[1] > LINK_MAX_PAYLOAD || length != 5 + packet[1] ||
        crc8(&packet[1], 3 + packet[1]) != packet[length - 1]) {
        return;
    }
    const uint8_t type = packet[3];
    if (type == LINK_TYPE_COMMAND) {
        enqueue_pm_command_fragment(&packet[4], packet[1]);
    } else if (type == LINK_TYPE_RESPONSE_ACK) {
        if (packet[1] >= 2 && packet[4] == 1) {
            const uint8_t acknowledgement_sequence = packet[5];
            xQueueSend(rp_response_acks, &acknowledgement_sequence, 0);
        }
    } else if (type == LINK_TYPE_RESET) {
        // A new desktop HID session can arrive while the previous one was
        // interrupted mid-stream.  Abort the in-flight retransmission and
        // discard queued response fragments before accepting new commands.
        // Also clear the ESP32-side subscription: otherwise the old route
        // keeps pumping event-ring entries into a dead RP2040 session and a
        // reconnect sees sequence gaps/timeouts before its READY response.
        state_protocol_cancel_route(StateProtocolRoute::Rp2040);
        state_protocol_reset_route(StateProtocolRoute::Rp2040);
        reset_rp_command_assembly();
        drop_queued_rp_commands();
        rp_response_reset_requested = true;
        rp_reset_ack_requested = true;
        xQueueReset(rp_response_acks);
    } else if (type == LINK_TYPE_HID_UART_PROBE_ACK) {
        dedicated_hid_tx_to_rp_ready.store(true, std::memory_order_release);
        host_status_dirty.store(true, std::memory_order_release);
    }
}

static void rp_uart_rx_task(void *)
{
    uint8_t packet[LINK_MAX_PACKET] = {};
    size_t packet_length = 0;
    size_t bytes_since_yield = 0;
    while (true) {
        uint8_t value = 0;
        if (uart_read_bytes(RP2040_UART, &value, 1, pdMS_TO_TICKS(10)) != 1) {
            packet_length = 0;
            bytes_since_yield = 0;
            continue;
        }
        ++bytes_since_yield;
        if (packet_length == 0) {
            if (value == LINK_PACKET_START) {
                packet[packet_length++] = value;
            }
        } else {
            packet[packet_length++] = value;
            if (packet_length == 2 && (packet[1] == 0 || packet[1] > LINK_MAX_PAYLOAD)) {
                packet_length = 0;
            } else if (packet_length >= 2 && packet_length == 5 + packet[1]) {
                handle_control_packet(packet, packet_length);
                packet_length = 0;
            } else if (packet_length >= sizeof(packet)) {
                packet_length = 0;
            }
        }
        // A malformed or continuously active UART stream can otherwise take
        // every scheduling slice because uart_read_bytes() returns at once.
        // Yield periodically even when the parser is between packet frames;
        // this keeps the USB-host and idle tasks runnable without adding a
        // delay to every byte of a valid frame.
        if (bytes_since_yield >= 32) {
            bytes_since_yield = 0;
            vTaskDelay(1);
        }
    }
}

static void pm_command_task(void *)
{
    while (true) {
        PmCommand command = {};
        if (xQueueReceive(pm_commands, &command, portMAX_DELAY) == pdPASS) {
            StateProtocolRoute route = StateProtocolRoute::Rp2040;
            ProtocolOutputCallback output = pm_protocol_output;
            if (command.reply_route == PmReplyRoute::DirectUart) {
                route = StateProtocolRoute::DirectUart;
                output = direct_uart_output;
            } else if (command.reply_route == PmReplyRoute::Ble) {
                route = StateProtocolRoute::Ble;
                output = ble_transport_reply_output;
            }
            state_protocol_process_line(command.data, command.length, route, output);
        }
    }
}

static void profile_reload_task(void *)
{
    while (true) {
        state_protocol_process_pending_profile_reload();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void background_flush_task(void *)
{
    while (true) {
        if (host_status_dirty.exchange(false, std::memory_order_acq_rel)) {
            state_protocol_mark_host_changed();
        }
        state_protocol_flush_runtime_persistence();
        state_protocol_flush_events();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

struct RustRuntimeVisibleState {
    bool macro_enabled;
    bool streaming;
    bool crouching;
    bool keyboard_crouch;
    bool keyboard_ads;
    char active_profile[64];
};

static RustRuntimeVisibleState rust_runtime_visible_state()
{
    RustRuntimeVisibleState state = {
        .macro_enabled = profile_runtime_macro_enabled(),
        .streaming = profile_runtime_is_streaming(),
        .crouching = profile_runtime_is_crouching(),
        .keyboard_crouch = profile_runtime_keyboard_crouch(),
        .keyboard_ads = profile_runtime_keyboard_ads(),
        .active_profile = {},
    };
    const char *active_profile = profile_runtime_active_profile();
    if (active_profile != nullptr) {
        strncpy(state.active_profile, active_profile,
                sizeof(state.active_profile) - 1);
    }
    return state;
}

static bool rust_runtime_visible_state_changed(
    const RustRuntimeVisibleState &before,
    const RustRuntimeVisibleState &after)
{
    return before.macro_enabled != after.macro_enabled ||
           before.streaming != after.streaming ||
           before.crouching != after.crouching ||
           before.keyboard_crouch != after.keyboard_crouch ||
           before.keyboard_ads != after.keyboard_ads ||
           strcmp(before.active_profile, after.active_profile) != 0;
}

static void persist_profile_runtime_edges()
{
    bool macro_enabled = true;
    if (profile_runtime_take_macro_enabled_change(&macro_enabled)) {
        state_protocol_store_macro_enabled(macro_enabled);
    }
    char active_profile[64] = {};
    if (profile_runtime_take_active_profile_change(
            active_profile, sizeof(active_profile))) {
        state_protocol_store_active_profile(active_profile);
    }
}

static void process_physical_mouse_runtime(MouseEvent &event)
{
    const uint8_t previous_buttons =
        current_physical_buttons.load(std::memory_order_relaxed);
    current_physical_buttons.store(event.buttons, std::memory_order_relaxed);
    const uint8_t pressed_buttons = static_cast<uint8_t>(
        event.buttons & static_cast<uint8_t>(~previous_buttons));
    for (uint8_t bit = 0; bit < 8; ++bit) {
        if ((pressed_buttons & static_cast<uint8_t>(1U << bit)) != 0) {
            // Legacy string binding capture used to listen only to the
            // keyboard path. Mouse buttons are physical HID inputs too, and
            // must be offered to the same capture session so a lost ADS or
            // profile bind can be restored as "Mouse Right", "Mouse 4", etc.
            static const char *const labels[] = {
                "Mouse Left", "Mouse Right", "Mouse Middle", "Mouse 4",
                "Mouse 5", "Mouse 6", "Mouse 7", "Mouse 8",
            };
            const uint8_t button = static_cast<uint8_t>(bit + 1U);
            state_protocol_capture_physical_binding(button, labels[bit]);
            state_protocol_capture_physical_source(
                static_cast<uint16_t>(PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1 + bit));
        }
    }
    if (event.wheel > 0) {
        state_protocol_capture_physical_source(PM_GAMEPAD_SOURCE_WHEEL_UP);
    } else if (event.wheel < 0) {
        state_protocol_capture_physical_source(PM_GAMEPAD_SOURCE_WHEEL_DOWN);
    }
    if (event.pan < 0) {
        state_protocol_capture_physical_source(PM_GAMEPAD_SOURCE_WHEEL_LEFT);
    } else if (event.pan > 0) {
        state_protocol_capture_physical_source(PM_GAMEPAD_SOURCE_WHEEL_RIGHT);
    }
    profile_runtime_trace_update_capture_window(event.buttons);
    profile_runtime_trace_record_physical(event.received_us, event.x, event.y);
    const bool apex_active = state_protocol_active_game() != nullptr &&
                             state_protocol_active_game()[0] == 'A';
    if (apex_active) {
        if (gamepad_native_ui_passthrough_active()) {
            return;
        }
        int16_t overlay_x = 0;
        int16_t overlay_y = 0;
        apex_runtime_on_mouse_report(event.buttons, event.x, event.y,
                                     static_cast<int8_t>(event.wheel),
                                     event.received_us, &overlay_x, &overlay_y,
                                     gamepad_effective_joystick_mode());
        event.x = saturating_add_int32_int16(event.x, overlay_x);
        event.y = saturating_add_int32_int16(event.y, overlay_y);
        if (apex_runtime_has_runtime_change()) {
            state_protocol_mark_runtime_changed();
        }
        return;
    }

    const RustRuntimeVisibleState before = rust_runtime_visible_state();
    profile_runtime_on_mouse_report(event.buttons,
                                    static_cast<int8_t>(event.wheel));
    const RustRuntimeVisibleState after = rust_runtime_visible_state();
    persist_profile_runtime_edges();
    if (rust_runtime_visible_state_changed(before, after)) {
        state_protocol_mark_runtime_changed();
    }
}

static void publish_pending_keyboard_state()
{
    pm_hid_keyboard_report_t merged = {};
    if (hid_keyboard_layers_take_merged(&keyboard_layers, &merged)) {
        send_keyboard_packet(merged.bytes);
    }
}

static void release_generated_keyboard_state()
{
    const pm_hid_keyboard_report_t neutral = {};
    if (hid_keyboard_layers_set_generated(&keyboard_layers, &neutral)) {
        publish_pending_keyboard_state();
    }
}

static bool keyboard_report_contains_usage(
    const pm_hid_keyboard_report_t &report, uint8_t usage)
{
    if (usage < 0x04) return false;
    for (size_t index = 2; index < sizeof(report.bytes); ++index) {
        if (report.bytes[index] == usage) return true;
    }
    return false;
}

static void process_physical_key_edge(uint8_t usage, bool pressed)
{
    if (pressed) {
        state_protocol_capture_physical_source(usage);
    }
    const bool apex_active = state_protocol_active_game() != nullptr &&
                             state_protocol_active_game()[0] == 'A';
    const bool joystick_configured =
        state_protocol_input_mode_is_joystick();
    portENTER_CRITICAL(&gamepad_runtime_mux);
    (void)gamepad_ui_passthrough_on_key_edge(
        &gamepad_ui_passthrough, usage, pressed, apex_active,
        joystick_configured);
    portEXIT_CRITICAL(&gamepad_runtime_mux);

    const char *label = pm_hid_keyboard_usage_label(usage);
    if (label == nullptr) return;
    if (pressed) {
        bool toggled = false;
        bool pending = false;
        bool joystick_enabled = true;
        portENTER_CRITICAL(&gamepad_runtime_mux);
        if (strcmp(label, gamepad_usb_toggle_bind) == 0) {
            toggled = gamepad_runtime_set_xinput_enabled(
                &gamepad_runtime, !gamepad_runtime.xinput_enabled);
            pending = gamepad_runtime_has_pending_tx(&gamepad_runtime);
            joystick_enabled = gamepad_runtime.xinput_enabled;
        }
        portEXIT_CRITICAL(&gamepad_runtime_mux);
        if (toggled) {
            if (pending) notify_gamepad_tx();
            state_protocol_store_joystick_enabled(joystick_enabled);
        }
    }
    if (apex_active) {
        if (gamepad_native_ui_passthrough_active()) return;
        apex_runtime_on_physical_keyboard_binding(label, pressed,
                                                  esp_timer_get_time());
        if (apex_runtime_has_runtime_change()) {
            state_protocol_mark_runtime_changed();
        }
    } else {
        const RustRuntimeVisibleState before = rust_runtime_visible_state();
        profile_runtime_on_keyboard_binding(label, pressed);
        const RustRuntimeVisibleState after = rust_runtime_visible_state();
        persist_profile_runtime_edges();
        if (rust_runtime_visible_state_changed(before, after)) {
            state_protocol_mark_runtime_changed();
        }
    }
    if (pressed) {
        state_protocol_capture_physical_binding(usage, label);
    }
}

static void process_physical_keyboard_runtime(
    const pm_hid_keyboard_report_t &report)
{
    const uint8_t previous_modifiers = last_runtime_physical_keyboard.bytes[0];
    const uint8_t modifiers = report.bytes[0];
    for (uint8_t bit = 0; bit < 8; ++bit) {
        const uint8_t mask = static_cast<uint8_t>(1u << bit);
        if ((previous_modifiers & mask) != 0 && (modifiers & mask) == 0) {
            process_physical_key_edge(static_cast<uint8_t>(0xE0u + bit), false);
        }
    }
    for (size_t index = 2; index < sizeof(last_runtime_physical_keyboard.bytes); ++index) {
        const uint8_t usage = last_runtime_physical_keyboard.bytes[index];
        if (usage >= 0x04 && !keyboard_report_contains_usage(report, usage)) {
            process_physical_key_edge(usage, false);
        }
    }
    for (uint8_t bit = 0; bit < 8; ++bit) {
        const uint8_t mask = static_cast<uint8_t>(1u << bit);
        if ((previous_modifiers & mask) == 0 && (modifiers & mask) != 0) {
            process_physical_key_edge(static_cast<uint8_t>(0xE0u + bit), true);
        }
    }
    for (size_t index = 2; index < sizeof(report.bytes); ++index) {
        const uint8_t usage = report.bytes[index];
        if (usage >= 0x04 &&
            !keyboard_report_contains_usage(last_runtime_physical_keyboard, usage)) {
            process_physical_key_edge(usage, true);
        }
    }
    last_runtime_physical_keyboard = report;
}

static void mouse_uart_task(void *)
{
    uint32_t last_heartbeat = esp_log_timestamp();
    bool apex_was_active = state_protocol_active_game() != nullptr &&
                           state_protocol_active_game()[0] == 'A';
    if (gamepad_effective_joystick_mode()) {
        // Cover boot directly into persisted Joystick mode as well as live
        // mode switches handled by apply_gamepad_input_mode().
        downstream_hid_mouse_neutral_requested.store(
            true, std::memory_order_release);
    }
    while (true) {
        // Keep one scheduler tick between report batches so the USB host and
        // idle task remain runnable even when reports are already queued.
        vTaskDelay(pdMS_TO_TICKS(1));
        if (downstream_hid_mouse_neutral_requested.exchange(
                false, std::memory_order_acq_rel)) {
            release_downstream_hid_mouse_buttons();
        }
        KeyboardEvent keyboard_event = {};
        while (xQueueReceive(keyboard_events, &keyboard_event, 0) == pdPASS) {
            record_report_age(keyboard_event.received_us);
            // Debug: detect stale events that sat in the queue > 5 ms,
            // which would indicate the drain loop was blocked by apex load.
            if (keyboard_event.received_us > 0) {
                const int64_t age_us =
                    esp_timer_get_time() - keyboard_event.received_us;
                if (age_us > 5000) {
                    saturating_increment(keyboard_stale_event_count);
                    ESP_LOGW("kbd_dbg",
                             "stale kbd event: age=%lld us src=%u",
                             age_us,
                             static_cast<unsigned>(keyboard_event.source_index));
                }
            }
            if (keyboard_event.source_index >= MAX_KEYBOARD_INTERFACES) {
                continue;
            }
            physical_keyboard_sources[keyboard_event.source_index] =
                keyboard_event.disconnect ? pm_hid_keyboard_report_t{} : keyboard_event.report;
            if (keyboard_event.disconnect && state_protocol_active_game() != nullptr &&
                state_protocol_active_game()[0] == 'A') {
                apex_runtime_cancel_generated_output(keyboard_event.received_us);
            }
            pm_hid_keyboard_report_t physical_merged = {};
            (void)hid_keyboard_merge_sources(physical_keyboard_sources,
                                             MAX_KEYBOARD_INTERFACES,
                                             &physical_merged);
            (void)hid_keyboard_layers_set_physical(&keyboard_layers, &physical_merged);
            // The physical report is forwarded first. Runtime binding work and
            // capture bookkeeping never delay the keyboard packet to RP2040.
            publish_pending_keyboard_state();
            gamepad_runtime_on_keyboard_report(physical_merged);
            process_physical_keyboard_runtime(physical_merged);
        }

        MouseEvent event = {};
        while (xQueueReceive(mouse_events, &event, 0) == pdPASS) {
            record_report_age(event.received_us);
            const MouseEvent physical_snapshot = event;
            const bool joystick_mode = gamepad_effective_joystick_mode();
            if (joystick_mode &&
                ((event.type == MOUSE_EVENT_REPORT && event.physical) ||
                 event.type == MOUSE_EVENT_DISCONNECTED)) {
                // In Joystick mode the canonical state is published before
                // script/capture observation. Legacy A5 output stays gated.
                gamepad_runtime_on_mouse_event(physical_snapshot);
            }
            if (event.type == MOUSE_EVENT_REPORT && event.physical) {
                process_physical_mouse_runtime(event);
                uint8_t output_buttons = current_physical_buttons.load(std::memory_order_relaxed);
                if (state_protocol_active_game() != nullptr &&
                    state_protocol_active_game()[0] == 'A' &&
                    !gamepad_native_ui_passthrough_active()) {
                    output_buttons = static_cast<uint8_t>(
                        output_buttons | apex_runtime_generated_mouse_buttons());
                } else {
                    (void)profile_runtime_take_output_buttons(esp_timer_get_time(), &output_buttons);
                }
                event.buttons = output_buttons;
            } else if (event.type == MOUSE_EVENT_DISCONNECTED) {
                current_physical_buttons.store(0, std::memory_order_relaxed);
                if (state_protocol_active_game() != nullptr &&
                    state_protocol_active_game()[0] == 'A') {
                    apex_runtime_cancel_generated_output(event.received_us);
                }
                state_protocol_mark_runtime_changed();
            }
            send_mouse_packet(event);
            if (!joystick_mode &&
                ((physical_snapshot.type == MOUSE_EVENT_REPORT &&
                  physical_snapshot.physical) ||
                 physical_snapshot.type == MOUSE_EVENT_DISCONNECTED)) {
                // Mouse mode keeps the physical legacy packet as the first
                // externally visible action; fixed-RAM observation follows.
                gamepad_runtime_on_mouse_event(physical_snapshot);
            }
        }

        const int64_t now_us = esp_timer_get_time();
        const bool apex_active = state_protocol_active_game() != nullptr && state_protocol_active_game()[0] == 'A';
        service_gamepad_ui_passthrough(apex_active, now_us);
        const bool joystick_mode = gamepad_effective_joystick_mode();
        const bool native_ui = gamepad_native_ui_passthrough_active();
        if (apex_was_active && !apex_active) {
            // A generated E/Space/W/Shift state belongs only to Apex.  Publish
            // a neutral generated layer on the very first Rust iteration so
            // no synthetic key can remain held across a context switch.
            release_generated_keyboard_state();
            apex_runtime_cancel_generated_output(now_us);
            if (joystick_mode) {
                ApexGamepadOutput release = {};
                if (apex_runtime_take_gamepad_output(now_us, &release)) {
                    gamepad_runtime_on_apex_output(release);
                }
            }
            // Context exit still publishes a pending generated-button neutral.
            ApexMouseOutput release = {};
            if (apex_runtime_take_scheduled_mouse_output(now_us, &release)) {
                const uint8_t physical_buttons =
                    current_physical_buttons.load(std::memory_order_relaxed);
                const uint8_t release_buttons = compose_apex_mouse_buttons(
                    joystick_mode, physical_buttons,
                    release.generated_buttons);
                send_apex_mouse_packet(
                    {MOUSE_EVENT_REPORT,
                     release_buttons,
                     release.x, release.y, 0, 0,
                     MOUSE_FLAG_REPORT_PROTOCOL, now_us, false},
                    joystick_mode);
            }
        }
        apex_was_active = apex_active;
        if (apex_active && !native_ui) {
            apex_runtime_set_joystick_output(joystick_mode, now_us);
            apex_runtime_tick(now_us);
            if (apex_runtime_has_runtime_change()) {
                state_protocol_mark_runtime_changed();
            }
        }
        uint8_t output_buttons = current_physical_buttons.load(std::memory_order_relaxed);
        const bool output_buttons_changed = apex_active ? false : profile_runtime_take_output_buttons(now_us, &output_buttons);
        int16_t macro_x = 0;
        int16_t macro_y = 0;
        ApexMouseOutput apex_output = {};
        bool has_macro_event = false;
        if (apex_active && !native_ui) {
            if (joystick_mode) {
                ApexGamepadOutput gamepad_output = {};
                if (apex_runtime_take_gamepad_output(now_us,
                                                     &gamepad_output)) {
                    gamepad_runtime_on_apex_output(gamepad_output);
                }
            }
            // Mouse mode keeps its existing scheduler. Joystick mode never
            // emits Apex jitter movement.
            has_macro_event = apex_runtime_take_scheduled_mouse_output(
                now_us, &apex_output);
        } else {
            has_macro_event = profile_runtime_take_due(
                now_us, &macro_x, &macro_y);
        }
        if (apex_active && has_macro_event) {
            macro_x = apex_output.x;
            macro_y = apex_output.y;
            output_buttons = compose_apex_mouse_buttons(
                joystick_mode, output_buttons,
                apex_output.generated_buttons);
        }
        if (has_macro_event) {
            const MouseEvent generated_event = {
                MOUSE_EVENT_REPORT, output_buttons, macro_x, macro_y, 0, 0,
                MOUSE_FLAG_REPORT_PROTOCOL, now_us, false};
            bool transport_ok = false;
            if (apex_active) {
                send_apex_mouse_packet(generated_event, joystick_mode);
            } else {
                transport_ok = send_mouse_packet(generated_event);
                profile_runtime_trace_record_output(
                    now_us, macro_x, macro_y, transport_ok);
            }
        } else if (output_buttons_changed) {
            send_mouse_packet({MOUSE_EVENT_REPORT, output_buttons, 0, 0, 0, 0,
                               MOUSE_FLAG_REPORT_PROTOCOL, now_us, false});
        }
        if (apex_active && !joystick_mode && !native_ui) {
            pm_hid_keyboard_report_t generated = {};
            if (apex_runtime_take_keyboard_report(generated.bytes)) {
                (void)hid_keyboard_layers_set_generated(&keyboard_layers, &generated);
                publish_pending_keyboard_state();
            }
        }
        const uint32_t now = esp_log_timestamp();
        if (now - last_heartbeat >= MOUSE_HEARTBEAT_MS) {
            send_mouse_packet({MOUSE_EVENT_HEARTBEAT, 0, 0, 0, 0, 0, 0,
                               now_us, false});
            last_heartbeat = now;
        }
        service_gamepad_runtime_keepalive(
            static_cast<uint32_t>(now_us / 1000));
    }
}

static hid_lifecycle_role_t role_for_protocol(hid_protocol_t protocol)
{
    if (protocol == HID_PROTOCOL_MOUSE) return HID_LIFECYCLE_MOUSE;
    if (protocol == HID_PROTOCOL_KEYBOARD) return HID_LIFECYCLE_KEYBOARD;
    return HID_LIFECYCLE_ROLE_COUNT;
}

static size_t keyboard_index_for_role(hid_lifecycle_role_t role)
{
    return static_cast<size_t>(role) - static_cast<size_t>(HID_LIFECYCLE_KEYBOARD);
}

static hid_lifecycle_role_t keyboard_role_for_index(size_t index)
{
    return static_cast<hid_lifecycle_role_t>(
        static_cast<size_t>(HID_LIFECYCLE_KEYBOARD) + index);
}

static uintptr_t lifecycle_handle(hid_host_device_handle_t handle)
{
    return reinterpret_cast<uintptr_t>(handle);
}

static hid_host_device_handle_t &active_handle_for_role(hid_lifecycle_role_t role)
{
    if (role == HID_LIFECYCLE_MOUSE) return active_mouse;
    return active_keyboards[keyboard_index_for_role(role)];
}

static hid_lifecycle_role_t role_for_handle(hid_host_device_handle_t handle)
{
    const uintptr_t value = lifecycle_handle(handle);
    hid_lifecycle_role_t role = HID_LIFECYCLE_ROLE_COUNT;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    for (int index = 0; index < HID_LIFECYCLE_ROLE_COUNT; ++index) {
        const auto candidate = static_cast<hid_lifecycle_role_t>(index);
        if (hid_lifecycle_handle(&hid_lifecycle, candidate) == value) {
            role = candidate;
            break;
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return role;
}

static bool reserve_hid_slot(hid_lifecycle_role_t role,
                             hid_host_device_handle_t handle,
                             const hid_host_dev_params_t &params,
                             const pm_hid_keyboard_nkro_layout_t *nkro_layout,
                             bool bloody_boot_interface)
{
    bool reserved = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    reserved = hid_lifecycle_reserve(&hid_lifecycle, role, lifecycle_handle(handle));
    if (reserved) {
        active_handle_for_role(role) = handle;
        hid_close_states[role] = {};
        hid_transfer_recovery_states[role] = {};
        if (role == HID_LIFECYCLE_MOUSE) {
            active_mouse_addr = params.addr;
            active_mouse_iface = params.iface_num;
            latest_physical_buttons.store(0, std::memory_order_relaxed);
        } else {
            const size_t index = keyboard_index_for_role(role);
            active_keyboard_addrs[index] = params.addr;
            active_keyboard_ifaces[index] = params.iface_num;
            active_keyboard_boot_interfaces[index] =
                params.sub_class == HID_SUBCLASS_BOOT_INTERFACE;
            keyboard_bloody_boot_interfaces[index] = bloody_boot_interface;
            keyboard_report_has_ids[index] = false;
            keyboard_report_ids[index] = 0;
            if (nkro_layout != nullptr) {
                keyboard_nkro_layouts[index] = *nkro_layout;
            } else {
                memset(&keyboard_nkro_layouts[index], 0,
                       sizeof(keyboard_nkro_layouts[index]));
            }
            pm_hid_keyboard_led_mailbox_reconnect(
                &keyboard_led_mailboxes[index]);
            keyboard_interrupt_out_endpoints[index] = 0;
            keyboard_led_out_generations[index] = 0;
            keyboard_led_output_supported[index] = false;
            keyboard_led_flow_states[index] = KEYBOARD_LED_FLOW_IDLE;
            keyboard_led_pause_deadlines[index] = 0;
            memset(&last_physical_keyboard_inputs[index], 0,
                   sizeof(last_physical_keyboard_inputs[index]));
            memset(&physical_keyboard_sources[index], 0,
                   sizeof(physical_keyboard_sources[index]));
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return reserved;
}

static void release_open_reservation(hid_lifecycle_role_t role,
                                     hid_host_device_handle_t handle)
{
    portENTER_CRITICAL(&hid_lifecycle_lock);
    if (hid_lifecycle_release_open_failure(&hid_lifecycle, role, lifecycle_handle(handle))) {
        active_handle_for_role(role) = nullptr;
        hid_transfer_recovery_states[role] = {};
        if (role == HID_LIFECYCLE_MOUSE) {
            active_mouse_addr = 0;
            active_mouse_iface = 0;
        } else {
            const size_t index = keyboard_index_for_role(role);
            active_keyboard_addrs[index] = 0;
            active_keyboard_ifaces[index] = 0;
            active_keyboard_boot_interfaces[index] = false;
            keyboard_bloody_boot_interfaces[index] = false;
            memset(&keyboard_nkro_layouts[index], 0,
                   sizeof(keyboard_nkro_layouts[index]));
            pm_hid_keyboard_led_mailbox_reconnect(
                &keyboard_led_mailboxes[index]);
            keyboard_interrupt_out_endpoints[index] = 0;
            keyboard_led_out_generations[index] = 0;
            keyboard_led_output_supported[index] = false;
            keyboard_led_flow_states[index] = KEYBOARD_LED_FLOW_IDLE;
            keyboard_led_pause_deadlines[index] = 0;
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
}

static bool publish_open_slot(hid_lifecycle_role_t role,
                              hid_host_device_handle_t handle,
                              const MouseReportDescriptor *mouse_descriptor)
{
    bool published = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    if (role == HID_LIFECYCLE_MOUSE && mouse_descriptor != nullptr &&
        hid_lifecycle_state(&hid_lifecycle, role) == HID_LIFECYCLE_OPENING &&
        hid_lifecycle_handle(&hid_lifecycle, role) == lifecycle_handle(handle)) {
        active_mouse_descriptor = *mouse_descriptor;
    }
    published = hid_lifecycle_publish_open(&hid_lifecycle, role, lifecycle_handle(handle));
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return published;
}

static bool is_open_handle(hid_lifecycle_role_t role, hid_host_device_handle_t handle)
{
    bool open = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    open = hid_lifecycle_is_open(&hid_lifecycle, role) &&
           hid_lifecycle_handle(&hid_lifecycle, role) == lifecycle_handle(handle);
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return open;
}

static bool mark_hid_closing(hid_lifecycle_role_t role,
                             hid_host_device_handle_t handle,
                             bool from_callback)
{
    bool tracked = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    tracked = hid_lifecycle_mark_closing(&hid_lifecycle, role, lifecycle_handle(handle));
    if (tracked) {
        HidCloseState &close = hid_close_states[role];
        close.next_retry = 0;
        if (from_callback) {
            close.callback_seen = true;
            ++close.callback_generation;
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return tracked;
}

static bool is_closing_handle(hid_lifecycle_role_t role,
                              hid_host_device_handle_t handle)
{
    bool closing = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    closing = hid_lifecycle_state(&hid_lifecycle, role) == HID_LIFECYCLE_CLOSING &&
              hid_lifecycle_handle(&hid_lifecycle, role) == lifecycle_handle(handle);
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return closing;
}

static bool finalize_hid_close(hid_lifecycle_role_t role,
                               hid_host_device_handle_t handle)
{
    bool finalized = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    finalized = hid_lifecycle_finalize_close(&hid_lifecycle, role, lifecycle_handle(handle));
    if (finalized) {
        active_handle_for_role(role) = nullptr;
        hid_close_states[role] = {};
        hid_transfer_recovery_states[role] = {};
        if (role == HID_LIFECYCLE_MOUSE) {
            active_mouse_addr = 0;
            active_mouse_iface = 0;
            memset(&active_mouse_descriptor, 0, sizeof(active_mouse_descriptor));
        } else {
            const size_t index = keyboard_index_for_role(role);
            active_keyboard_addrs[index] = 0;
            active_keyboard_ifaces[index] = 0;
            active_keyboard_boot_interfaces[index] = false;
            keyboard_bloody_boot_interfaces[index] = false;
            keyboard_report_has_ids[index] = false;
            keyboard_report_ids[index] = 0;
            memset(&keyboard_nkro_layouts[index], 0,
                   sizeof(keyboard_nkro_layouts[index]));
            pm_hid_keyboard_led_mailbox_reconnect(
                &keyboard_led_mailboxes[index]);
            keyboard_interrupt_out_endpoints[index] = 0;
            keyboard_led_out_generations[index] = 0;
            keyboard_led_output_supported[index] = false;
            keyboard_led_flow_states[index] = KEYBOARD_LED_FLOW_IDLE;
            keyboard_led_pause_deadlines[index] = 0;
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (finalized) host_status_dirty.store(true, std::memory_order_release);
    return finalized;
}

static void neutralize_hid_role(hid_lifecycle_role_t role, bool detached)
{
    if (role == HID_LIFECYCLE_MOUSE) {
        latest_physical_buttons.store(0, std::memory_order_relaxed);
        current_physical_buttons.store(0, std::memory_order_relaxed);
        enqueue_mouse_disconnect();
        usb_host_last_event.store(MOUSE_EVENT_DISCONNECTED, std::memory_order_relaxed);
    } else {
        const size_t index = keyboard_index_for_role(role);
        enqueue_keyboard_disconnect(static_cast<uint8_t>(index));
        usb_host_last_event.store(MOUSE_EVENT_DISCONNECTED, std::memory_order_relaxed);
    }
    if (detached) {
        saturating_increment(device_detach_count);
    }
    saturating_increment(usb_host_event_count);
}

static void close_from_disconnect_callback(hid_lifecycle_role_t role,
                                           hid_host_device_handle_t handle)
{
    if (!is_closing_handle(role, handle)) {
        neutralize_hid_role(role, true);
    }
    if (!mark_hid_closing(role, handle, true)) {
        return;
    }
    // Only app_main calls blocking HID class/close APIs. This callback can run
    // concurrently with a keyboard LED SET_REPORT; deferring the second
    // close keeps the interface allocated until that control transfer exits.
    host_status_dirty.store(true, std::memory_order_release);
}

static void recover_from_transfer_error(hid_lifecycle_role_t role,
                                        hid_host_device_handle_t handle)
{
    if (role == HID_LIFECYCLE_ROLE_COUNT || is_closing_handle(role, handle)) {
        return;
    }
    if (role != HID_LIFECYCLE_MOUSE) {
        const size_t index = keyboard_index_for_role(role);
        bool led_write_caused_error = false;
        portENTER_CRITICAL(&hid_lifecycle_lock);
        led_write_caused_error = pm_hid_keyboard_led_mailbox_on_transfer_error(
            &keyboard_led_mailboxes[index]);
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        if (led_write_caused_error) {
            // The Output request did not survive until the next healthy input
            // report. Open the LED circuit until reconnect; input recovery is
            // independent and remains higher priority.
            saturating_increment(keyboard_led_failure_count);
        }
    }
    // HID 1.2.0 does not resubmit a failed IN transfer. Publish a neutral
    // state now, but retain the open interface so app_main can stop/start only
    // this endpoint. The mouse and every other hub interface remain active.
    neutralize_hid_role(role, false);
    usb_host_last_event.store(MOUSE_EVENT_ERROR, std::memory_order_relaxed);
    portENTER_CRITICAL(&hid_lifecycle_lock);
    if (hid_lifecycle_is_open(&hid_lifecycle, role) &&
        hid_lifecycle_handle(&hid_lifecycle, role) == lifecycle_handle(handle)) {
        HidTransferRecoveryState &recovery = hid_transfer_recovery_states[role];
        recovery.pending = true;
        recovery.attempts = 0;
        recovery.next_retry = 0;
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    host_status_dirty.store(true, std::memory_order_release);
}

static void retry_hid_transfer_recovery(hid_lifecycle_role_t role, TickType_t now)
{
    hid_host_device_handle_t handle = nullptr;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    HidTransferRecoveryState &recovery = hid_transfer_recovery_states[role];
    if (recovery.pending && hid_lifecycle_is_open(&hid_lifecycle, role) &&
        (recovery.next_retry == 0 ||
         static_cast<int32_t>(now - recovery.next_retry) >= 0)) {
        handle = active_handle_for_role(role);
        recovery.next_retry = now + pdMS_TO_TICKS(HID_TRANSFER_RECOVERY_RETRY_MS);
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (handle == nullptr) {
        return;
    }

    const esp_err_t stop_result = hid_host_device_stop(handle);
    const esp_err_t start_result =
        stop_result == ESP_OK ? hid_host_device_start(handle) : stop_result;
    bool recovered = false;
    bool escalate = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    HidTransferRecoveryState &after = hid_transfer_recovery_states[role];
    const bool still_same_open = hid_lifecycle_is_open(&hid_lifecycle, role) &&
                                 active_handle_for_role(role) == handle;
    if (still_same_open && stop_result == ESP_OK && start_result == ESP_OK) {
        after = {};
        recovered = true;
    } else if (still_same_open) {
        if (after.attempts != UINT8_MAX) {
            ++after.attempts;
        }
        if (after.attempts >= HID_TRANSFER_RECOVERY_MAX_ATTEMPTS) {
            after.pending = false;
            escalate = true;
        }
    } else {
        after = {};
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);

    if (recovered) {
        saturating_increment(transfer_recovery_success_count);
        state_protocol_mark_host_changed();
    } else if (escalate) {
        saturating_increment(transfer_recovery_failure_count);
        // A whole-root recycle is disruptive, but it is used only after three
        // local endpoint restarts fail. This is an explicit recovery period,
        // not part of the normal physical-input fast path.
        (void)mark_hid_closing(role, handle, false);
        runtime_root_recovery_requested.store(true, std::memory_order_release);
    }
    host_status_dirty.store(true, std::memory_order_release);
}

static void retry_pending_hid_transfer_recoveries()
{
    const TickType_t now = xTaskGetTickCount();
    for (int role = 0; role < HID_LIFECYCLE_ROLE_COUNT; ++role) {
        retry_hid_transfer_recovery(static_cast<hid_lifecycle_role_t>(role), now);
    }
}

static void retry_hid_close(hid_lifecycle_role_t role, TickType_t now)
{
    hid_host_device_handle_t handle = nullptr;
    uint32_t generation_before = 0;
    bool callback_seen_before = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    HidCloseState &close = hid_close_states[role];
    if (hid_lifecycle_state(&hid_lifecycle, role) == HID_LIFECYCLE_CLOSING &&
        (close.next_retry == 0 || static_cast<int32_t>(now - close.next_retry) >= 0)) {
        handle = active_handle_for_role(role);
        generation_before = close.callback_generation;
        callback_seen_before = close.callback_seen;
        close.next_retry = now + pdMS_TO_TICKS(HID_CLOSE_RETRY_MS);
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (handle == nullptr) {
        return;
    }

    const esp_err_t result = hid_host_device_close(handle);
    bool may_finalize = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    HidCloseState &close_after = hid_close_states[role];
    const bool still_closing =
        hid_lifecycle_state(&hid_lifecycle, role) == HID_LIFECYCLE_CLOSING &&
        hid_lifecycle_handle(&hid_lifecycle, role) == lifecycle_handle(handle);
    const bool callback_ran = close_after.callback_generation != generation_before;
    if (still_closing && result == ESP_OK && callback_seen_before && !callback_ran) {
        may_finalize = true;
    } else if (still_closing && result != ESP_OK) {
        ++close_after.failures;
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (may_finalize) {
        (void)finalize_hid_close(role, handle);
    }
}

static void retry_pending_hid_closes()
{
    const TickType_t now = xTaskGetTickCount();
    for (int role = 0; role < HID_LIFECYCLE_ROLE_COUNT; ++role) {
        retry_hid_close(static_cast<hid_lifecycle_role_t>(role), now);
    }
}

static bool request_keyboard_led_input_pause(
    size_t index, hid_lifecycle_role_t role,
    hid_host_device_handle_t handle)
{
    bool reserved = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    const bool physical_keyboard =
        active_keyboard_addrs[index] != 0 &&
        (active_mouse_addr == 0 ||
         active_keyboard_addrs[index] != active_mouse_addr);
    if (hid_lifecycle_is_open(&hid_lifecycle, role) &&
        active_keyboards[index] == handle && physical_keyboard &&
        active_keyboard_boot_interfaces[index] &&
        !keyboard_bloody_boot_interfaces[index] &&
        keyboard_led_output_supported[index] &&
        keyboard_interrupt_out_endpoints[index] == 0 &&
        keyboard_led_flow_states[index] == KEYBOARD_LED_FLOW_IDLE) {
        keyboard_led_flow_states[index] =
            KEYBOARD_LED_FLOW_PAUSE_REQUESTED;
        keyboard_led_pause_deadlines[index] =
            xTaskGetTickCount() +
            pdMS_TO_TICKS(KEYBOARD_LED_PAUSE_FAILSAFE_MS);
        reserved = true;
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (!reserved) {
        return false;
    }

    const esp_err_t result = hid_host_device_request_input_pause(handle);
    if (result == ESP_OK) {
        return true;
    }

    portENTER_CRITICAL(&hid_lifecycle_lock);
    if (hid_lifecycle_is_open(&hid_lifecycle, role) &&
        active_keyboards[index] == handle &&
        keyboard_led_flow_states[index] ==
            KEYBOARD_LED_FLOW_PAUSE_REQUESTED) {
        keyboard_led_flow_states[index] = KEYBOARD_LED_FLOW_IDLE;
        keyboard_led_pause_deadlines[index] = 0;
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return false;
}

static void service_keyboard_led_output()
{
    for (size_t index = 0; index < MAX_KEYBOARD_INTERFACES; ++index) {
        hid_host_device_handle_t handle = nullptr;
        uint8_t report = 0;
        uint32_t generation = 0;
        bool interrupt_out = false;
        bool bloody_boot_interface = false;
        bool request_input_pause = false;
        bool resume_without_report = false;
        const hid_lifecycle_role_t role = keyboard_role_for_index(index);
        const TickType_t now = xTaskGetTickCount();
        portENTER_CRITICAL(&hid_lifecycle_lock);
        const bool physical_keyboard =
            active_keyboard_addrs[index] != 0 &&
            (active_mouse_addr == 0 || active_keyboard_addrs[index] != active_mouse_addr);
        if (hid_lifecycle_is_open(&hid_lifecycle, role) &&
            active_keyboard_boot_interfaces[index] && physical_keyboard &&
            keyboard_led_output_supported[index]) {
            handle = active_keyboards[index];
            bloody_boot_interface = keyboard_bloody_boot_interfaces[index];
            interrupt_out = PHYSICAL_KEYBOARD_LED_INTERRUPT_OUT_ENABLED &&
                            !bloody_boot_interface &&
                            keyboard_interrupt_out_endpoints[index] != 0;
            if (bloody_boot_interface) {
                if (!pm_hid_keyboard_led_mailbox_try_begin(
                        &keyboard_led_mailboxes[index], &report,
                        &generation)) {
                    handle = nullptr;
                }
            } else if (interrupt_out) {
                if (pm_hid_keyboard_led_mailbox_try_begin(
                        &keyboard_led_mailboxes[index], &report,
                        &generation)) {
                    keyboard_led_out_generations[index] = generation;
                } else {
                    handle = nullptr;
                }
            } else if (keyboard_led_flow_states[index] ==
                       KEYBOARD_LED_FLOW_INPUT_PAUSED) {
                if (!pm_hid_keyboard_led_mailbox_try_begin(
                        &keyboard_led_mailboxes[index], &report,
                        &generation)) {
                    resume_without_report =
                        static_cast<int32_t>(
                            now - keyboard_led_pause_deadlines[index]) >= 0;
                }
            } else if (keyboard_led_flow_states[index] ==
                           KEYBOARD_LED_FLOW_IDLE &&
                       pm_hid_keyboard_led_mailbox_has_pending(
                           &keyboard_led_mailboxes[index])) {
                request_input_pause = true;
            }
        }
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        if (handle == nullptr) continue;

        if (bloody_boot_interface) {
            // Match Windows: keep Bloody's boot IN endpoint active while
            // SET_REPORT(Output, ID 0) targets the same interface. On this
            // firmware revision the boot endpoint also carries live keys, so
            // the transfer must never be stop/started around an LED update.
            const esp_err_t result = hid_class_request_set_report(
                handle, HID_REPORT_TYPE_OUTPUT, 0, &report, sizeof(report));
            bool still_same_open = false;
            portENTER_CRITICAL(&hid_lifecycle_lock);
            still_same_open = hid_lifecycle_is_open(&hid_lifecycle, role) &&
                              active_keyboards[index] == handle;
            if (still_same_open) {
                pm_hid_keyboard_led_mailbox_finish(
                    &keyboard_led_mailboxes[index], generation,
                    result == ESP_OK);
            }
            portEXIT_CRITICAL(&hid_lifecycle_lock);
            if (still_same_open) {
                if (result == ESP_OK) {
                    saturating_increment(keyboard_led_apply_count);
                } else {
                    saturating_increment(keyboard_led_failure_count);
                }
                host_status_dirty.store(true, std::memory_order_release);
            }
            continue;
        }

        if (request_input_pause) {
            (void)request_keyboard_led_input_pause(index, role, handle);
            continue;
        }

        if (interrupt_out) {
            // Preferred path: queue asynchronously on a distinct OUT endpoint.
            const esp_err_t result = hid_host_device_send_output_report(
                handle, &report, sizeof(report));
            if (result == ESP_OK) continue;

            bool still_same_open = false;
            portENTER_CRITICAL(&hid_lifecycle_lock);
            still_same_open = hid_lifecycle_is_open(&hid_lifecycle, role) &&
                              active_keyboards[index] == handle;
            if (still_same_open) {
                keyboard_led_out_generations[index] = 0;
                pm_hid_keyboard_led_mailbox_finish(
                    &keyboard_led_mailboxes[index], generation, false);
            }
            portEXIT_CRITICAL(&hid_lifecycle_lock);
            if (still_same_open) {
                saturating_increment(keyboard_led_failure_count);
            }
            host_status_dirty.store(true, std::memory_order_release);
            continue;
        }

        if (generation == 0 && !resume_without_report) {
            continue;
        }

        // Bloody accepts the Windows SET_REPORT(Output, ID 0, one byte)
        // sequence on EP0, but its boot IN path must be idle at the exact
        // transaction boundary. The interface callback pauses only after
        // delivering a complete input report; no transfer is canceled or
        // flushed, and the newest mailbox value is applied immediately here.
        esp_err_t report_result = ESP_OK;
        if (generation != 0) {
            report_result = hid_class_request_set_report(
                handle, HID_REPORT_TYPE_OUTPUT, 0, &report,
                sizeof(report));
        }
        const esp_err_t resume_result =
            hid_host_device_resume_input(handle);
        bool still_same_open = false;
        portENTER_CRITICAL(&hid_lifecycle_lock);
        still_same_open = hid_lifecycle_is_open(&hid_lifecycle, role) &&
                           active_keyboards[index] == handle;
        if (still_same_open) {
            if (generation != 0) {
                pm_hid_keyboard_led_mailbox_finish(
                    &keyboard_led_mailboxes[index], generation,
                    report_result == ESP_OK);
            }
            keyboard_led_flow_states[index] = KEYBOARD_LED_FLOW_IDLE;
            keyboard_led_pause_deadlines[index] = 0;
        }
        portEXIT_CRITICAL(&hid_lifecycle_lock);

        if (still_same_open && generation != 0) {
            if (report_result == ESP_OK) {
                saturating_increment(keyboard_led_apply_count);
            } else {
                saturating_increment(keyboard_led_failure_count);
            }
            host_status_dirty.store(true, std::memory_order_release);
        }
        if (still_same_open && resume_result != ESP_OK) {
            saturating_increment(transfer_error_count);
            recover_from_transfer_error(role, handle);
        }
    }
}

static bool expected_startup_hid_targets_ready()
{
    bool mouse_open = false;
    uint8_t keyboard_sources = 0;
    bool separate_keyboard_device = false;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    mouse_open = hid_lifecycle_is_open(&hid_lifecycle, HID_LIFECYCLE_MOUSE);
    for (size_t index = 0; index < MAX_KEYBOARD_INTERFACES; ++index) {
        if (hid_lifecycle_is_open(&hid_lifecycle, keyboard_role_for_index(index))) {
            ++keyboard_sources;
            if (!keyboard_bloody_boot_interfaces[index] &&
                active_keyboard_addrs[index] != 0 &&
                active_keyboard_addrs[index] != active_mouse_addr) {
                separate_keyboard_device = true;
            }
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return mouse_open && separate_keyboard_device &&
           keyboard_sources >= USB_STARTUP_EXPECTED_KEYBOARD_SOURCES;
}

static bool startup_usb_teardown_complete()
{
    bool all_hid_idle = true;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    for (int role = 0; role < HID_LIFECYCLE_ROLE_COUNT; ++role) {
        if (hid_lifecycle_state(&hid_lifecycle,
                                static_cast<hid_lifecycle_role_t>(role)) != HID_LIFECYCLE_IDLE) {
            all_hid_idle = false;
            break;
        }
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (!all_hid_idle) return false;

    usb_host_lib_info_t info = {};
    return usb_host_lib_info(&info) == ESP_OK && info.num_devices == 0;
}

static void publish_startup_recovery_status()
{
    bool changed = false;
    const uint8_t phase = static_cast<uint8_t>(usb_startup_recovery.phase);
    const uint8_t attempts = usb_startup_recovery_attempts(&usb_startup_recovery);
    const uint32_t failures = usb_startup_recovery_failures(&usb_startup_recovery);
    changed |= usb_startup_recovery_phase.exchange(phase, std::memory_order_acq_rel) != phase;
    changed |= usb_startup_recovery_attempt_count.exchange(attempts,
                                                           std::memory_order_acq_rel) != attempts;
    changed |= usb_startup_recovery_failure_count.exchange(failures,
                                                            std::memory_order_acq_rel) != failures;
    if (changed) host_status_dirty.store(true, std::memory_order_release);
}

static void service_usb_startup_recovery()
{
    if (usb_startup_recovery_complete(&usb_startup_recovery)) {
        ble_transport_resume_after_usb_recovery();
        return;
    }

    const uint32_t now = static_cast<uint32_t>(xTaskGetTickCount());
    const bool targets_ready = expected_startup_hid_targets_ready();
    const bool teardown_complete =
        usb_startup_recovery.phase == USB_STARTUP_RECOVERY_ROOT_PORT_OFF &&
        startup_usb_teardown_complete();
    const usb_startup_recovery_action_t action = usb_startup_recovery_poll(
        &usb_startup_recovery, now, targets_ready, teardown_complete,
        static_cast<uint32_t>(pdMS_TO_TICKS(USB_STARTUP_ENUMERATION_TIMEOUT_MS)),
        static_cast<uint32_t>(pdMS_TO_TICKS(USB_STARTUP_ROOT_PORT_OFF_MS)),
        USB_STARTUP_MAX_RECOVERY_ATTEMPTS);

    if (action != USB_STARTUP_RECOVERY_ACTION_NONE) {
        const bool enable = action == USB_STARTUP_RECOVERY_ACTION_POWER_ON;
        const esp_err_t result = usb_host_lib_set_root_port_power(enable);
        if (!enable && result == ESP_OK) {
            saturating_increment(root_port_power_off_count);
        }
        usb_startup_recovery_action_result(
            &usb_startup_recovery, action, result == ESP_OK, now,
            static_cast<uint32_t>(pdMS_TO_TICKS(USB_STARTUP_ENUMERATION_TIMEOUT_MS)),
            static_cast<uint32_t>(pdMS_TO_TICKS(USB_STARTUP_ROOT_PORT_OFF_MS)));
    }
    publish_startup_recovery_status();
}

static void service_runtime_root_recovery_request()
{
    if (!runtime_root_recovery_requested.exchange(false,
                                                    std::memory_order_acq_rel)) {
        return;
    }
    saturating_increment(runtime_root_recovery_count);
    // NimBLE is deliberately removed before the USB root port is recycled;
    // endpoint/control-pipe recovery therefore gets all internal memory and
    // cannot be delayed by radio work.
    ble_transport_suspend_for_usb_recovery();
    ble_transport_service(PM_BLE_USB_ROOT_RECOVERY);
    // Zero delay requests an immediate logical root-port recycle. The normal
    // state machine still waits for complete HID teardown before powering the
    // root port back on and bounds the number of enumeration attempts.
    usb_startup_recovery_init(&usb_startup_recovery,
                              static_cast<uint32_t>(xTaskGetTickCount()), 0);
    publish_startup_recovery_status();
}

static bool normalize_keyboard_input(size_t source_index,
                                     const uint8_t *data,
                                     size_t length,
                                     pm_hid_keyboard_report_t *report)
{
    if (source_index >= MAX_KEYBOARD_INTERFACES) return false;
    pm_hid_keyboard_nkro_layout_t nkro_layout = {};
    portENTER_CRITICAL(&hid_lifecycle_lock);
    nkro_layout = keyboard_nkro_layouts[source_index];
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    if (nkro_layout.valid) {
        return pm_hid_keyboard_normalize_nkro(
            &nkro_layout, data, length, report);
    }
    if (length == sizeof(report->bytes)) {
        return hid_keyboard_normalize_boot(data, length, false, 0, report);
    }
    if (length != sizeof(report->bytes) + 1U) {
        return false;
    }

    uint8_t expected_id = data[0];
    portENTER_CRITICAL(&hid_lifecycle_lock);
    if (!keyboard_report_has_ids[source_index]) {
        keyboard_report_has_ids[source_index] = true;
        keyboard_report_ids[source_index] = expected_id;
    } else {
        expected_id = keyboard_report_ids[source_index];
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);
    return hid_keyboard_normalize_boot(data, length, true, expected_id, report);
}

static void hid_interface_callback(hid_host_device_handle_t handle,
                                   const hid_host_interface_event_t event,
                                   void *arg)
{
    (void)arg;
    const hid_lifecycle_role_t role = role_for_handle(handle);
    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        if (role != HID_LIFECYCLE_ROLE_COUNT) {
            close_from_disconnect_callback(role, handle);
        }
        return;
    }
    if (event == HID_HOST_INTERFACE_EVENT_INPUT_PAUSED) {
        if (role == HID_LIFECYCLE_ROLE_COUNT ||
            role == HID_LIFECYCLE_MOUSE) {
            return;
        }
        const size_t index = keyboard_index_for_role(role);
        portENTER_CRITICAL(&hid_lifecycle_lock);
        if (hid_lifecycle_is_open(&hid_lifecycle, role) &&
            active_keyboards[index] == handle &&
            keyboard_led_flow_states[index] ==
                KEYBOARD_LED_FLOW_PAUSE_REQUESTED) {
            keyboard_led_flow_states[index] =
                KEYBOARD_LED_FLOW_INPUT_PAUSED;
        }
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        return;
    }
    if (event == HID_HOST_INTERFACE_EVENT_OUTPUT_REPORT ||
        event == HID_HOST_INTERFACE_EVENT_OUTPUT_ERROR) {
        if (role == HID_LIFECYCLE_ROLE_COUNT || role == HID_LIFECYCLE_MOUSE) {
            return;
        }
        const size_t index = keyboard_index_for_role(role);
        bool completed = false;
        const bool success = event == HID_HOST_INTERFACE_EVENT_OUTPUT_REPORT;
        portENTER_CRITICAL(&hid_lifecycle_lock);
        if (hid_lifecycle_is_open(&hid_lifecycle, role) &&
            active_keyboards[index] == handle &&
            keyboard_led_out_generations[index] != 0) {
            const uint32_t generation = keyboard_led_out_generations[index];
            keyboard_led_out_generations[index] = 0;
            pm_hid_keyboard_led_mailbox_finish(
                &keyboard_led_mailboxes[index], generation, success);
            completed = true;
        }
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        if (completed) {
            if (success) {
                saturating_increment(keyboard_led_apply_count);
            } else {
                saturating_increment(keyboard_led_failure_count);
            }
            host_status_dirty.store(true, std::memory_order_release);
        }
        return;
    }
    if (event == HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR) {
        saturating_increment(transfer_error_count);
        if (role != HID_LIFECYCLE_ROLE_COUNT &&
            role != HID_LIFECYCLE_MOUSE) {
            const size_t source_index = keyboard_index_for_role(role);
            bool bloody_boot_interface = false;
            bool nkro = false;
            portENTER_CRITICAL(&hid_lifecycle_lock);
            if (active_keyboards[source_index] == handle) {
                bloody_boot_interface = keyboard_bloody_boot_interfaces[source_index];
                nkro = keyboard_nkro_layouts[source_index].valid;
            }
            portEXIT_CRITICAL(&hid_lifecycle_lock);
            if (bloody_boot_interface) {
                saturating_increment(bloody_boot_transfer_error_count);
            } else if (nkro) {
                saturating_increment(bloody_nkro_transfer_error_count);
            }
        }
        recover_from_transfer_error(role, handle);
        return;
    }
    if (event != HID_HOST_INTERFACE_EVENT_INPUT_REPORT ||
        role == HID_LIFECYCLE_ROLE_COUNT || !is_open_handle(role, handle)) {
        return;
    }
    if (role != HID_LIFECYCLE_MOUSE) {
        const size_t source_index = keyboard_index_for_role(role);
        bool bloody_boot_interface = false;
        portENTER_CRITICAL(&hid_lifecycle_lock);
        bloody_boot_interface = keyboard_bloody_boot_interfaces[source_index];
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        if (bloody_boot_interface) {
            saturating_increment(bloody_boot_raw_report_count);
            // The Windows trace uses MI_02/NKRO, but this Bloody firmware
            // revision emits live key state on its boot endpoint when hosted
            // by the ESP32-S3. Keep MI_02 open for device compatibility and
            // treat the endpoint that actually reports as authoritative.
        }
    }

    uint8_t report[64] = {0};
    size_t report_length = 0;
    if (hid_host_device_get_raw_input_report_data(handle, report, sizeof(report), &report_length) != ESP_OK) {
        return;
    }
    if (role == HID_LIFECYCLE_MOUSE) {
        MouseEvent mouse_event = {};
        if (!decode_mouse_report(report, report_length, &mouse_event)) {
            saturating_increment(unsupported_report_count);
            return;
        }
        mouse_event.received_us = esp_timer_get_time();
        mouse_event.physical = true;
        const uint8_t previous_buttons =
            latest_physical_buttons.exchange(mouse_event.buttons, std::memory_order_relaxed);
        const bool releases_button =
            (previous_buttons & static_cast<uint8_t>(~mouse_event.buttons)) != 0;
        (void)enqueue_mouse_event(mouse_event, releases_button);
        saturating_increment(physical_mouse_report_count);
    } else {
        const size_t source_index = keyboard_index_for_role(role);
        bool nkro = false;
        portENTER_CRITICAL(&hid_lifecycle_lock);
        nkro = keyboard_nkro_layouts[source_index].valid;
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        if (nkro) {
            saturating_increment(bloody_nkro_raw_report_count);
        }
        KeyboardEvent keyboard_event = {};
        // Debug: check raw USB data for keycode 0x08 (physical E = Russian у)
        // before any normalization to detect keyboard-side drops.
        {
            bool raw_has_e = false;
            // Boot-format: bytes 2..7 hold keycodes; NKRO has its own bitmap
            // but the raw bytes at offset 2+ may still contain 0x08 in the
            // common Bloody layout, so scan all bytes after the report-id/mod.
            const size_t scan_from = (report_length == sizeof(keyboard_event.report.bytes) + 1U) ? 1U : 0U;
            for (size_t bi = scan_from + 2; bi < report_length; ++bi) {
                if (report[bi] == 0x08U) { raw_has_e = true; break; }
            }
            if (raw_has_e) saturating_increment(kbd_raw_e_press_count);
        }
        if (!normalize_keyboard_input(source_index, report, report_length,
                                      &keyboard_event.report)) {
            saturating_increment(unsupported_report_count);
            return;
        }
        // Debug: check normalized report for keycode 0x08.
        if (keyboard_report_contains(keyboard_event.report, 0x08U)) {
            saturating_increment(kbd_norm_e_press_count);
        }
        keyboard_event.received_us = esp_timer_get_time();
        keyboard_event.source_index = static_cast<uint8_t>(source_index);
        const bool presses_lock_key = keyboard_report_presses_lock_key(
            last_physical_keyboard_inputs[source_index],
            keyboard_event.report);
        portENTER_CRITICAL(&hid_lifecycle_lock);
        pm_hid_keyboard_led_mailbox_observe_input(
            &keyboard_led_mailboxes[source_index],
            keyboard_report_has_pressed_keys(keyboard_event.report));
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        const bool releases_key =
            keyboard_report_releases(last_physical_keyboard_inputs[source_index],
                                     keyboard_event.report);
        last_physical_keyboard_inputs[source_index] = keyboard_event.report;
        (void)enqueue_keyboard_event(keyboard_event, releases_key);
        if (presses_lock_key) {
            // Arm the pause from inside the report callback. The HID driver
            // observes it after this complete input report has been delivered
            // and before it resubmits interrupt IN, so the later LED control
            // transfer cannot race the keyboard endpoint.
            (void)request_keyboard_led_input_pause(source_index, role, handle);
        }
        saturating_increment(physical_keyboard_report_count);
    }
    saturating_increment(usb_host_event_count);
    usb_host_last_event.store(MOUSE_EVENT_REPORT, std::memory_order_relaxed);
}

static void hid_driver_callback(hid_host_device_handle_t handle,
                                const hid_host_driver_event_t event,
                                void *arg)
{
    (void)arg;
    if (event == HID_HOST_DRIVER_EVENT_CONNECTED) {
        saturating_increment(device_attach_count);
    }
    const HidEvent message = {.handle = handle, .event = event};
    if (hid_events != nullptr) {
        if (xQueueSend(hid_events, &message, 0) != pdPASS) {
            saturating_increment(open_failure_count);
        }
    }
}

static void start_hid_interface(hid_host_device_handle_t handle)
{
    hid_host_dev_params_t params = {};
    const esp_err_t params_result = hid_host_device_get_params(handle, &params);
    if (params_result != ESP_OK) {
        saturating_increment(open_failure_count);
        return;
    }
    const hid_protocol_t protocol = static_cast<hid_protocol_t>(params.proto);
    hid_host_dev_info_t info = {};
    const bool have_device_info =
        hid_host_get_device_info(handle, &info) == ESP_OK;
    const bool bloody_naraka =
        have_device_info && info.VID == BLOODY_NARAKA_VID &&
        info.PID == BLOODY_NARAKA_PID;
    const bool bloody_boot_interface =
        protocol == HID_PROTOCOL_KEYBOARD &&
        params.sub_class == HID_SUBCLASS_BOOT_INTERFACE &&
        params.iface_num == BLOODY_NARAKA_LED_INTERFACE &&
        bloody_naraka;
    const bool nkro_keyboard =
        protocol == HID_PROTOCOL_NONE &&
        params.iface_num == BLOODY_NARAKA_NKRO_INTERFACE &&
        bloody_naraka;
    // Naraka exposes a consumer/macro mouse interface before the real Corsair
    // mouse is enumerated. It must not claim the sole physical-motion slot;
    // otherwise Sabre Pro is ignored and moving it never reaches the RP2040.
    const bool bloody_auxiliary_mouse =
        protocol == HID_PROTOCOL_MOUSE && bloody_naraka;

    hid_lifecycle_role_t role = bloody_auxiliary_mouse
                                    ? HID_LIFECYCLE_ROLE_COUNT
                                    : role_for_protocol(protocol);
    if (role == HID_LIFECYCLE_ROLE_COUNT && nkro_keyboard) {
        role = HID_LIFECYCLE_KEYBOARD;
    }
    bool reserved = false;
    if (role == HID_LIFECYCLE_MOUSE) {
        reserved = reserve_hid_slot(role, handle, params, nullptr, false);
    } else if (role == HID_LIFECYCLE_KEYBOARD) {
        for (size_t index = 0; index < MAX_KEYBOARD_INTERFACES; ++index) {
            const hid_lifecycle_role_t candidate = keyboard_role_for_index(index);
            if (reserve_hid_slot(candidate, handle, params, nullptr,
                                 bloody_boot_interface)) {
                role = candidate;
                reserved = true;
                break;
            }
        }
    }
    if (role == HID_LIFECYCLE_ROLE_COUNT || !reserved) {
        saturating_increment(unsupported_interface_count);
        ESP_LOGI(TAG, "ignoring HID interface addr=%u iface=%u proto=%u", params.addr, params.iface_num, params.proto);
        return;
    }

    if (have_device_info) {
        const char *mode = role == HID_LIFECYCLE_MOUSE
                               ? "mouse"
                               : bloody_boot_interface
                                     ? "keyboard LED control"
                                     : nkro_keyboard ? "keyboard NKRO"
                                                     : "keyboard";
        ESP_LOGI(TAG, "%s connected: VID:PID %04X:%04X addr=%u iface=%u",
                 mode,
                 info.VID, info.PID, params.addr, params.iface_num);
    }
    const hid_host_device_config_t config = {
        .callback = hid_interface_callback,
        .callback_arg = nullptr,
    };
    const esp_err_t open_result = hid_host_device_open(handle, &config);
    if (open_result != ESP_OK) {
        saturating_increment(open_failure_count);
        if (open_result == ESP_ERR_NO_MEM) {
            ble_transport_endpoint_memory_failure();
            runtime_root_recovery_requested.store(true,
                                                  std::memory_order_release);
        }
        release_open_reservation(role, handle);
        return;
    }
    size_t descriptor_length = 0;
    const uint8_t *descriptor =
        hid_host_get_report_descriptor(handle, &descriptor_length);
    if (nkro_keyboard) {
        pm_hid_keyboard_nkro_layout_t nkro_layout = {};
        if (!pm_hid_report_descriptor_parse_keyboard_nkro(
                descriptor, descriptor_length, &nkro_layout)) {
            saturating_increment(unsupported_report_count);
            mark_hid_closing(role, handle, false);
            retry_hid_close(role, xTaskGetTickCount());
            return;
        }
        const size_t index = keyboard_index_for_role(role);
        portENTER_CRITICAL(&hid_lifecycle_lock);
        if (hid_lifecycle_handle(&hid_lifecycle, role) ==
            lifecycle_handle(handle)) {
            keyboard_nkro_layouts[index] = nkro_layout;
        }
        portEXIT_CRITICAL(&hid_lifecycle_lock);
    }
    if (bloody_boot_interface || nkro_keyboard) {
        // Windows initializes every Bloody HID interface with
        // SET_IDLE(duration=0, report_id=0) before submitting interrupt IN.
        // MI_02 does not emit its first NKRO report without this handshake.
        const esp_err_t idle_result =
            hid_class_request_set_idle(handle, 0, 0);
        if (idle_result != ESP_OK) {
            saturating_increment(start_failure_count);
            ESP_LOGW(TAG, "cannot initialize Bloody HID idle state: %s",
                     esp_err_to_name(idle_result));
            mark_hid_closing(role, handle, false);
            retry_hid_close(role, xTaskGetTickCount());
            return;
        }
    }
    if (role != HID_LIFECYCLE_MOUSE) {
        hid_host_output_report_info_t output_info = {};
        const uint8_t output_endpoint =
            hid_host_device_get_output_report_info(handle, &output_info) == ESP_OK
                ? output_info.endpoint_address
                : 0;
        const bool led_output_supported =
            pm_hid_report_descriptor_has_keyboard_led_output(
                descriptor, descriptor_length);
        const size_t index = keyboard_index_for_role(role);
        portENTER_CRITICAL(&hid_lifecycle_lock);
        if (hid_lifecycle_handle(&hid_lifecycle, role) ==
            lifecycle_handle(handle)) {
            keyboard_interrupt_out_endpoints[index] = output_endpoint;
            keyboard_led_output_supported[index] = led_output_supported;
        }
        portEXIT_CRITICAL(&hid_lifecycle_lock);
        ESP_LOGI(TAG, "keyboard addr=%u iface=%u LED output=%s endpoint=0x%02X",
                 params.addr, params.iface_num,
                 led_output_supported ? "yes" : "no", output_endpoint);
    }

    MouseReportDescriptor mouse_descriptor = {};
    if (role == HID_LIFECYCLE_MOUSE) {
        if (!parse_mouse_report_descriptor(descriptor, descriptor_length, &mouse_descriptor)) {
            saturating_increment(unsupported_report_count);
            mark_hid_closing(role, handle, false);
            retry_hid_close(role, xTaskGetTickCount());
            return;
        }
        const esp_err_t protocol_result =
            hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_REPORT);
        if (protocol_result != ESP_OK) {
            saturating_increment(start_failure_count);
            ESP_LOGW(TAG, "cannot select mouse report protocol: %s", esp_err_to_name(protocol_result));
        }
    } else if (params.sub_class == HID_SUBCLASS_BOOT_INTERFACE &&
               !bloody_boot_interface) {
        const esp_err_t protocol_result =
            hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_REPORT);
        if (protocol_result != ESP_OK) {
            saturating_increment(start_failure_count);
            ESP_LOGW(TAG, "cannot select keyboard report protocol: %s",
                     esp_err_to_name(protocol_result));
            mark_hid_closing(role, handle, false);
            retry_hid_close(role, xTaskGetTickCount());
            return;
        }
    }

    const esp_err_t start_result = hid_host_device_start(handle);
    if (start_result != ESP_OK) {
        saturating_increment(start_failure_count);
        if (start_result == ESP_ERR_NO_MEM) {
            ble_transport_endpoint_memory_failure();
            runtime_root_recovery_requested.store(true,
                                                  std::memory_order_release);
        }
        mark_hid_closing(role, handle, false);
        retry_hid_close(role, xTaskGetTickCount());
        return;
    }
    if (!publish_open_slot(role, handle,
                           role == HID_LIFECYCLE_MOUSE ? &mouse_descriptor : nullptr)) {
        return;
    }
    state_protocol_mark_host_changed();
    if (role == HID_LIFECYCLE_MOUSE) {
        enqueue_mouse_event({MOUSE_EVENT_CONNECTED, 0, 0, 0, 0, 0,
                             MOUSE_FLAG_REPORT_PROTOCOL, esp_timer_get_time(), true});
    }
    saturating_increment(usb_host_event_count);
    usb_host_last_event.store(MOUSE_EVENT_CONNECTED, std::memory_order_relaxed);
}

static void sample_usb_line_state_before_host_install()
{
    const gpio_config_t config = {
        .pin_bit_mask = (1ULL << GPIO_NUM_19) | (1ULL << GPIO_NUM_20),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        // Mirror the host transceiver's idle termination while sampling: a
        // full-speed hub must overpower the weak GPIO pull-down only on D+.
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&config) != ESP_OK) {
        usb_preinit_line_state.store(0x80, std::memory_order_release);
        return;
    }
    const uint8_t state = static_cast<uint8_t>(
        (gpio_get_level(GPIO_NUM_19) ? 1u : 0u) |
        (gpio_get_level(GPIO_NUM_20) ? 2u : 0u));
    usb_preinit_line_state.store(state, std::memory_order_release);
    // gpio_reset_pin() enables a pull-up on these output-capable pins. Leaving
    // those digital pull-ups active until usb_phy_new() takes ownership can
    // present SE1 (both data lines high) to the DWC root port and lose the
    // initial attach edge of an already-powered hub. Release both pads without
    // either pull so the internal USB PHY sees the hub's D+ pull-up unchanged.
    const gpio_config_t release_config = {
        .pin_bit_mask = (1ULL << GPIO_NUM_19) | (1ULL << GPIO_NUM_20),
        .mode = GPIO_MODE_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&release_config) != ESP_OK) {
        usb_preinit_line_state.store(static_cast<uint8_t>(state | 0x40u),
                                     std::memory_order_release);
    }
}

static void usb_host_task(void *arg)
{
    const usb_host_config_t config = {
        .skip_phy_setup = false,
        // A self-powered hub can keep its upstream pull-up asserted while the
        // ESP reboots. Start the root port together with the Host controller so
        // that this static attachment is sampled during controller startup.
        // The event pump remains behind the notification barrier below until
        // the HID client has registered, so enumeration cannot outrun it.
        .root_port_unpowered = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
        .enum_filter_cb = nullptr,
        .fifo_settings_custom = {
            .nptx_fifo_lines = 0,
            .ptx_fifo_lines = 0,
            .rx_fifo_lines = 0,
        },
        .peripheral_map = 0,
    };
    ESP_ERROR_CHECK(usb_host_install(&config));
    xTaskNotifyGive(static_cast<TaskHandle_t>(arg));
    configASSERT(ulTaskNotifyTake(pdTRUE, portMAX_DELAY) != 0);
    while (true) {
        uint32_t flags = 0;
        esp_err_t result = usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "USB Host event loop: %s", esp_err_to_name(result));
        }
    }
}

HostBridgeStatus host_bridge_status()
{
    const BleTransportStatus ble = ble_transport_status();
    MouseReportDescriptor descriptor = {};
    bool mouse_open = false;
    bool keyboard_open = false;
    uint8_t mouse_address = 0;
    uint8_t mouse_interface = 0;
    uint8_t keyboard_address = 0;
    uint8_t keyboard_interface = 0;
    uint8_t keyboard_led_out_endpoint = 0;
    uint8_t keyboard_sources = 0;
    portENTER_CRITICAL(&hid_lifecycle_lock);
    descriptor = active_mouse_descriptor;
    mouse_open = hid_lifecycle_is_open(&hid_lifecycle, HID_LIFECYCLE_MOUSE);
    mouse_address = active_mouse_addr;
    mouse_interface = active_mouse_iface;
    for (size_t index = 0; index < MAX_KEYBOARD_INTERFACES; ++index) {
        const hid_lifecycle_role_t role = keyboard_role_for_index(index);
        if (!hid_lifecycle_is_open(&hid_lifecycle, role)) continue;
        ++keyboard_sources;
        // Prefer a keyboard on a different USB address from the mouse. A
        // gaming mouse's macro-key interface remains merged but is not
        // presented as the primary physical keyboard in diagnostics.
        if (!keyboard_open ||
            (keyboard_address == mouse_address && active_keyboard_addrs[index] != mouse_address)) {
            keyboard_address = active_keyboard_addrs[index];
            keyboard_interface = active_keyboard_ifaces[index];
            keyboard_led_out_endpoint = keyboard_interrupt_out_endpoints[index];
        }
        keyboard_open = true;
    }
    portEXIT_CRITICAL(&hid_lifecycle_lock);

    uint8_t button_count = 0;
    for (uint8_t layout_index = 0; layout_index < descriptor.layout_count; ++layout_index) {
        const MouseReportLayout &layout = descriptor.layouts[layout_index];
        for (uint8_t button = 0; button < 8; ++button) {
            if (layout.buttons[button].valid) {
                button_count = static_cast<uint8_t>(button + 1);
            }
        }
    }
    return {
        .ready = usb_host_ready.load(std::memory_order_acquire),
        .mouse_active = mouse_open,
        .address = mouse_address,
        .interface_number = mouse_interface,
        .button_count = button_count,
        .event_count = usb_host_event_count.load(std::memory_order_relaxed),
        .last_event = usb_host_last_event.load(std::memory_order_relaxed),
        .keyboard_active = keyboard_open,
        .keyboard_address = keyboard_address,
        .keyboard_interface_number = keyboard_interface,
        .keyboard_report_count = physical_keyboard_report_count.load(std::memory_order_relaxed),
        .keyboard_source_count = keyboard_sources,
        .bloody_boot_raw_report_count =
            bloody_boot_raw_report_count.load(std::memory_order_relaxed),
        .bloody_nkro_raw_report_count =
            bloody_nkro_raw_report_count.load(std::memory_order_relaxed),
        .bloody_boot_transfer_error_count =
            bloody_boot_transfer_error_count.load(std::memory_order_relaxed),
        .bloody_nkro_transfer_error_count =
            bloody_nkro_transfer_error_count.load(std::memory_order_relaxed),
        .device_attach_count = device_attach_count.load(std::memory_order_relaxed),
        .device_detach_count = device_detach_count.load(std::memory_order_relaxed),
        .open_failure_count = open_failure_count.load(std::memory_order_relaxed),
        .start_failure_count = start_failure_count.load(std::memory_order_relaxed),
        .transfer_error_count = transfer_error_count.load(std::memory_order_relaxed),
        .transfer_recovery_success_count =
            transfer_recovery_success_count.load(std::memory_order_relaxed),
        .transfer_recovery_failure_count =
            transfer_recovery_failure_count.load(std::memory_order_relaxed),
        .mouse_report_count = physical_mouse_report_count.load(std::memory_order_relaxed),
        .mouse_queue_drop_count = mouse_queue_drop_count.load(std::memory_order_relaxed),
        .keyboard_queue_drop_count = keyboard_queue_drop_count.load(std::memory_order_relaxed),
        .keyboard_supersede_drop_count =
            keyboard_supersede_drop_count.load(std::memory_order_relaxed),
        .keyboard_stale_event_count =
            keyboard_stale_event_count.load(std::memory_order_relaxed),
        .kbd_raw_e_press_count =
            kbd_raw_e_press_count.load(std::memory_order_relaxed),
        .kbd_norm_e_press_count =
            kbd_norm_e_press_count.load(std::memory_order_relaxed),
        .mouse_queue_high_water = mouse_queue_high_water.load(std::memory_order_relaxed),
        .keyboard_queue_high_water = keyboard_queue_high_water.load(std::memory_order_relaxed),
        .unsupported_report_count = unsupported_report_count.load(std::memory_order_relaxed),
        .unsupported_interface_count = unsupported_interface_count.load(std::memory_order_relaxed),
        .maximum_report_age_us = maximum_report_age_us.load(std::memory_order_relaxed),
        .startup_recovery_phase = usb_startup_recovery_phase.load(std::memory_order_relaxed),
        .startup_recovery_attempt_count =
            usb_startup_recovery_attempt_count.load(std::memory_order_relaxed),
        .startup_recovery_failure_count =
            usb_startup_recovery_failure_count.load(std::memory_order_relaxed),
        .runtime_root_recovery_count =
            runtime_root_recovery_count.load(std::memory_order_relaxed),
        .root_port_power_off_count =
            root_port_power_off_count.load(std::memory_order_relaxed),
        .usb_preinit_line_state =
            usb_preinit_line_state.load(std::memory_order_acquire),
        .dedicated_hid_tx_to_rp_ready =
            dedicated_hid_tx_to_rp_ready.load(std::memory_order_acquire),
        .dedicated_hid_link_ready =
            dedicated_hid_link_ready.load(std::memory_order_acquire),
        .dedicated_hid_probe_attempt_count =
            dedicated_hid_probe_attempt_count.load(std::memory_order_relaxed),
        .keyboard_led_state =
            physical_keyboard_led_state.load(std::memory_order_acquire),
        .keyboard_led_out_endpoint = keyboard_led_out_endpoint,
        .keyboard_led_update_count =
            keyboard_led_update_count.load(std::memory_order_relaxed),
        .keyboard_led_apply_count =
            keyboard_led_apply_count.load(std::memory_order_relaxed),
        .keyboard_led_failure_count =
            keyboard_led_failure_count.load(std::memory_order_relaxed),
        .internal_heap_bytes = static_cast<uint32_t>(
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        .largest_internal_block_bytes = static_cast<uint32_t>(
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        .dma_heap_bytes = static_cast<uint32_t>(
            heap_caps_get_free_size(MALLOC_CAP_DMA)),
        .external_heap_bytes = static_cast<uint32_t>(
            heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        .ble_radio_running = ble.radio_running,
        .ble_host_synced = ble.host_synced,
        .ble_advertising = ble.advertising,
        .ble_connected = ble.connected,
        .ble_authorized = ble.authorized,
        .ble_owner_present = ble.owner_present,
        .ble_pairing_window_open = ble.pairing_window_open,
        .ble_connect_count = ble.connect_count,
        .ble_disconnect_count = ble.disconnect_count,
        .ble_rx_byte_count = ble.rx_byte_count,
        .ble_rx_line_count = ble.rx_line_count,
        .ble_rx_drop_count = ble.rx_drop_count,
        .ble_rx_oversize_count = ble.rx_oversize_count,
        .ble_command_count = ble.command_count,
        .ble_command_queue_high_water = ble.command_queue_high_water,
        .ble_command_latency_p95_ms = ble.command_latency_p95_ms,
        .ble_command_latency_p99_ms = ble.command_latency_p99_ms,
        .ble_reconnect_count = ble.reconnect_count,
        .ble_tx_byte_count = ble.tx_byte_count,
        .ble_tx_reply_drop_count = ble.tx_reply_drop_count,
        .ble_tx_event_drop_count = ble.tx_event_drop_count,
        .ble_security_reject_count = ble.security_reject_count,
        .ble_allocation_failure_count = ble.allocation_failure_count,
        .ble_start_failure_count = ble.start_failure_count,
        .ble_last_start_error_stage = ble.last_start_error_stage,
        .ble_last_start_error_code = ble.last_start_error_code,
        .reset_reason = static_cast<uint32_t>(esp_reset_reason()),
    };
}

extern "C" void app_main(void)
{
    // UART0 is the framed PM1 control channel. Application logging is disabled
    // at compile time by sdkconfig.defaults, before this task exists. Avoid
    // constructing ESP-IDF's dynamic per-tag log mutex here: storage startup
    // can otherwise leave that runtime-only mutex invalid and reboot before
    // the USB host is installed.

    // Mount the same LittleFS/NVS schema as the legacy Arduino firmware.
    // A mount error never triggers an erase, so an existing state is safe.
    state_protocol_init();

    uart_config_t uart_config = {};
    uart_config.baud_rate = RP2040_UART_BAUD;
    uart_config.data_bits = UART_DATA_8_BITS;
    uart_config.parity = UART_PARITY_DISABLE;
    uart_config.stop_bits = UART_STOP_BITS_1;
    uart_config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    uart_config.source_clk = UART_SCLK_DEFAULT;
    ESP_ERROR_CHECK(uart_param_config(RP2040_UART, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(RP2040_UART, RP2040_UART_TX_PIN, RP2040_UART_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(RP2040_UART, 1024, 0, 0, nullptr, 0));

    uart_config_t hid_uart_config = uart_config;
    hid_uart_config.flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS;
    hid_uart_config.rx_flow_ctrl_thresh = 64;
    ESP_ERROR_CHECK(uart_param_config(HID_UART, &hid_uart_config));
    ESP_ERROR_CHECK(uart_set_pin(HID_UART, HID_UART_TX_PIN, HID_UART_RX_PIN,
                                 HID_UART_RTS_PIN, HID_UART_CTS_PIN));
    ESP_ERROR_CHECK(uart_driver_install(HID_UART, 256, 2048, 0, nullptr, 0));

    // The desktop application talks to a directly connected ESP32 over the
    // board's UART0 at 115200 baud.  Configure it explicitly rather than
    // relying on reset-time UART defaults: without this, COM11 accepts an
    // open handle but never receives or returns PM1 commands.
    uart_config_t desktop_uart_config = {};
    desktop_uart_config.baud_rate = 115200;
    desktop_uart_config.data_bits = UART_DATA_8_BITS;
    desktop_uart_config.parity = UART_PARITY_DISABLE;
    desktop_uart_config.stop_bits = UART_STOP_BITS_1;
    desktop_uart_config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    desktop_uart_config.source_clk = UART_SCLK_DEFAULT;
    ESP_ERROR_CHECK(uart_param_config(DESKTOP_UART, &desktop_uart_config));
    const esp_err_t direct_uart_result = uart_driver_install(DESKTOP_UART, 2048, 0, 0, nullptr, 0);
    if (direct_uart_result != ESP_OK && direct_uart_result != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "direct ESP32 UART unavailable: %s", esp_err_to_name(direct_uart_result));
    }

    hid_lifecycle_init(&hid_lifecycle);
    hid_keyboard_layers_init(&keyboard_layers);
    pm_hid_keyboard_led_parser_init(&keyboard_led_parser);
    for (size_t index = 0; index < MAX_KEYBOARD_INTERFACES; ++index) {
        pm_hid_keyboard_led_mailbox_init(&keyboard_led_mailboxes[index]);
    }
    mouse_events = xQueueCreate(MOUSE_EVENT_QUEUE_LENGTH, sizeof(MouseEvent));
    keyboard_events = xQueueCreate(KEYBOARD_EVENT_QUEUE_LENGTH, sizeof(KeyboardEvent));
    hid_events = xQueueCreate(12, sizeof(HidEvent));
    pm_commands = xQueueCreate(4, sizeof(PmCommand));
    rp_responses = xQueueCreate(8, sizeof(ResponseFragment));
    rp_event_responses = xQueueCreate(RP_EVENT_QUEUE_LENGTH, sizeof(ResponseFragment));
    rp_response_acks = xQueueCreate(2, sizeof(uint8_t));
    rp_uart_mutex = xSemaphoreCreateMutex();
    desktop_uart_mutex = xSemaphoreCreateMutex();
    hid_uart_mutex = xSemaphoreCreateMutex();
    configASSERT(mouse_events != nullptr && keyboard_events != nullptr && hid_events != nullptr && pm_commands != nullptr &&
                 rp_responses != nullptr && rp_event_responses != nullptr && rp_response_acks != nullptr && rp_uart_mutex != nullptr &&
                 desktop_uart_mutex != nullptr && hid_uart_mutex != nullptr);
    gamepad_runtime_init(&gamepad_runtime,
                         state_protocol_input_mode_is_joystick());
    gamepad_runtime_set_xinput_enabled(&gamepad_runtime,
                                       state_protocol_joystick_is_enabled());
    gamepad_ui_passthrough_init(&gamepad_ui_passthrough);
    pm_gamepad_mapping_t stored_mapping = {};
    configASSERT(state_protocol_copy_gamepad_mapping(&stored_mapping));
    configASSERT(gamepad_runtime_set_mapping(&gamepad_runtime,
                                              &stored_mapping));
    state_protocol_start(enqueue_legacy_motion);
    state_protocol_set_input_mode_apply_callback(
        apply_gamepad_input_mode, nullptr);
    state_protocol_set_gamepad_mapping_apply_callback(
        apply_gamepad_mapping, nullptr);
    state_protocol_set_gamepad_usb_bind_apply_callback(
        apply_gamepad_usb_toggle_bind, nullptr);
    state_protocol_set_joystick_enabled_callback(apply_joystick_enabled);
    state_protocol_set_event_output(StateProtocolRoute::Rp2040, pm_protocol_event_output);
    state_protocol_set_event_output(StateProtocolRoute::DirectUart, direct_uart_output);
    configASSERT(ble_transport_init(enqueue_ble_pm_command,
                                    reset_ble_pm_route));
    state_protocol_set_event_output(StateProtocolRoute::Ble,
                                    ble_transport_event_output);
    configASSERT(xTaskCreatePinnedToCore(
        gamepad_tx_task, "gamepad_tx", 4096, nullptr, 3,
        &gamepad_tx_task_handle, 0) == pdPASS);
    notify_gamepad_tx();
    // The mouse task also drains the event journal.  Event frames use bounded
    // Base64/formatting buffers and therefore need more stack than the old
    // motion-only loop; 3 KiB caused an immediate watchdog reboot after the
    // event-channel firmware was flashed, leaving the USB host unpowered.
    xTaskCreatePinnedToCore(rp_uart_rx_task, "rp_uart_rx", 4096, nullptr, 4, nullptr, 0);
    // Archive/profile responses format base64 buffers on the command task
    // stack.  4 KiB was enough for short status lines but overflowed during
    // long F/G streams and reset the ESP32 mid-transfer.
    xTaskCreatePinnedToCore(pm_command_task, "pm1_commands", 8192, nullptr, 3, nullptr, 0);
    // Game-context changes schedule this low-priority worker instead of
    // blocking the PM1 command task while LittleFS parses the package.
    xTaskCreatePinnedToCore(profile_reload_task, "profile_reload", 8192, nullptr, 1, nullptr, 0);
    xTaskCreatePinnedToCore(background_flush_task, "background_flush", 12288, nullptr, 1, nullptr, 0);
    xTaskCreatePinnedToCore(response_uart_task, "rp_responses", 4096, nullptr, 3, nullptr, 0);
    if (direct_uart_result == ESP_OK || direct_uart_result == ESP_ERR_INVALID_STATE) {
        xTaskCreatePinnedToCore(direct_uart_protocol_task, "direct_uart_pm1", 4096, nullptr, 3, nullptr, 0);
    }

    sample_usb_line_state_before_host_install();
    TaskHandle_t app_task = xTaskGetCurrentTaskHandle();
    TaskHandle_t usb_host_task_handle = nullptr;
    BaseType_t host_task = xTaskCreatePinnedToCore(usb_host_task, "usb_host", 4096,
                                                    app_task, 2, &usb_host_task_handle, 0);
    configASSERT(host_task == pdPASS);
    configASSERT(ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1500)) != 0);

    const hid_host_driver_config_t hid_config = {
        .create_background_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = 0,
        .callback = hid_driver_callback,
        .callback_arg = nullptr,
    };
    ESP_ERROR_CHECK(hid_host_install(&hid_config));
    // Release the single USB event owner only after the HID client is ready.
    // Any connect interrupt latched during usb_host_install() is still pending
    // and is now enumerated with the consumer already registered.
    xTaskNotifyGive(usb_host_task_handle);
    usb_startup_recovery_init(
        &usb_startup_recovery, static_cast<uint32_t>(xTaskGetTickCount()),
        static_cast<uint32_t>(pdMS_TO_TICKS(USB_STARTUP_ENUMERATION_TIMEOUT_MS)));
    publish_startup_recovery_status();
    usb_host_ready.store(true, std::memory_order_release);
    ESP_LOGI(TAG, "USB Host active on GPIO19 (D-) / GPIO20 (D+)");
    ESP_LOGI(TAG, "Peripheral Manager Host bridge ready");
    // Start report processing only after the USB host and its queues are
    // fully initialized.  This avoids entering the queue spinlock while the
    // host driver is still completing its startup critical sections.
    configASSERT(xTaskCreatePinnedToCore(mouse_uart_task, "hid_uart", 16384,
                                         nullptr, 4, nullptr, 0) == pdPASS);
    while (true) {
        HidEvent event = {};
        if (xQueueReceive(hid_events, &event, pdMS_TO_TICKS(2)) == pdTRUE) {
            do {
                if (event.event == HID_HOST_DRIVER_EVENT_CONNECTED) {
                    start_hid_interface(event.handle);
                }
            } while (xQueueReceive(hid_events, &event, 0) == pdTRUE);
        }
        retry_pending_hid_transfer_recoveries();
        retry_pending_hid_closes();
        service_runtime_root_recovery_request();
        service_usb_startup_recovery();
        ble_transport_service(
            usb_startup_recovery_complete(&usb_startup_recovery)
                ? PM_BLE_USB_STABLE
                : PM_BLE_USB_ROOT_RECOVERY);
        service_dedicated_hid_uart();
        service_keyboard_led_output();
    }
}
