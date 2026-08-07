// Production ESP-IDF USB Host bridge for the ESP32-S3 controller.
// The USB Host setup is the known-good ESP-IDF 5.3 path verified with the
// Corsair Sabre Pro on YD-ESP32-23. Mouse packets use the established UART1
// protocol consumed by the RP2040 firmware.

#include "state_protocol.hpp"
#include "profile_runtime.hpp"
#include "apex_runtime.hpp"

#include <limits.h>
#include <inttypes.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "usb/usb_host.h"
#include "usb/hid_host.h"
}

static const char *TAG = "periph_host";

static constexpr uart_port_t RP2040_UART = UART_NUM_1;
static constexpr uart_port_t DESKTOP_UART = UART_NUM_0;
// Wiring: ESP32 GPIO17 (TX) -> RP2040 GP0 (RX),
// RP2040 GP1 (TX) -> ESP32 GPIO18 (RX).
static constexpr int RP2040_UART_TX_PIN = 17;
static constexpr int RP2040_UART_RX_PIN = 18;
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
static constexpr uint8_t MOUSE_FLAG_JOYSTICK = 1u << 3;
static constexpr size_t MOUSE_EVENT_QUEUE_LENGTH = 64;
static constexpr uint32_t MOUSE_HEARTBEAT_MS = 2000;

// UART1 carries two independently framed streams.  0xA5 is the established
// high-rate mouse stream.  0x5A is the reliable control channel used by the
// desktop app through the RP2040 HID Feature Report.
static constexpr uint8_t LINK_PACKET_START = 0x5A;
static constexpr uint8_t LINK_TYPE_COMMAND = 0x10;
static constexpr uint8_t LINK_TYPE_RESPONSE = 0x11;
static constexpr uint8_t LINK_TYPE_RESPONSE_ACK = 0x12;
static constexpr uint8_t LINK_TYPE_RESET = 0x13;
static constexpr uint8_t LINK_TYPE_RESET_ACK = 0x14;
static constexpr uint8_t LINK_FLAG_START = 1u << 0;
static constexpr uint8_t LINK_FLAG_END = 1u << 1;
static constexpr size_t LINK_MAX_PAYLOAD = 63;
static constexpr size_t LINK_MAX_PACKET = 5 + LINK_MAX_PAYLOAD;
static constexpr size_t LINK_FRAGMENT_DATA = 17;
// Runtime event lines can be larger than the command queue's eight-fragment
// burst (a full snapshot is currently nine fragments and may grow with a
// longer profile identifier). Keep the event route independently buffered so
// an unsolicited event cannot be dropped before the RP2040 acknowledges it.
static constexpr UBaseType_t RP_EVENT_QUEUE_LENGTH = 32;
static constexpr size_t PM1_COMMAND_MAX = 384;
static constexpr size_t MAX_MOUSE_REPORT_LAYOUTS = 8;
static constexpr size_t MAX_LOCAL_USAGES = 16;

struct MouseEvent {
    uint8_t type;
    uint8_t buttons;
    int32_t x;
    int32_t y;
    int32_t wheel;
    int32_t pan;
    uint8_t flags;
};

struct HidEvent {
    hid_host_device_handle_t handle;
    hid_host_driver_event_t event;
};

enum class PmReplyRoute : uint8_t {
    Rp2040,
    DirectUart,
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
static QueueHandle_t hid_events = nullptr;
static QueueHandle_t pm_commands = nullptr;
static QueueHandle_t rp_responses = nullptr;
static QueueHandle_t rp_event_responses = nullptr;
static QueueHandle_t rp_response_acks = nullptr;
static SemaphoreHandle_t rp_uart_mutex = nullptr;
static SemaphoreHandle_t desktop_uart_mutex = nullptr;
static volatile bool rp_response_reset_requested = false;
static volatile bool rp_reset_ack_requested = false;
static PmCommand rp_command_assembly = {};
static bool rp_command_receiving = false;
static hid_host_device_handle_t active_mouse = nullptr;
static uint8_t active_mouse_addr = 0;
static uint8_t active_mouse_iface = 0;
static uint8_t mouse_packet_sequence = 0;
static uint32_t mouse_events_dropped = 0;
static uint32_t keyboard_reports = 0;
static uint8_t keyboard_packet_sequence = 0;
static uint8_t control_packet_sequence = 0;
static volatile bool usb_host_ready = false;
static uint32_t usb_host_event_count = 0;
static volatile uint32_t usb_host_last_event = 0;
static MouseReportDescriptor active_mouse_descriptor = {};
static volatile uint8_t current_physical_buttons = 0;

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
        buttons = current_physical_buttons;
    }
    *event = {MOUSE_EVENT_REPORT, buttons, x, y, wheel, pan, MOUSE_FLAG_REPORT_PROTOCOL};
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

static uint8_t crc8(const uint8_t *data, size_t length);

static void send_keyboard_packet(const uint8_t report[8])
{
    if (report == nullptr) return;
    // Optional output never waits behind a full PM1 response queue. The
    // response/event workers retain priority and the next report is generated
    // from the controller-owned state if this packet is dropped.
    if (rp_responses != nullptr && uxQueueSpacesAvailable(rp_responses) == 0) {
        ++keyboard_reports;
        return;
    }
    uint8_t packet[12] = {};
    packet[0] = KEYBOARD_PACKET_START;
    packet[1] = KEYBOARD_PACKET_PAYLOAD_LENGTH;
    packet[2] = keyboard_packet_sequence++;
    memcpy(&packet[3], report, 8);
    packet[11] = crc8(&packet[1], 10);
    write_rp_uart(packet, sizeof(packet));
    ++keyboard_reports;
}

static bool enqueue_mouse_event(const MouseEvent &event)
{
    if (mouse_events == nullptr || xQueueSend(mouse_events, &event, 0) != pdPASS) {
        ++mouse_events_dropped;
        return false;
    }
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
        accepted = enqueue_mouse_event({MOUSE_EVENT_REPORT, current_physical_buttons, step_x, step_y, 0, 0, 0}) && accepted;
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

static void send_mouse_packet(const MouseEvent &event)
{
    uint8_t flags = event.flags;
    if (state_protocol_input_mode_is_joystick()) {
        flags |= MOUSE_FLAG_JOYSTICK;
    } else {
        flags &= static_cast<uint8_t>(~MOUSE_FLAG_JOYSTICK);
    }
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
    write_rp_uart(packet, sizeof(packet));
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
        if (pending.reply_route == PmReplyRoute::DirectUart && retained_count < 4) {
            retained[retained_count++] = pending;
        }
    }
    for (size_t index = 0; index < retained_count; ++index) {
        (void)xQueueSend(pm_commands, &retained[index], 0);
    }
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
            state_protocol_process_line(command.data, command.length,
                                        command.reply_route == PmReplyRoute::DirectUart
                                            ? StateProtocolRoute::DirectUart
                                            : StateProtocolRoute::Rp2040,
                                        command.reply_route == PmReplyRoute::DirectUart
                                            ? direct_uart_output : pm_protocol_output);
            state_protocol_flush_events();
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

static void mouse_uart_task(void *)
{
    uint32_t last_heartbeat = esp_log_timestamp();
    while (true) {
        // Keep one scheduler tick between report batches so the USB host and
        // idle task remain runnable even when reports are already queued.
        vTaskDelay(pdMS_TO_TICKS(1));
        // Persist only the latest runtime state outside the HID callback.  A
        // flash commit here no longer delays mouse reports or profile binds.
        state_protocol_flush_runtime_persistence();
        state_protocol_flush_events();
        MouseEvent event = {};
        // Prepared profiles use the source macro's 1 ms smoothing cadence.
        // The explicit scheduler tick above keeps that cadence while the
        // queue read remains non-blocking for low-latency physical reports.
        // The task already yields at the top of every iteration.  A blocking
        // queue receive would add this task to the queue's waiting-list while
        // the USB host is still bringing up its callbacks; use a non-blocking
        // read so the report path cannot touch that list during startup.
        const TickType_t receive_timeout = 0;
        const bool has_physical_event = xQueueReceive(mouse_events, &event, receive_timeout) == pdPASS;
        const int64_t now_us = esp_timer_get_time();
        const bool apex_active = state_protocol_active_game() != nullptr && state_protocol_active_game()[0] == 'A';
        if (apex_active) apex_runtime_tick();
        uint8_t output_buttons = current_physical_buttons;
        const bool output_buttons_changed = apex_active ? false : profile_runtime_take_output_buttons(now_us, &output_buttons);
        if (has_physical_event && event.type == MOUSE_EVENT_REPORT) {
            event.buttons = output_buttons;
        }
        int16_t macro_x = 0;
        int16_t macro_y = 0;
        const bool has_macro_event = apex_active
            ? apex_runtime_take_mouse_delta(&macro_x, &macro_y)
            : profile_runtime_take_due(now_us, &macro_x, &macro_y);
        if (has_macro_event && has_physical_event && event.type == MOUSE_EVENT_REPORT) {
            event.x += macro_x;
            event.y += macro_y;
        } else if (has_macro_event) {
            event = {MOUSE_EVENT_REPORT, output_buttons, macro_x, macro_y, 0, 0, MOUSE_FLAG_REPORT_PROTOCOL};
        }
        if (has_physical_event || has_macro_event) {
            send_mouse_packet(event);
        } else if (output_buttons_changed) {
            send_mouse_packet({MOUSE_EVENT_REPORT, output_buttons, 0, 0, 0, 0, MOUSE_FLAG_REPORT_PROTOCOL});
        }
        if (apex_active) {
            uint8_t keyboard_report[8] = {};
            if (apex_runtime_take_keyboard_report(keyboard_report)) {
                send_keyboard_packet(keyboard_report);
            }
        }
        const uint32_t now = esp_log_timestamp();
        if (now - last_heartbeat >= MOUSE_HEARTBEAT_MS) {
            send_mouse_packet({MOUSE_EVENT_HEARTBEAT, 0, 0, 0, 0, 0, 0});
            last_heartbeat = now;
        }
        static uint32_t reported_drops = 0;
        if (reported_drops != mouse_events_dropped) {
            reported_drops = mouse_events_dropped;
            ESP_LOGW(TAG, "UART queue overflow: %" PRIu32 " mouse reports dropped", reported_drops);
        }
    }
}

static void deselect_mouse_if_active(hid_host_device_handle_t handle, const hid_host_dev_params_t &params)
{
    if (active_mouse == handle) {
        current_physical_buttons = 0;
        state_protocol_mark_runtime_changed();
        enqueue_mouse_event({MOUSE_EVENT_DISCONNECTED, 0, 0, 0, 0, 0, MOUSE_FLAG_REPORT_PROTOCOL});
        ++usb_host_event_count;
        usb_host_last_event = MOUSE_EVENT_DISCONNECTED;
        active_mouse = nullptr;
        active_mouse_addr = 0;
        active_mouse_iface = 0;
        state_protocol_mark_host_changed();
        ESP_LOGI(TAG, "USB mouse disconnected");
    }
    (void)params;
}

static void hid_interface_callback(hid_host_device_handle_t handle,
                                   const hid_host_interface_event_t event,
                                   void *arg)
{
    (void)arg;
    hid_host_dev_params_t params = {};
    if (hid_host_device_get_params(handle, &params) != ESP_OK) {
        return;
    }
    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        deselect_mouse_if_active(handle, params);
        hid_host_device_close(handle);
        return;
    }
    if (event == HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR) {
        ESP_LOGW(TAG, "mouse transfer error: addr=%u iface=%u", params.addr, params.iface_num);
        return;
    }
    if (event != HID_HOST_INTERFACE_EVENT_INPUT_REPORT || handle != active_mouse) {
        return;
    }

    uint8_t report[64] = {0};
    size_t report_length = 0;
    if (hid_host_device_get_raw_input_report_data(handle, report, sizeof(report), &report_length) != ESP_OK) {
        ESP_LOGW(TAG, "unable to read mouse input report");
        return;
    }
    MouseEvent mouse_event = {};
    if (!decode_mouse_report(report, report_length, &mouse_event)) {
        return; // Ignore keyboard/vendor reports on a composite HID device.
    }
    current_physical_buttons = mouse_event.buttons;
    if (state_protocol_active_game() != nullptr && state_protocol_active_game()[0] == 'A') {
        apex_runtime_on_mouse_report(mouse_event.buttons, mouse_event.x, mouse_event.y,
                                     static_cast<int8_t>(mouse_event.wheel));
    } else {
        profile_runtime_on_mouse_report(mouse_event.buttons, static_cast<int8_t>(mouse_event.wheel));
    }
    state_protocol_mark_runtime_changed();
    if (state_protocol_active_game() != nullptr && state_protocol_active_game()[0] == 'A') {
        enqueue_mouse_event(mouse_event);
        ++usb_host_event_count;
        usb_host_last_event = MOUSE_EVENT_REPORT;
        return;
    }
    bool macro_enabled = true;
    if (profile_runtime_take_macro_enabled_change(&macro_enabled)) {
        state_protocol_store_macro_enabled(macro_enabled);
    }
    char active_profile[64] = {};
    if (profile_runtime_take_active_profile_change(active_profile, sizeof(active_profile))) {
        state_protocol_store_active_profile(active_profile);
    }
    enqueue_mouse_event(mouse_event);
    ++usb_host_event_count;
    usb_host_last_event = MOUSE_EVENT_REPORT;
}

static void hid_driver_callback(hid_host_device_handle_t handle,
                                const hid_host_driver_event_t event,
                                void *arg)
{
    (void)arg;
    const HidEvent message = {.handle = handle, .event = event};
    if (hid_events != nullptr) {
        xQueueSend(hid_events, &message, 0);
    }
}

static void start_hid_interface(hid_host_device_handle_t handle)
{
    hid_host_dev_params_t params = {};
    ESP_ERROR_CHECK(hid_host_device_get_params(handle, &params));

    if (params.proto != HID_PROTOCOL_MOUSE || active_mouse != nullptr) {
        // Vendor and keyboard interfaces on a composite mouse are deliberately
        // left closed: only the standard mouse collection is forwarded.
        ESP_LOGI(TAG, "ignoring HID interface addr=%u iface=%u proto=%u", params.addr, params.iface_num, params.proto);
        return;
    }

    hid_host_dev_info_t info = {};
    if (hid_host_get_device_info(handle, &info) == ESP_OK) {
        ESP_LOGI(TAG, "mouse connected: VID:PID %04X:%04X addr=%u iface=%u",
                 info.VID, info.PID, params.addr, params.iface_num);
    }
    const hid_host_device_config_t config = {
        .callback = hid_interface_callback,
        .callback_arg = nullptr,
    };
    ESP_ERROR_CHECK(hid_host_device_open(handle, &config));
    size_t descriptor_length = 0;
    const uint8_t *descriptor = hid_host_get_report_descriptor(handle, &descriptor_length);
    if (!parse_mouse_report_descriptor(descriptor, descriptor_length, &active_mouse_descriptor)) {
        ESP_LOGE(TAG, "unsupported mouse report descriptor (%u bytes)", static_cast<unsigned>(descriptor_length));
        hid_host_device_close(handle);
        return;
    }
    const esp_err_t report_protocol_result = hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_REPORT);
    if (report_protocol_result != ESP_OK) {
        ESP_LOGW(TAG, "cannot select HID report protocol: %s", esp_err_to_name(report_protocol_result));
    }
    ESP_ERROR_CHECK(hid_host_device_start(handle));
    active_mouse = handle;
    active_mouse_addr = params.addr;
    active_mouse_iface = params.iface_num;
    state_protocol_mark_host_changed();
    enqueue_mouse_event({MOUSE_EVENT_CONNECTED, 0, 0, 0, 0, 0, MOUSE_FLAG_REPORT_PROTOCOL});
    ++usb_host_event_count;
    usb_host_last_event = MOUSE_EVENT_CONNECTED;
}

static void usb_host_task(void *arg)
{
    const usb_host_config_t config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
        .enum_filter_cb = nullptr,
    };
    ESP_ERROR_CHECK(usb_host_install(&config));
    usb_host_ready = true;
    xTaskNotifyGive(static_cast<TaskHandle_t>(arg));
    ESP_LOGI(TAG, "USB Host active on GPIO19 (D-) / GPIO20 (D+)");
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
    uint8_t button_count = 0;
    for (uint8_t layout_index = 0; layout_index < active_mouse_descriptor.layout_count; ++layout_index) {
        const MouseReportLayout &layout = active_mouse_descriptor.layouts[layout_index];
        for (uint8_t button = 0; button < 8; ++button) {
            if (layout.buttons[button].valid) {
                button_count = static_cast<uint8_t>(button + 1);
            }
        }
    }
    return {
        .ready = usb_host_ready,
        .mouse_active = active_mouse != nullptr,
        .address = active_mouse_addr,
        .interface_number = active_mouse_iface,
        .button_count = button_count,
        .event_count = usb_host_event_count,
        .last_event = usb_host_last_event,
    };
}

extern "C" void app_main(void)
{
    // UART0 is the framed PM1 control channel.  Disable ESP-IDF console
    // output before mounting storage or starting tasks; otherwise boot-time
    // log lines can arrive after a host has opened COM11 and splice into the
    // first SUBSCRIBE/L/F response.
    esp_log_level_set("*", ESP_LOG_NONE);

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

    mouse_events = xQueueCreate(MOUSE_EVENT_QUEUE_LENGTH, sizeof(MouseEvent));
    hid_events = xQueueCreate(12, sizeof(HidEvent));
    pm_commands = xQueueCreate(4, sizeof(PmCommand));
    rp_responses = xQueueCreate(8, sizeof(ResponseFragment));
    rp_event_responses = xQueueCreate(RP_EVENT_QUEUE_LENGTH, sizeof(ResponseFragment));
    rp_response_acks = xQueueCreate(2, sizeof(uint8_t));
    rp_uart_mutex = xSemaphoreCreateMutex();
    desktop_uart_mutex = xSemaphoreCreateMutex();
    configASSERT(mouse_events != nullptr && hid_events != nullptr && pm_commands != nullptr &&
                 rp_responses != nullptr && rp_event_responses != nullptr && rp_response_acks != nullptr && rp_uart_mutex != nullptr &&
                 desktop_uart_mutex != nullptr);
    state_protocol_start(enqueue_legacy_motion);
    apex_runtime_reset();
    state_protocol_set_event_output(StateProtocolRoute::Rp2040, pm_protocol_event_output);
    state_protocol_set_event_output(StateProtocolRoute::DirectUart, direct_uart_output);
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
    xTaskCreatePinnedToCore(response_uart_task, "rp_responses", 4096, nullptr, 3, nullptr, 0);
    if (direct_uart_result == ESP_OK || direct_uart_result == ESP_ERR_INVALID_STATE) {
        xTaskCreatePinnedToCore(direct_uart_protocol_task, "direct_uart_pm1", 4096, nullptr, 3, nullptr, 0);
    }

    TaskHandle_t app_task = xTaskGetCurrentTaskHandle();
    BaseType_t host_task = xTaskCreatePinnedToCore(usb_host_task, "usb_host", 4096,
                                                    app_task, 2, nullptr, 0);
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
    ESP_LOGI(TAG, "Peripheral Manager Host bridge ready");
    // Start report processing only after the USB host and its queues are
    // fully initialized.  This avoids entering the queue spinlock while the
    // host driver is still completing its startup critical sections.
    configASSERT(xTaskCreatePinnedToCore(mouse_uart_task, "mouse_uart", 16384,
                                         nullptr, 2, nullptr, 0) == pdPASS);

    while (true) {
        HidEvent event = {};
        if (xQueueReceive(hid_events, &event, portMAX_DELAY) == pdTRUE &&
            event.event == HID_HOST_DRIVER_EVENT_CONNECTED) {
            start_hid_interface(event.handle);
        }
    }
}
