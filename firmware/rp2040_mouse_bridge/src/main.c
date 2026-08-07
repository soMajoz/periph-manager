// RP2040 bridge: USB HID mouse plus a private MI_01 Interrupt IN/OUT
// transport.  The legacy Feature Report callbacks remain available for
// compatibility, but the desktop client uses the isolated interrupt queues.
// A PIO UART connects the user's fixed wiring: ESP32 GPIO17 TX -> RP2040 GP0
// RX, and RP2040 GP1 TX -> ESP32 GPIO18 RX. Mouse reports travel ESP->RP as
// 0xA5 frames; controller state travels in both directions as 0x5A frames.

#include "tinyusb_api_check.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>


#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "tusb.h"

#include "uart_rx.pio.h"
#include "uart_tx.pio.h"

#include "aux_interfaces.h"
#include "mouse_protocol.h"
#include "ring_buffer.h"
#include "usb_descriptors.h"

enum {
    // Matches ESP32 UART1. This leaves enough bandwidth for every 1000 Hz
    // mouse report without a growing movement queue.
    UART_BAUD = 1000000,
    MOUSE_PACKET_START = 0xA5,
    MOUSE_PACKET_PAYLOAD_LENGTH = 10,
    MOUSE_PACKET_SIZE = 13,
    LINK_PACKET_START = 0x5A,
    LINK_MAX_PAYLOAD = 63,
    LINK_MAX_PACKET = 5 + LINK_MAX_PAYLOAD,
    LINK_TYPE_COMMAND = 0x10,
    LINK_TYPE_RESPONSE = 0x11,
    LINK_TYPE_RESPONSE_ACK = 0x12,
    LINK_TYPE_RESET = 0x13,
    LINK_TYPE_RESET_ACK = 0x14,
    LINK_FLAG_START = 1u << 0,
    LINK_FLAG_END = 1u << 1,
    LINK_FRAGMENT_DATA = 17,
    EVENT_REPORT = 0x01,
    EVENT_CONNECTED = 0x02,
    EVENT_DISCONNECTED = 0x03,
    EVENT_QUEUE_LENGTH = 64,
    // The legacy Feature queue is bounded so a host that still uses GET_REPORT
    // keeps the UART stream back-pressured.  MI_01 Interrupt responses are
    // acknowledged when their private queue admission succeeds.
    FEATURE_QUEUE_LENGTH = 32,
    HID_CONTROL_REPORT_ID = VENDOR_REPORT_ID_LONG,
    HID_FEATURE_BYTES = 63,
    HID_FLAG_START = 1u << 7,
    HID_FLAG_END = 1u << 6,
    HID_RESET_FLAG = 1u << 7,
    MOUSE_FLAG_JOYSTICK = 1u << 3,
    // Keep the last direction present long enough for a game polling at a
    // frame boundary to observe it.  Reports are repeated at the USB
    // endpoint cadence instead of relying on a single short pulse.
    JOYSTICK_REPORT_INTERVAL_MS = 1,
    JOYSTICK_IDLE_TIMEOUT_MS = 50,
};

typedef struct {
    uint16_t buttons;
    int16_t x;
    int16_t y;
    int8_t wheel;
    int8_t pan;
    bool joystick;
    bool send_even_if_idle;
} mouse_event_t;

typedef struct {
    uint8_t sequence;
    uint8_t flags;
    uint8_t length;
    uint8_t data[LINK_FRAGMENT_DATA];
} feature_fragment_t;

static uint8_t input_packet[LINK_MAX_PACKET];
static uint8_t input_length;
static uint8_t input_expected_length;
static mouse_event_t event_queue[EVENT_QUEUE_LENGTH];
static uint8_t queue_read;
static uint8_t queue_write;
static mouse_event_t pending_event;
static bool has_pending_event;
static bool output_mode_known;
static bool output_mode_joystick;
static bool joystick_motion_active;
static uint32_t joystick_last_motion_ms;
static uint32_t joystick_last_report_ms;
static int8_t joystick_hold_x;
static int8_t joystick_hold_y;
static uint16_t joystick_hold_buttons;
static bool joystick_gamepad_report_sent;
static bool joystick_mouse_report_sent;
static int8_t joystick_pending_axis_x;
static int8_t joystick_pending_axis_y;
static bool sequence_known;
static uint8_t expected_sequence;
static uint32_t malformed_packets;
static uint32_t dropped_packets;
static uint8_t link_sequence;
static feature_fragment_t feature_queue[FEATURE_QUEUE_LENGTH];
static volatile uint8_t feature_read;
static volatile uint8_t feature_write;
static bool pending_response_valid;
static bool pending_response_mi01;
static uint8_t pending_response_sequence;
static uint16_t pending_response_signature;
static bool delivered_response_valid;
static uint8_t delivered_response_sequence;
static uint16_t delivered_response_signature;
static bool reset_ack_pending;
static bool mi01_resync_required;
static bool mi01_resync_marker_queued;
static bool keyboard_idle_sent;

static pm1_ring_buffer_t mi01_rx_ring;
static pm1_ring_buffer_t mi01_tx_ring;

static PIO link_pio = pio0;
static uint link_rx_sm;
static uint link_tx_sm;

static float pio_uart_clock_divider(void)
{
    return (float)clock_get_hz(clk_sys) / (8.0f * (float)UART_BAUD);
}

static void pio_uart_init(void)
{
    const uint rx_pin = 0;
    const uint tx_pin = 1;
    const uint rx_offset = pio_add_program(link_pio, &uart_rx_program);
    const uint tx_offset = pio_add_program(link_pio, &uart_tx_program);

    link_rx_sm = pio_claim_unused_sm(link_pio, true);
    link_tx_sm = pio_claim_unused_sm(link_pio, true);

    pio_sm_config rx_config = uart_rx_program_get_default_config(rx_offset);
    sm_config_set_in_pins(&rx_config, rx_pin);
    sm_config_set_jmp_pin(&rx_config, rx_pin);
    sm_config_set_in_shift(&rx_config, true, true, 8);
    sm_config_set_fifo_join(&rx_config, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv(&rx_config, pio_uart_clock_divider());
    pio_gpio_init(link_pio, rx_pin);
    pio_sm_set_consecutive_pindirs(link_pio, link_rx_sm, rx_pin, 1, false);
    pio_sm_init(link_pio, link_rx_sm, rx_offset, &rx_config);

    pio_sm_config tx_config = uart_tx_program_get_default_config(tx_offset);
    sm_config_set_out_pins(&tx_config, tx_pin, 1);
    sm_config_set_set_pins(&tx_config, tx_pin, 1);
    sm_config_set_out_shift(&tx_config, true, false, 32);
    sm_config_set_fifo_join(&tx_config, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&tx_config, pio_uart_clock_divider());
    pio_gpio_init(link_pio, tx_pin);
    pio_sm_set_consecutive_pindirs(link_pio, link_tx_sm, tx_pin, 1, true);
    pio_sm_init(link_pio, link_tx_sm, tx_offset, &tx_config);

    pio_sm_set_enabled(link_pio, link_rx_sm, true);
    pio_sm_set_enabled(link_pio, link_tx_sm, true);
}

static bool rx_buffer_pop(uint8_t *byte)
{
    if (pio_sm_is_rx_fifo_empty(link_pio, link_rx_sm)) {
        return false;
    }
    // With right-shift + autopush, the received byte is left-justified in
    // the 32-bit RX FIFO word.
    *byte = (uint8_t)(pio_sm_get(link_pio, link_rx_sm) >> 24u);
    return true;
}

static void pio_uart_write_byte(uint8_t byte)
{
    const uint32_t framed = ((uint32_t)1u << 9u) | ((uint32_t)byte << 1u);
    pio_sm_put_blocking(link_pio, link_tx_sm, framed);
}

static void pio_uart_write_bytes(const uint8_t *data, size_t length)
{
    for (size_t index = 0; index < length; ++index) {
        pio_uart_write_byte(data[index]);
    }
}

static uint8_t crc8(const uint8_t *data, size_t length)
{
    uint8_t crc = 0;
    for (size_t index = 0; index < length; ++index) {
        crc ^= data[index];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80u) ? (uint8_t)((crc << 1u) ^ 0x07u) : (uint8_t)(crc << 1u);
        }
    }
    return crc;
}

static uint16_t response_signature(uint8_t sequence, const uint8_t *payload, size_t payload_length)
{
    uint16_t signature = (uint16_t)(0xA5A5u ^ sequence);
    for (size_t index = 0; index < payload_length; ++index) {
        signature ^= payload[index];
        signature = (uint16_t)((signature << 5u) | (signature >> 11u));
        signature = (uint16_t)(signature + 0x9E37u);
    }
    return signature;
}

static int16_t decode_i16_le(const uint8_t *value)
{
    return (int16_t)((uint16_t)value[0] | ((uint16_t)value[1] << 8u));
}

static bool queue_event(mouse_event_t event)
{
    const uint8_t next = (uint8_t)((queue_write + 1u) % EVENT_QUEUE_LENGTH);
    if (next == queue_read) {
        ++dropped_packets;
        return false;
    }
    event_queue[queue_write] = event;
    queue_write = next;
    return true;
}

static bool take_event(mouse_event_t *event)
{
    if (queue_read == queue_write) {
        return false;
    }
    *event = event_queue[queue_read];
    queue_read = (uint8_t)((queue_read + 1u) % EVENT_QUEUE_LENGTH);
    return true;
}

static void clear_mouse_output_state(void)
{
    // A joystick report can remain pending when its optional HID interface is
    // not ready. Drop that stale mode together with queued reports when the
    // ESP32 switches output mode; otherwise the blocked report prevents every
    // subsequent mouse report from reaching MI_00.
    queue_read = queue_write;
    memset(&pending_event, 0, sizeof(pending_event));
    has_pending_event = false;
    output_mode_known = false;
    joystick_motion_active = false;
    joystick_last_motion_ms = 0;
    joystick_last_report_ms = 0;
    joystick_hold_x = 0;
    joystick_hold_y = 0;
    joystick_hold_buttons = 0;
    joystick_gamepad_report_sent = false;
    joystick_mouse_report_sent = false;
    joystick_pending_axis_x = 0;
    joystick_pending_axis_y = 0;
}

static bool queue_feature_fragment(uint8_t sequence, const uint8_t *payload, size_t payload_length)
{
    if (payload_length < 2 || payload[1] > LINK_FRAGMENT_DATA || (size_t)payload[1] + 2 > payload_length) {
        return false;
    }
    const uint8_t next = (uint8_t)((feature_write + 1u) % FEATURE_QUEUE_LENGTH);
    if (next == feature_read) {
        return false;
    }
    feature_fragment_t *fragment = &feature_queue[feature_write];
    fragment->sequence = sequence;
    fragment->flags = ((payload[0] & LINK_FLAG_START) != 0 ? HID_FLAG_START : 0)
        | ((payload[0] & LINK_FLAG_END) != 0 ? HID_FLAG_END : 0);
    fragment->length = payload[1];
    memcpy(fragment->data, &payload[2], fragment->length);
    feature_write = next;
    return true;
}

static bool take_feature_fragment(feature_fragment_t *fragment)
{
    if (feature_read == feature_write) {
        return false;
    }
    *fragment = feature_queue[feature_read];
    feature_read = (uint8_t)((feature_read + 1u) % FEATURE_QUEUE_LENGTH);
    return true;
}

static void reset_feature_state(void)
{
    feature_read = 0;
    feature_write = 0;
    pending_response_valid = false;
    pending_response_mi01 = false;
    delivered_response_valid = false;
    reset_ack_pending = false;
    mi01_resync_required = false;
    mi01_resync_marker_queued = false;
    clear_mouse_output_state();
}

static void send_control_frame(uint8_t type, const uint8_t *payload, size_t payload_length)
{
    if (payload == NULL || payload_length == 0 || payload_length > LINK_MAX_PAYLOAD) {
        return;
    }
    uint8_t packet[LINK_MAX_PACKET] = {0};
    packet[0] = LINK_PACKET_START;
    packet[1] = (uint8_t)payload_length;
    packet[2] = link_sequence++;
    packet[3] = type;
    memcpy(&packet[4], payload, payload_length);
    packet[4 + payload_length] = crc8(&packet[1], 3 + payload_length);
    pio_uart_write_bytes(packet, 5 + payload_length);
}

static void send_response_ack(uint8_t sequence)
{
    const uint8_t acknowledgement[2] = {1, sequence};
    send_control_frame(LINK_TYPE_RESPONSE_ACK, acknowledgement, sizeof(acknowledgement));
}

static uint8_t hid_flags_to_link(uint8_t flags)
{
    return ((flags & HID_FLAG_START) != 0 ? LINK_FLAG_START : 0)
        | ((flags & HID_FLAG_END) != 0 ? LINK_FLAG_END : 0);
}

static uint8_t link_flags_to_hid(uint8_t flags)
{
    return ((flags & LINK_FLAG_START) != 0 ? HID_FLAG_START : 0)
        | ((flags & LINK_FLAG_END) != 0 ? HID_FLAG_END : 0);
}

static bool queue_mi01_report(uint8_t flags, uint8_t length, const uint8_t *data)
{
    if (length > (PM1_FRAME_SIZE - 3) || (length > 0 && data == NULL)) {
        return false;
    }
    uint8_t report[PM1_FRAME_SIZE] = {0};
    report[0] = HID_CONTROL_REPORT_ID;
    report[1] = flags;
    report[2] = length;
    if (length > 0) {
        memcpy(&report[3], data, length);
    }
    if (!ring_push(&mi01_tx_ring, report, PM1_FRAME_SIZE)) {
        // Never silently drop a PM1 fragment.  The next available IN slot
        // carries an explicit resync line, so the host can discard its
        // partial assembly and request a fresh EVENTS snapshot.
        mi01_resync_required = true;
        return false;
    }
    return true;
}

static void queue_mi01_resync_marker(void)
{
    if (!mi01_resync_required || mi01_resync_marker_queued) return;
    static const uint8_t marker[] = "PM1 ERROR RESYNC\n";
    if (queue_mi01_report(HID_FLAG_START | HID_FLAG_END, (uint8_t)(sizeof(marker) - 1), marker)) {
        mi01_resync_marker_queued = true;
    }
}

static void process_mouse_packet(const uint8_t *packet)
{
    if (packet[1] != MOUSE_PACKET_PAYLOAD_LENGTH || crc8(&packet[1], 11) != packet[12]) {
        ++malformed_packets;
        return;
    }
    if (sequence_known && packet[2] != expected_sequence) {
        ++dropped_packets;
    }
    expected_sequence = (uint8_t)(packet[2] + 1u);
    sequence_known = true;

    switch (packet[3]) {
    case EVENT_REPORT: {
        const bool joystick = (packet[11] & MOUSE_FLAG_JOYSTICK) != 0;
        if (output_mode_known && output_mode_joystick != joystick) {
            clear_mouse_output_state();
        }
        output_mode_known = true;
        output_mode_joystick = joystick;
        queue_event((mouse_event_t){
            .buttons = packet[4],
            .x = decode_i16_le(&packet[5]),
            .y = decode_i16_le(&packet[7]),
            .wheel = (int8_t)packet[9],
            .pan = (int8_t)packet[10],
            .joystick = joystick,
            .send_even_if_idle = true,
        });
        break;
    }
    case EVENT_DISCONNECTED:
        queue_event((mouse_event_t){.buttons = 0, .send_even_if_idle = true});
        break;
    case EVENT_CONNECTED:
    default:
        break;
    }
}

static void process_control_packet(const uint8_t *packet, size_t length)
{
    if (length < 6 || packet[1] == 0 || packet[1] > LINK_MAX_PAYLOAD ||
        length != (size_t)(5 + packet[1]) || crc8(&packet[1], 3 + packet[1]) != packet[length - 1]) {
        ++malformed_packets;
        return;
    }

    if (packet[3] == LINK_TYPE_RESET) {
        reset_feature_state();
        ring_flush(&mi01_tx_ring);
        return;
    }
    if (packet[3] == LINK_TYPE_RESET_ACK) {
        reset_feature_state();
        ring_flush(&mi01_tx_ring);
        reset_ack_pending = true;
        // Interrupt IN has no GET_REPORT callback.  Mirror the reset
        // acknowledgement into the private MI_01 queue for the desktop host.
        (void)queue_mi01_report(HID_RESET_FLAG, 0, NULL);
        return;
    }
    if (packet[3] == LINK_TYPE_RESPONSE) {
        const uint16_t signature = response_signature(packet[2], &packet[4], packet[1]);
        // ESP32 retransmits a fragment when the ACK was lost.  Do not enqueue
        // that same fragment twice: duplicate bytes would desynchronise the
        // line stream and make the desktop wait until its timeout.  A
        // duplicate that was already delivered is acknowledged immediately;
        // a duplicate still waiting in the queue is acknowledged by the
        // normal Feature GET path below.
        if (pending_response_valid && pending_response_sequence == packet[2] &&
            pending_response_signature == signature) {
            // A previous MI_01 copy may have been queued while the UART ACK
            // was lost.  Re-acknowledge it without duplicating the report. If
            // only the legacy Feature queue accepted it, retry the MI_01
            // enqueue now that space may have become available.
            if (pending_response_mi01) {
                // The original fragment is still waiting for Interrupt IN
                // delivery.  Keep the UART sender paused; acknowledging a
                // retry here would reintroduce ring overrun under load.
            } else if (packet[1] >= 2 &&
                       queue_mi01_report(link_flags_to_hid(packet[4]),
                                         (uint8_t)(packet[1] - 2), &packet[6])) {
                pending_response_mi01 = true;
                // The retry is now queued for Interrupt IN.  Keep the UART
                // sender back-pressured until TinyUSB accepts that report;
                // acknowledging here would allow the next fragment to race
                // ahead and recreate the MI_01 ring overflow.
            }
            return;
        }
        if (delivered_response_valid && delivered_response_sequence == packet[2] &&
            delivered_response_signature == signature) {
            send_response_ack(packet[2]);
            return;
        }
        // MI_01 is the authoritative transport for the desktop client.  Do
        // not admit a fragment to the legacy Feature queue first: if MI_01
        // is temporarily full, treating the Feature copy as accepted leaves
        // ESP32 waiting forever for an ACK that the Interrupt host will
        // never receive.  Queue the interrupt copy first and only mirror it
        // to the legacy queue after successful admission.
        const bool queued_mi01 = packet[1] >= 2 &&
            queue_mi01_report(link_flags_to_hid(packet[4]),
                              (uint8_t)(packet[1] - 2), &packet[6]);
        if (queued_mi01) {
            (void)queue_feature_fragment(packet[2], &packet[4], packet[1]);
        }
        if (queued_mi01) {
            pending_response_valid = true;
            pending_response_mi01 = queued_mi01;
            pending_response_sequence = packet[2];
            pending_response_signature = signature;
            // The MI_01 path is interrupt based.  Do not acknowledge merely
            // because the fragment entered the private ring: ESP32 would
            // immediately send the next fragment and a slow host could fill
            // the ring before Windows fetched the first report.  The ACK is
            // emitted after tud_hid_n_report() accepts this frame below.
        }
    }
}

static void receive_uart(void)
{
    static uint32_t last_rx_time_ms = 0;
    uint8_t value = 0;
    while (rx_buffer_pop(&value)) {
        uint32_t now = to_ms_since_boot(get_absolute_time());
        if (input_length > 0 && (now - last_rx_time_ms) > 10) {
            input_length = 0;
            input_expected_length = 0;
        }
        last_rx_time_ms = now;
        if (input_length == 0) {
            if (value == MOUSE_PACKET_START || value == LINK_PACKET_START) {
                input_packet[input_length++] = value;
                input_expected_length = 0;
            }
            continue;
        }
        input_packet[input_length++] = value;
        if (input_length == 2) {
            if (input_packet[0] == MOUSE_PACKET_START) {
                if (input_packet[1] != MOUSE_PACKET_PAYLOAD_LENGTH) {
                    input_length = 0;
                    continue;
                }
                input_expected_length = MOUSE_PACKET_SIZE;
            } else if (input_packet[1] == 0 || input_packet[1] > LINK_MAX_PAYLOAD) {
                input_length = 0;
                continue;
            } else {
                input_expected_length = (uint8_t)(5 + input_packet[1]);
            }
        }
        if (input_expected_length != 0 && input_length == input_expected_length) {
            if (input_packet[0] == MOUSE_PACKET_START) {
                process_mouse_packet(input_packet);
            } else {
                process_control_packet(input_packet, input_length);
            }
            input_length = 0;
            input_expected_length = 0;
        } else if (input_length >= sizeof(input_packet)) {
            input_length = 0;
            input_expected_length = 0;
        }
    }
}

static int8_t joystick_axis_from_delta(int16_t delta)
{
    // The reference host maps relative mouse motion to a full directional
    // stick value. Small mouse deltas must not become sub-dead-zone values;
    // Windows and games would otherwise report a connected joystick that
    // never moves the in-game cursor.
    return delta > 0 ? 127 : (delta < 0 ? -127 : 0);
}

static bool send_gamepad_report(int8_t x, int8_t y, uint16_t buttons)
{
    if (!tud_hid_n_ready(ITF_NUM_GAMEPAD)) return false;
    uint8_t gamepad[CFG_TUD_HID_EP_BUFSIZE_GAMEPAD] = {0};
    // TUD_HID_REPORT_DESC_GAMEPAD(): X/Y/Z/Rz/Rx/Ry, hat, 32 buttons.
    // Mouse motion is exposed as the right stick (Z/Rz), matching the
    // reference host implementation used by the target games.
    gamepad[2] = (uint8_t)x;
    gamepad[3] = (uint8_t)y;
    gamepad[6] = 0;
    gamepad[7] = (uint8_t)(buttons & 0xFFu);
    gamepad[8] = (uint8_t)((buttons >> 8u) & 0xFFu);
    return tud_hid_n_report(ITF_NUM_GAMEPAD, 0, gamepad, sizeof(gamepad));
}

static bool send_centered_gamepad_report(void)
{
    // Returning the axes to center must not release a button that is still
    // held on the physical mouse.
    return send_gamepad_report(0, 0, joystick_hold_buttons);
}

static bool flush_mouse_event_report(mouse_event_t *event)
{
    if (event == NULL || !tud_hid_n_ready(ITF_NUM_MOUSE)) {
        return false;
    }
    uint8_t report[CFG_TUD_HID_EP_BUFSIZE_MOUSE] = {0};
    const size_t report_length = serialize_mi00_report(
        event->buttons,
        event->x,
        event->y,
        event->wheel,
        event->pan,
        report,
        sizeof(report));
    if (report_length == 0 || !tud_hid_n_report(ITF_NUM_MOUSE, 0, report, report_length)) {
        return false;
    }
    if (get_mi00_protocol_mode() == PROTOCOL_BOOT) {
        const int16_t sent_x = (int8_t)report[1];
        const int16_t sent_y = (int8_t)report[2];
        event->x -= sent_x;
        event->y -= sent_y;
        event->wheel = 0;
        event->pan = 0;
    } else {
        const int16_t sent_x = (int16_t)((uint16_t)report[2] | ((uint16_t)report[3] << 8u));
        const int16_t sent_y = (int16_t)((uint16_t)report[4] | ((uint16_t)report[5] << 8u));
        event->x -= sent_x;
        event->y -= sent_y;
        event->wheel = 0;
        event->pan = 0;
    }
    return event->x == 0 && event->y == 0 && event->wheel == 0 && event->pan == 0;
}

static void flush_hid_output(void)
{
    if (!has_pending_event) {
        if (!take_event(&pending_event)) {
            const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
            if (joystick_motion_active) {
                if (now_ms - joystick_last_motion_ms >= JOYSTICK_IDLE_TIMEOUT_MS) {
                    if (send_centered_gamepad_report()) {
                        joystick_motion_active = false;
                    }
                } else if (now_ms - joystick_last_report_ms >= JOYSTICK_REPORT_INTERVAL_MS &&
                           send_gamepad_report(joystick_hold_x, joystick_hold_y, joystick_hold_buttons)) {
                    joystick_last_report_ms = now_ms;
                }
            }
            return;
        }
        joystick_gamepad_report_sent = false;
        joystick_mouse_report_sent = false;
        joystick_pending_axis_x = joystick_axis_from_delta(pending_event.x);
        joystick_pending_axis_y = joystick_axis_from_delta(pending_event.y);
    }
    has_pending_event = true;
    if (pending_event.joystick) {
        if (!joystick_gamepad_report_sent) {
            if (!send_gamepad_report(joystick_pending_axis_x, joystick_pending_axis_y, pending_event.buttons)) {
                return;
            }
            joystick_gamepad_report_sent = true;
        }
        if (!joystick_mouse_report_sent) {
            if (!flush_mouse_event_report(&pending_event)) {
                return;
            }
            joystick_mouse_report_sent = true;
        }
        if (joystick_gamepad_report_sent && joystick_mouse_report_sent) {
            has_pending_event = false;
            joystick_motion_active = joystick_pending_axis_x != 0 || joystick_pending_axis_y != 0;
            const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
            joystick_last_motion_ms = now_ms;
            joystick_last_report_ms = now_ms;
            joystick_hold_x = joystick_pending_axis_x;
            joystick_hold_y = joystick_pending_axis_y;
            joystick_hold_buttons = pending_event.buttons;
        }
        return;
    }
    if (!flush_mouse_event_report(&pending_event)) {
        return;
    }
    has_pending_event = false;
}

static void process_mi01_rx_frame(const uint8_t *frame)
{
    if (frame == NULL || (frame[0] != VENDOR_REPORT_ID_SHORT && frame[0] != VENDOR_REPORT_ID_LONG)) {
        return;
    }
    const uint8_t flags = frame[1];
    const uint8_t length = frame[2];
    if (length > (PM1_FRAME_SIZE - 3)) {
        return;
    }
    if (flags == HID_RESET_FLAG && length == 0) {
        reset_feature_state();
        ring_flush(&mi01_rx_ring);
        ring_flush(&mi01_tx_ring);
        const uint8_t reset = 1;
        send_control_frame(LINK_TYPE_RESET, &reset, sizeof(reset));
        return;
    }
    uint8_t payload[LINK_MAX_PAYLOAD] = {0};
    payload[0] = hid_flags_to_link(flags);
    payload[1] = length;
    memcpy(&payload[2], &frame[3], length);
    send_control_frame(LINK_TYPE_COMMAND, payload, (size_t)length + 2);
}

static void process_mi01_transport(void)
{
    uint8_t rx_frame[PM1_FRAME_SIZE];
    while (ring_pop(&mi01_rx_ring, rx_frame)) {
        // The callback has already copied the endpoint buffer.  Parse and
        // forward only from the private queue, never from TinyUSB's storage.
        process_mi01_rx_frame(rx_frame);
    }
    queue_mi01_resync_marker();
    if (tud_hid_n_ready(ITF_NUM_VENDOR) && mi01_tx_ring.count > 0) {
        uint8_t tx_frame[PM1_FRAME_SIZE];
        if (ring_peek(&mi01_tx_ring, tx_frame) &&
            // The report ID is carried by TinyUSB separately from the
            // descriptor payload. PM1_FRAME_SIZE includes it for the private
            // ring, so expose only the remaining 19 bytes on the endpoint.
            tud_hid_n_report(ITF_NUM_VENDOR, VENDOR_REPORT_ID_LONG,
                             &tx_frame[1], PM1_FRAME_SIZE - 1)) {
            (void)ring_pop(&mi01_tx_ring, tx_frame);
            // Admission into TinyUSB means the previous interrupt-IN report
            // was consumed by the host.  Only now release the matching UART
            // fragment so ESP32 cannot outrun the HID reader and overflow
            // this ring during F/G/PMFW streams.
            if (pending_response_valid && pending_response_mi01) {
                send_response_ack(pending_response_sequence);
                delivered_response_valid = true;
                delivered_response_sequence = pending_response_sequence;
                delivered_response_signature = pending_response_signature;
                pending_response_valid = false;
                pending_response_mi01 = false;
            }
        }
    }
}

static void flush_optional_hid_output(void)
{
    uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD] = {0};
    if (!keyboard_idle_sent && tud_hid_n_ready(ITF_NUM_KEYBOARD) &&
        tud_hid_n_report(ITF_NUM_KEYBOARD, 0, report, sizeof(report))) {
        keyboard_idle_sent = true;
    }

    if (tud_hid_n_ready(ITF_NUM_GAMEPAD)) {
        uint8_t gamepad[CFG_TUD_HID_EP_BUFSIZE_GAMEPAD] = {0};
        if (bridge_take_gamepad_report(gamepad)) {
            (void)tud_hid_n_report(ITF_NUM_GAMEPAD, 0, gamepad, sizeof(gamepad));
        }
    }
}

int main(void)
{
    ring_init(&mi01_rx_ring);
    ring_init(&mi01_tx_ring);

    pio_uart_init();

    const tusb_rhport_init_t usb_config = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_AUTO,
    };
    tusb_init(0, &usb_config);

    while (true) {
        tud_task();
        receive_uart();
        flush_hid_output();
        flush_optional_hid_output();
        process_mi01_transport();
    }
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t request_length)
{
    if (instance == ITF_NUM_VENDOR) {
        (void)report_type;
        return handle_aux_get_report(instance, report_id, buffer, request_length, &mi01_tx_ring);
    }
    if (instance == ITF_NUM_MOUSE) {
        if (report_type == HID_REPORT_TYPE_INPUT && buffer != NULL) {
            uint8_t report[CFG_TUD_HID_EP_BUFSIZE_MOUSE] = {0};
            size_t len = serialize_mi00_report(pending_event.buttons, pending_event.x, pending_event.y,
                                               pending_event.wheel, pending_event.pan, report, sizeof(report));
            uint16_t copy_len = (request_length < (uint16_t)len) ? request_length : (uint16_t)len;
            memcpy(buffer, report, copy_len);
            return copy_len;
        }
        if (report_id == HID_CONTROL_REPORT_ID && report_type == HID_REPORT_TYPE_FEATURE &&
            request_length >= HID_FEATURE_BYTES) {
            memset(buffer, 0, HID_FEATURE_BYTES);
            feature_fragment_t fragment = {0};
            if (!take_feature_fragment(&fragment)) {
                if (reset_ack_pending) {
                    reset_ack_pending = false;
                    buffer[0] = HID_RESET_FLAG;
                }
                return HID_FEATURE_BYTES;
            }
            pending_response_valid = false;
            pending_response_mi01 = false;
            delivered_response_valid = true;
            delivered_response_sequence = fragment.sequence;
            delivered_response_signature = response_signature(fragment.sequence, &fragment.flags,
                                                               (size_t)fragment.length + 2);
            buffer[0] = fragment.flags;
            buffer[1] = fragment.length;
            memcpy(&buffer[2], fragment.data, fragment.length);
            send_response_ack(fragment.sequence);
            return HID_FEATURE_BYTES;
        }
    }
    // For any unexpected instance or unknown commands, safely return 0 without stalling
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type, const uint8_t *buffer,
                           uint16_t buffer_size)
{
    if (instance == ITF_NUM_VENDOR) {
        (void)report_type;
        (void)handle_aux_set_report(instance, report_id, buffer, buffer_size, &mi01_rx_ring);
        return;
    }
    if (instance == ITF_NUM_MOUSE) {
        if (report_id == HID_CONTROL_REPORT_ID && report_type == HID_REPORT_TYPE_FEATURE &&
            buffer_size >= 2 && buffer[1] <= LINK_FRAGMENT_DATA && (uint16_t)(buffer[1] + 2) <= buffer_size) {
            if (buffer[0] == HID_RESET_FLAG && buffer[1] == 0) {
                reset_feature_state();
                const uint8_t reset = 1;
                send_control_frame(LINK_TYPE_RESET, &reset, sizeof(reset));
                return;
            }
            send_control_frame(LINK_TYPE_COMMAND, buffer, (size_t)buffer[1] + 2);
        }
    }
    // For unexpected instances or unknown commands, discard without stalling
}

void tud_umount_cb(void)
{
    ring_flush(&mi01_rx_ring);
    ring_flush(&mi01_tx_ring);
    reset_feature_state();
    keyboard_idle_sent = false;
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
}

void tud_hid_set_protocol_cb(uint8_t instance, uint8_t protocol) {
    if (instance == ITF_NUM_MOUSE) {
        set_mi00_protocol_mode(protocol);
    }
}

bool tud_hid_set_idle_cb(uint8_t instance, uint8_t idle_rate)
{
    // TinyUSB stores and serves GET_IDLE per interface.  Returning true here
    // keeps SET_IDLE successful for both interfaces without inventing a
    // non-existent GET_IDLE callback API.
    (void)instance;
    (void)idle_rate;
    return true;
}
