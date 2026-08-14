// RP2040 bridge: USB HID mouse plus a private MI_01 Interrupt IN/OUT
// transport.  The legacy Feature Report callbacks remain available for
// compatibility, but the desktop client uses the isolated interrupt queues.
// A PIO UART on GP0/GP1 carries the existing bidirectional 0x5A control link.
// A dedicated hardware UART1 carries latency-sensitive physical HID input:
// ESP GPIO16 TX -> GP5 RX, ESP GPIO15 RX <- GP4 TX,
// ESP GPIO14 RTS -> GP6 CTS, ESP GPIO13 CTS <- GP7 RTS.

#include "tinyusb_api_check.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>


#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "hardware/uart.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "tusb.h"

#include "uart_rx.pio.h"
#include "uart_tx.pio.h"

#include "aux_interfaces.h"
#include "hid_keyboard_led_protocol.h"
#include "hid_keyboard_state.h"
#include "mouse_protocol.h"
#include "pm_gamepad_link.h"
#include "ring_buffer.h"
#include "usb_descriptors.h"
#include "xinput_descriptors.h"
#include "xinput_device.h"
#include "xinput_output.h"

enum {
    // Matches ESP32 UART1. This leaves enough bandwidth for every 1000 Hz
    // mouse report without a growing movement queue.
    UART_BAUD = 1000000,
    MOUSE_PACKET_START = 0xA5,
    MOUSE_PACKET_PAYLOAD_LENGTH = 10,
    MOUSE_PACKET_SIZE = 13,
    KEYBOARD_PACKET_START = 0xB5,
    KEYBOARD_PACKET_PAYLOAD_LENGTH = 8,
    KEYBOARD_PACKET_SIZE = 12,
    LINK_PACKET_START = 0x5A,
    LINK_MAX_PAYLOAD = 63,
    LINK_MAX_PACKET = 5 + LINK_MAX_PAYLOAD,
    LINK_TYPE_COMMAND = 0x10,
    LINK_TYPE_RESPONSE = 0x11,
    LINK_TYPE_RESPONSE_ACK = 0x12,
    LINK_TYPE_RESET = 0x13,
    LINK_TYPE_RESET_ACK = 0x14,
    LINK_TYPE_HID_UART_PROBE_ACK = 0x15,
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
    HID_UART_TX_PIN = 4,
    HID_UART_RX_PIN = 5,
    HID_UART_CTS_PIN = 6,
    HID_UART_RTS_PIN = 7,
    HID_UART_PROBE = 0xD3,
    HID_UART_PROBE_ACK = 0x3D,
    GAMEPAD_FRAME_TIMEOUT_MS = 10,
    GAMEPAD_STALE_TIMEOUT_MS = 100,
    XINPUT_NEUTRAL_SETTLE_MS = 12,
    USB_REENUMERATE_DISCONNECT_MS = 20,
};

#define HID_UART uart1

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

typedef struct {
    uint8_t packet[LINK_MAX_PACKET];
    uint8_t length;
    uint8_t expected_length;
    uint32_t last_rx_time_ms;
} uart_parser_t;

static uart_parser_t control_parser;
static uart_parser_t hid_parser;
static pm_gamepad_parser_t gamepad_parser;
static xinput_output_t xinput_output;
static uint32_t gamepad_last_rx_time_ms;
static bool requested_xinput_enabled = true;
static bool xinput_disable_neutral_submitted;
static bool usb_reenumeration_detached;
static uint32_t usb_reenumeration_deadline_ms;
static mouse_event_t event_queue[EVENT_QUEUE_LENGTH];
static uint8_t queue_read;
static uint8_t queue_write;
static mouse_event_t pending_event;
static bool has_pending_event;
static bool output_mode_known;
static bool output_mode_joystick;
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
static hid_keyboard_output_state_t keyboard_output_state;
static uint8_t keyboard_led_pending_mask;
static bool keyboard_led_update_pending;
static uint8_t keyboard_led_tx_sequence;
static uint8_t keyboard_led_tx_packet[PM_HID_KEYBOARD_LED_PACKET_SIZE];
static uint8_t keyboard_led_tx_length;
static uint8_t keyboard_led_tx_index;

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

static bool pio_rx_sm_buffer_pop(uint sm, uint8_t *byte)
{
    if (pio_sm_is_rx_fifo_empty(link_pio, sm)) {
        return false;
    }
    // With right-shift + autopush, the received byte is left-justified in
    // the 32-bit RX FIFO word.
    *byte = (uint8_t)(pio_sm_get(link_pio, sm) >> 24u);
    return true;
}

static bool pio_rx_buffer_pop(uint8_t *byte)
{
    return pio_rx_sm_buffer_pop(link_rx_sm, byte);
}

static void hid_uart_init(void)
{
    // Select the pin mux first, as recommended by the Pico SDK, so an ESP
    // that is already running cannot put bytes on an unconnected UART input
    // between peripheral enable and GPIO routing.
    gpio_set_function(HID_UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(HID_UART_RX_PIN, GPIO_FUNC_UART);
    gpio_set_function(HID_UART_CTS_PIN, GPIO_FUNC_UART);
    gpio_set_function(HID_UART_RTS_PIN, GPIO_FUNC_UART);
    uart_init(HID_UART, UART_BAUD);
    uart_set_format(HID_UART, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(HID_UART, true, true);
    uart_set_fifo_enabled(HID_UART, true);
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
    hid_keyboard_output_force_neutral(&keyboard_output_state);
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

static void process_keyboard_packet(const uint8_t *packet)
{
    if (packet[1] != KEYBOARD_PACKET_PAYLOAD_LENGTH || crc8(&packet[1], 10) != packet[11]) {
        ++malformed_packets;
        return;
    }
    pm_hid_keyboard_report_t report;
    memcpy(report.bytes, &packet[3], sizeof(report.bytes));
    (void)hid_keyboard_output_set(&keyboard_output_state, &report);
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

static bool consume_gamepad_byte(uint8_t value, uint32_t now)
{
    pm_gamepad_state_t state;
    uint16_t sequence = 0;
    uint8_t flags = 0;

    if (gamepad_parser.count > 0 &&
        (now - gamepad_last_rx_time_ms) > GAMEPAD_FRAME_TIMEOUT_MS) {
        pm_gamepad_parser_init(&gamepad_parser);
    }
    if (gamepad_parser.count == 0 && value != PM_GAMEPAD_FRAME_SYNC) {
        return false;
    }

    const pm_gamepad_parse_result_t result = pm_gamepad_parser_consume(
        &gamepad_parser, value, &state, &sequence, &flags);
    if (gamepad_parser.count > 0) {
        gamepad_last_rx_time_ms = now;
    }
    if (result == PM_GAMEPAD_PARSE_ACCEPTED) {
        const bool requested =
            (flags & PM_GAMEPAD_FRAME_FLAG_XINPUT_DISABLED) == 0U;
        if (requested != requested_xinput_enabled) {
            requested_xinput_enabled = requested;
            xinput_disable_neutral_submitted = false;
        }
        // USB-presence is consumed by the bridge itself. The XInput mailbox
        // sees only its neutral-barrier ordering bit.
        (void)xinput_output_accept(
            &xinput_output, now, sequence,
            flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER, &state);
    }
    if (result == PM_GAMEPAD_PARSE_REJECTED && gamepad_parser.count == 0 &&
        (value == MOUSE_PACKET_START ||
         value == KEYBOARD_PACKET_START)) {
        // A truncated D5 frame may consume the first byte of the next
        // physical report as its bad CRC. Re-offer that sync byte to the
        // A5/B5 parser so gamepad corruption cannot cost physical input.
        return false;
    }
    return true;
}

static void consume_uart_byte(uart_parser_t *parser, uint8_t value,
                              bool accept_control, bool accept_hid,
                              bool accept_gamepad)
{
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (parser->length > 0 && (now - parser->last_rx_time_ms) > 10) {
        parser->length = 0;
        parser->expected_length = 0;
    }
    parser->last_rx_time_ms = now;

    // A known A5/B5 packet owns the stream until it completes. At an idle
    // boundary D5 instead owns the full-state parser, so state bytes that
    // happen to equal A5/B5 cannot create a false physical report.
    if (accept_gamepad && parser->length == 0 &&
        consume_gamepad_byte(value, now)) {
        return;
    }

    if (parser->length == 0) {
        const bool hid_start = accept_hid &&
            (value == MOUSE_PACKET_START || value == KEYBOARD_PACKET_START);
        if (hid_start || (accept_control && value == LINK_PACKET_START)) {
            parser->packet[parser->length++] = value;
            parser->expected_length = 0;
        }
        return;
    }

    parser->packet[parser->length++] = value;
    if (parser->length == 2) {
        if (parser->packet[0] == MOUSE_PACKET_START) {
            if (parser->packet[1] != MOUSE_PACKET_PAYLOAD_LENGTH) {
                parser->length = 0;
                return;
            }
            parser->expected_length = MOUSE_PACKET_SIZE;
        } else if (parser->packet[0] == KEYBOARD_PACKET_START) {
            if (parser->packet[1] != KEYBOARD_PACKET_PAYLOAD_LENGTH) {
                parser->length = 0;
                return;
            }
            parser->expected_length = KEYBOARD_PACKET_SIZE;
        } else if (parser->packet[1] == 0 || parser->packet[1] > LINK_MAX_PAYLOAD) {
            parser->length = 0;
            return;
        } else {
            parser->expected_length = (uint8_t)(5 + parser->packet[1]);
        }
    }

    if (parser->expected_length != 0 && parser->length == parser->expected_length) {
        if (parser->packet[0] == MOUSE_PACKET_START) {
            process_mouse_packet(parser->packet);
        } else if (parser->packet[0] == KEYBOARD_PACKET_START) {
            process_keyboard_packet(parser->packet);
        } else {
            process_control_packet(parser->packet, parser->length);
        }
        parser->length = 0;
        parser->expected_length = 0;
    } else if (parser->length >= sizeof(parser->packet)) {
        parser->length = 0;
        parser->expected_length = 0;
    }
}

static void receive_control_uart(void)
{
    uint8_t value = 0;
    while (pio_rx_buffer_pop(&value)) {
        // Legacy A5/B5 input is accepted only to permit flashing RP2040
        // before ESP32. New ESP firmware emits only 0x5A on GP0/GP1.
        consume_uart_byte(&control_parser, value, true, true, false);
    }
}

static void receive_hid_uart(void)
{
    while (uart_is_readable(HID_UART)) {
        const uint8_t value = (uint8_t)uart_getc(HID_UART);
        if (hid_parser.length == 0 && gamepad_parser.count == 0 &&
            value == HID_UART_PROBE) {
            const uint8_t received = 1;
            // Report ESP->RP success over the already proven GP1->GPIO18
            // control path. This remains observable even if GP4->GPIO15 is
            // the half of the dedicated UART that is defective.
            send_control_frame(LINK_TYPE_HID_UART_PROBE_ACK, &received,
                               sizeof(received));
            uart_putc_raw(HID_UART, HID_UART_PROBE_ACK);
            continue;
        }
        consume_uart_byte(&hid_parser, value, false, true, true);
    }
}

static void queue_keyboard_led_update(uint8_t led_mask)
{
    // SET_REPORT can be delivered while the dedicated UART is flow-stopped.
    // Retain only the newest complete LED state; never block TinyUSB or the
    // mouse loop waiting for CTS.
    keyboard_led_pending_mask = led_mask & PM_HID_KEYBOARD_LED_MASK;
    keyboard_led_update_pending = true;
}

static void flush_keyboard_led_uart(void)
{
    if (keyboard_led_tx_index == keyboard_led_tx_length &&
        keyboard_led_update_pending) {
        keyboard_led_tx_length = (uint8_t)pm_hid_keyboard_led_encode(
            keyboard_led_tx_sequence++, keyboard_led_pending_mask,
            keyboard_led_tx_packet, sizeof(keyboard_led_tx_packet));
        keyboard_led_tx_index = 0;
        keyboard_led_update_pending = false;
    }

    // uart_is_writable() prevents a broken/missing reverse wire or a
    // deasserted CTS from ever freezing USB report servicing.
    while (keyboard_led_tx_index < keyboard_led_tx_length &&
           uart_is_writable(HID_UART)) {
        uart_putc_raw(HID_UART, keyboard_led_tx_packet[keyboard_led_tx_index++]);
    }
}

static void flush_hid_output(void)
{
    if (!has_pending_event && !take_event(&pending_event)) {
        return;
    }
    has_pending_event = true;
    if (pending_event.joystick) {
        // Task 1 is descriptor-only: keep the permanent XInput function
        // neutral until the full-state UART pipeline is installed. Discard
        // legacy generic-HID joystick events without blocking physical USB.
        memset(&pending_event, 0, sizeof(pending_event));
        has_pending_event = false;
        return;
    }
    if (!tud_hid_n_ready(ITF_NUM_MOUSE)) {
        return;
    }
    uint8_t report[CFG_TUD_HID_EP_BUFSIZE_MOUSE] = {0};
    const size_t report_length = serialize_mi00_report(
        pending_event.buttons,
        pending_event.x,
        pending_event.y,
        pending_event.wheel,
        pending_event.pan,
        report,
        sizeof(report));
    if (report_length == 0 || !tud_hid_n_report(ITF_NUM_MOUSE, 0, report, report_length)) {
        return;
    }
    if (get_mi00_protocol_mode() == PROTOCOL_BOOT) {
        const int16_t sent_x = (int8_t)report[1];
        const int16_t sent_y = (int8_t)report[2];
        pending_event.x -= sent_x;
        pending_event.y -= sent_y;
        pending_event.wheel = 0;
        pending_event.pan = 0;
    } else {
        const int16_t sent_x = (int16_t)((uint16_t)report[2] | ((uint16_t)report[3] << 8u));
        const int16_t sent_y = (int16_t)((uint16_t)report[4] | ((uint16_t)report[5] << 8u));
        pending_event.x -= sent_x;
        pending_event.y -= sent_y;
        pending_event.wheel = 0;
        pending_event.pan = 0;
    }
    const bool completed = pending_event.x == 0 && pending_event.y == 0 &&
                           pending_event.wheel == 0 && pending_event.pan == 0;
    if (completed) {
        has_pending_event = false;
    }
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
    pm_hid_keyboard_report_t report;
    if (tud_hid_n_ready(ITF_NUM_KEYBOARD)) {
        if (hid_keyboard_output_take(&keyboard_output_state, &report) &&
            !tud_hid_n_report(ITF_NUM_KEYBOARD, 0, report.bytes, sizeof(report.bytes))) {
            hid_keyboard_output_retry(&keyboard_output_state);
        }
    }

}

static void flush_xinput_output(void)
{
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    pm_xinput_report_t report;

    if (!pm_usb_xinput_enabled()) return;
    if (xinput_output_service_stale(&xinput_output, now,
                                    GAMEPAD_STALE_TIMEOUT_MS)) {
        /* A stale link is a session boundary: the ESP may reboot and restart
         * its sequence at zero while the RP2040 remains mounted. */
        pm_gamepad_parser_init(&gamepad_parser);
    }
    if (xinput_device_ready() &&
        xinput_output_take_at(&xinput_output, now, &report)) {
        if (!xinput_device_submit(&report)) {
            xinput_output_retry(&xinput_output);
        } else if (!requested_xinput_enabled) {
            // The disable request is always carried by a neutral barrier.
            // Leave several XInput poll intervals for the host to consume it
            // before taking the composite device off the bus.
            xinput_disable_neutral_submitted = true;
            usb_reenumeration_deadline_ms = now + XINPUT_NEUTRAL_SETTLE_MS;
        }
    }
}

static void service_usb_reenumeration(void)
{
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (usb_reenumeration_detached) {
        if ((int32_t)(now - usb_reenumeration_deadline_ms) < 0) return;
        pm_usb_set_xinput_enabled(requested_xinput_enabled);
        pm_gamepad_parser_init(&gamepad_parser);
        xinput_output_init(&xinput_output);
        tud_connect();
        usb_reenumeration_detached = false;
        xinput_disable_neutral_submitted = false;
        return;
    }

    const bool current = pm_usb_xinput_enabled();
    if (current == requested_xinput_enabled) {
        xinput_disable_neutral_submitted = false;
        return;
    }
    if (current && !requested_xinput_enabled) {
        if (!xinput_disable_neutral_submitted ||
            (int32_t)(now - usb_reenumeration_deadline_ms) < 0) {
            return;
        }
    }

    // TinyUSB exposes one composite configuration, so changing whether the
    // XInput interfaces exist necessarily reconnects the three HID
    // interfaces too. This non-blocking gap is short and all output state was
    // released above, preventing stuck mouse/keyboard/gamepad buttons.
    tud_disconnect();
    usb_reenumeration_detached = true;
    usb_reenumeration_deadline_ms = now + USB_REENUMERATE_DISCONNECT_MS;
}

int main(void)
{
    ring_init(&mi01_rx_ring);
    ring_init(&mi01_tx_ring);
    hid_keyboard_output_init(&keyboard_output_state);
    pm_gamepad_parser_init(&gamepad_parser);
    xinput_output_init(&xinput_output);

    pio_uart_init();
    hid_uart_init();

    const tusb_rhport_init_t usb_config = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_AUTO,
    };
    tusb_init(0, &usb_config);
    hid_keyboard_output_force_neutral(&keyboard_output_state);

    while (true) {
        tud_task();
        receive_control_uart();
        receive_hid_uart();
        flush_keyboard_led_uart();
        flush_hid_output();
        flush_optional_hid_output();
        flush_xinput_output();
        service_usb_reenumeration();
        process_mi01_transport();
    }
}

void tud_mount_cb(void)
{
    hid_keyboard_output_force_neutral(&keyboard_output_state);
    pm_gamepad_parser_init(&gamepad_parser);
    xinput_output_init(&xinput_output);
    // Establish the reverse RP->ESP path even if Windows does not emit an
    // initial keyboard Output report for this composite device. Subsequent
    // SET_REPORT callbacks replace this neutral value with the actual locks.
    queue_keyboard_led_update(0);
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
    if (instance == ITF_NUM_KEYBOARD && report_id == 0 &&
        report_type == HID_REPORT_TYPE_OUTPUT && buffer != NULL &&
        buffer_size >= 1) {
        queue_keyboard_led_update(buffer[0]);
        return;
    }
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
    // If the RP2040 remains powered while its upstream PC disappears, clear
    // stale lock indicators on the still-powered physical keyboard.
    queue_keyboard_led_update(0);
    ring_flush(&mi01_rx_ring);
    ring_flush(&mi01_tx_ring);
    reset_feature_state();
    // Nothing can be delivered while unmounted. Clear the pending tail;
    // tud_mount_cb() requests a fresh neutral report after enumeration.
    hid_keyboard_output_init(&keyboard_output_state);
    pm_gamepad_parser_init(&gamepad_parser);
    xinput_output_init(&xinput_output);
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
