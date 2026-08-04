// RP2040 bridge: USB HID mouse plus a private HID Feature Report transport.
// UART0 GP0/GP1 connects only to the ESP32-S3.  Mouse reports travel ESP->RP
// as 0xA5 frames; controller state travels in both directions as 0x5A frames.

#include "tinyusb_api_check.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>


#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "tusb.h"

#include "aux_interfaces.h"
#include "mouse_protocol.h"
#include "ring_buffer.h"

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
    LINK_FRAGMENT_DATA = 61,
    EVENT_REPORT = 0x01,
    EVENT_CONNECTED = 0x02,
    EVENT_DISCONNECTED = 0x03,
    EVENT_QUEUE_LENGTH = 64,
    // Responses are intentionally acknowledged after the host has fetched
    // the Feature Report.  This keeps the UART stream back-pressured by the
    // HID host instead of allowing a long archive to overrun RP2040 RAM.
    FEATURE_QUEUE_LENGTH = 32,
    HID_MOUSE_REPORT_ID = 1,
    HID_CONTROL_REPORT_ID = 2,
    HID_FEATURE_BYTES = 63,
    HID_RESET_FLAG = 1u << 7,
};

typedef struct __attribute__((packed)) {
    uint8_t buttons;
    int8_t x;
    int8_t y;
    int8_t wheel;
    int8_t pan;
} pm_hid_mouse_report_t;

typedef struct {
    uint8_t buttons;
    int16_t x;
    int16_t y;
    int8_t wheel;
    int8_t pan;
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
static bool sequence_known;
static uint8_t expected_sequence;
static uint32_t malformed_packets;
static uint32_t dropped_packets;
static uint8_t link_sequence;
static feature_fragment_t feature_queue[FEATURE_QUEUE_LENGTH];
static volatile uint8_t feature_read;
static volatile uint8_t feature_write;
static bool pending_response_valid;
static uint8_t pending_response_sequence;
static uint16_t pending_response_signature;
static bool delivered_response_valid;
static uint8_t delivered_response_sequence;
static uint16_t delivered_response_signature;
static bool reset_ack_pending;

static pm1_ring_buffer_t mi01_rx_ring;
static pm1_ring_buffer_t mi01_tx_ring;

#define UART_RX_BUFFER_SIZE 16384
static uint8_t uart_rx_buffer[UART_RX_BUFFER_SIZE];
static volatile uint16_t uart_rx_head = 0;
static volatile uint16_t uart_rx_tail = 0;

static void on_uart_rx(void)
{
    while (uart_is_readable(uart0)) {
        const uint8_t ch = uart_getc(uart0);
        const uint16_t next_head = (uart_rx_head + 1) % UART_RX_BUFFER_SIZE;
        if (next_head != uart_rx_tail) {
            uart_rx_buffer[uart_rx_head] = ch;
            uart_rx_head = next_head;
        }
    }
}

static bool rx_buffer_pop(uint8_t *byte)
{
    if (uart_rx_head == uart_rx_tail) {
        return false;
    }
    *byte = uart_rx_buffer[uart_rx_tail];
    uart_rx_tail = (uart_rx_tail + 1) % UART_RX_BUFFER_SIZE;
    return true;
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

static int8_t clamp_i8(int16_t value)
{
    return value > 127 ? 127 : (value < -127 ? -127 : (int8_t)value);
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
    fragment->flags = payload[0];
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
    delivered_response_valid = false;
    reset_ack_pending = false;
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
    uart_write_blocking(uart0, packet, 5 + payload_length);
}

static void send_response_ack(uint8_t sequence)
{
    const uint8_t acknowledgement[2] = {1, sequence};
    send_control_frame(LINK_TYPE_RESPONSE_ACK, acknowledgement, sizeof(acknowledgement));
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
    case EVENT_REPORT:
        queue_event((mouse_event_t){
            .buttons = packet[4],
            .x = decode_i16_le(&packet[5]),
            .y = decode_i16_le(&packet[7]),
            .wheel = (int8_t)packet[9],
            .pan = (int8_t)packet[10],
            .send_even_if_idle = true,
        });
        break;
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
        return;
    }
    if (packet[3] == LINK_TYPE_RESET_ACK) {
        reset_feature_state();
        reset_ack_pending = true;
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
            return;
        }
        if (delivered_response_valid && delivered_response_sequence == packet[2] &&
            delivered_response_signature == signature) {
            send_response_ack(packet[2]);
            return;
        }
        if (queue_feature_fragment(packet[2], &packet[4], packet[1])) {
            pending_response_valid = true;
            pending_response_sequence = packet[2];
            pending_response_signature = signature;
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

static void flush_hid_output(void)
{
    if (!has_pending_event && !take_event(&pending_event)) {
        return;
    }
    has_pending_event = true;
    if (!tud_hid_n_ready(0)) {
        return;
    }
    pm_hid_mouse_report_t report = {
        .buttons = pending_event.buttons,
        .x = clamp_i8(pending_event.x),
        .y = clamp_i8(pending_event.y),
        .wheel = pending_event.wheel,
        .pan = pending_event.pan,
    };
    if (!tud_hid_n_report(0, HID_MOUSE_REPORT_ID, &report, sizeof(report))) {
        return;
    }
    pending_event.x -= report.x;
    pending_event.y -= report.y;
    pending_event.wheel -= report.wheel;
    pending_event.pan -= report.pan;
    const bool completed = pending_event.x == 0 && pending_event.y == 0 &&
                           pending_event.wheel == 0 && pending_event.pan == 0;
    if (completed) {
        has_pending_event = false;
    }
}

static void process_mi01_transport(void)
{
    uint8_t rx_frame[PM1_FRAME_SIZE];
    while (ring_pop(&mi01_rx_ring, rx_frame)) {
        // Safe main-loop processing of isolated MI_01 interrupt OUT reports (Issue #2273).
        (void)rx_frame;
    }
    if (tud_hid_n_ready(1) && mi01_tx_ring.count > 0) {
        uint8_t tx_frame[PM1_FRAME_SIZE];
        if (ring_pop(&mi01_tx_ring, tx_frame)) {
            tud_hid_n_report(1, 0, tx_frame, PM1_FRAME_SIZE);
        }
    }
}

int main(void)
{
    ring_init(&mi01_rx_ring);
    ring_init(&mi01_tx_ring);

    uart_init(uart0, UART_BAUD);
    gpio_set_function(0, GPIO_FUNC_UART); // GP0: ESP32 GPIO18 RX
    gpio_set_function(1, GPIO_FUNC_UART); // GP1: ESP32 GPIO17 TX
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(uart0, false, false);
    uart_set_fifo_enabled(uart0, true);

    irq_set_exclusive_handler(UART0_IRQ, on_uart_rx);
    irq_set_enabled(UART0_IRQ, true);
    uart_set_irq_enables(uart0, true, false);

    const tusb_rhport_init_t usb_config = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_AUTO,
    };
    tusb_init(0, &usb_config);

    while (true) {
        tud_task();
        receive_uart();
        flush_hid_output();
        process_mi01_transport();
    }
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t request_length)
{
    if (instance >= 2) {
        return handle_aux_get_report(instance, report_id, buffer, request_length);
    }
    if (instance != 0 || report_id != HID_CONTROL_REPORT_ID || report_type != HID_REPORT_TYPE_FEATURE ||
        request_length < HID_FEATURE_BYTES) {
        return 0;
    }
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

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type, const uint8_t *buffer,
                           uint16_t buffer_size)
{
    if (instance >= 2) {
        (void)handle_aux_set_report(instance, report_id, buffer, buffer_size);
        return;
    }
    if (instance == 1 && report_id == 0 && buffer_size <= PM1_FRAME_SIZE) {
        ring_push(&mi01_rx_ring, buffer, buffer_size);
        return;
    }
    if (instance != 0 || report_id != HID_CONTROL_REPORT_ID || report_type != HID_REPORT_TYPE_FEATURE ||
        buffer_size < 2 || buffer[1] > LINK_FRAGMENT_DATA || (uint16_t)(buffer[1] + 2) > buffer_size) {
        return;
    }
    if (buffer[0] == HID_RESET_FLAG && buffer[1] == 0) {
        reset_feature_state();
        const uint8_t reset = 1;
        send_control_frame(LINK_TYPE_RESET, &reset, sizeof(reset));
        return;
    }
    send_control_frame(LINK_TYPE_COMMAND, buffer, (size_t)buffer[1] + 2);
}

void tud_umount_cb(void)
{
    ring_flush(&mi01_rx_ring);
    ring_flush(&mi01_tx_ring);
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
}

void tud_hid_set_protocol_cb(uint8_t instance, uint8_t protocol) {
    if (instance == 0) {
        set_mi00_protocol_mode(protocol);
    }
}

uint8_t tud_hid_get_protocol_cb(uint8_t instance) {
    if (instance == 0) {
        return get_mi00_protocol_mode();
    }
    return PROTOCOL_REPORT;
}

