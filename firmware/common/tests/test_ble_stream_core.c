#include "ble_stream_core.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    MAX_COLLECTED_LINES = 8,
    MAX_COLLECTED_LINE_SIZE = PM_BLE_RX_CAPACITY,
};

static uint8_t collected[MAX_COLLECTED_LINES][MAX_COLLECTED_LINE_SIZE];
static size_t collected_lengths[MAX_COLLECTED_LINES];
static size_t collected_count;

static void reset_collector(void) {
    memset(collected, 0, sizeof collected);
    memset(collected_lengths, 0, sizeof collected_lengths);
    collected_count = 0u;
}

static void collect_line(const uint8_t *line, size_t size, void *context) {
    (void)context;
    assert(collected_count < MAX_COLLECTED_LINES);
    assert(size < MAX_COLLECTED_LINE_SIZE);
    if (size > 0u) {
        memcpy(collected[collected_count], line, size);
    }
    collected_lengths[collected_count] = size;
    ++collected_count;
}

static void arbitrary_fragments_emit_exact_lines(void) {
    pm_ble_rx_state_t rx;
    reset_collector();
    pm_ble_rx_init(&rx);

    assert(pm_ble_rx_push(&rx, (const uint8_t *)"Sfoo=", 5u, collect_line, NULL) ==
           PM_BLE_RX_OK);
    assert(pm_ble_rx_push(&rx, (const uint8_t *)"1\nP\n", 4u, collect_line, NULL) ==
           PM_BLE_RX_OK);
    assert(collected_count == 2u);
    assert(collected_lengths[0] == 6u && memcmp(collected[0], "Sfoo=1", 6u) == 0);
    assert(collected_lengths[1] == 1u && memcmp(collected[1], "P", 1u) == 0);
}

static void crlf_and_empty_lines_are_preserved_as_lines(void) {
    pm_ble_rx_state_t rx;
    reset_collector();
    pm_ble_rx_init(&rx);

    assert(pm_ble_rx_push(&rx, (const uint8_t *)"A\r\n\n\r\n", 7u, collect_line, NULL) ==
           PM_BLE_RX_OK);
    assert(collected_count == 3u);
    assert(collected_lengths[0] == 1u && collected[0][0] == (uint8_t)'A');
    assert(collected_lengths[1] == 0u);
    assert(collected_lengths[2] == 0u);
}

static void maximum_command_payload_is_383_bytes(void) {
    uint8_t input[PM_BLE_RX_CAPACITY];
    pm_ble_rx_state_t rx;
    memset(input, 'x', sizeof input);
    input[sizeof input - 1u] = (uint8_t)'\n';
    reset_collector();
    pm_ble_rx_init(&rx);

    assert(pm_ble_rx_push(&rx, input, sizeof input, collect_line, NULL) == PM_BLE_RX_OK);
    assert(collected_count == 1u);
    assert(collected_lengths[0] == PM_BLE_RX_CAPACITY - 1u);
}

static void oversized_line_is_discarded_until_newline_then_recovers(void) {
    uint8_t input[PM_BLE_RX_CAPACITY + 4u];
    pm_ble_rx_state_t rx;
    memset(input, 'z', PM_BLE_RX_CAPACITY);
    input[PM_BLE_RX_CAPACITY] = (uint8_t)'\n';
    input[PM_BLE_RX_CAPACITY + 1u] = (uint8_t)'P';
    input[PM_BLE_RX_CAPACITY + 2u] = (uint8_t)'\n';
    input[PM_BLE_RX_CAPACITY + 3u] = (uint8_t)'\n';
    reset_collector();
    pm_ble_rx_init(&rx);

    assert(pm_ble_rx_push(&rx, input, sizeof input, collect_line, NULL) ==
           PM_BLE_RX_LINE_TOO_LONG);
    assert(collected_count == 2u);
    assert(collected_lengths[0] == 1u && collected[0][0] == (uint8_t)'P');
    assert(collected_lengths[1] == 0u);
}

static void rx_reset_drops_an_incomplete_line(void) {
    pm_ble_rx_state_t rx;
    reset_collector();
    pm_ble_rx_init(&rx);
    assert(pm_ble_rx_push(&rx, (const uint8_t *)"stale", 5u, collect_line, NULL) ==
           PM_BLE_RX_OK);
    pm_ble_rx_reset(&rx);
    assert(pm_ble_rx_push(&rx, (const uint8_t *)"P\n", 2u, collect_line, NULL) ==
           PM_BLE_RX_OK);
    assert(collected_count == 1u);
    assert(collected_lengths[0] == 1u && collected[0][0] == (uint8_t)'P');
}

static void replies_preempt_events_without_corruption(void) {
    uint8_t reply_storage[32], event_storage[32], out[8];
    pm_ble_tx_state_t tx;
    pm_ble_tx_init(&tx, reply_storage, sizeof reply_storage,
                   event_storage, sizeof event_storage);

    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_EVENT, (const uint8_t *)"event", 5u));
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"ok", 2u));
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 2u && memcmp(out, "ok", 2u) == 0);
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 5u && memcmp(out, "event", 5u) == 0);
}

static void queue_wrap_preserves_record_bytes(void) {
    uint8_t reply_storage[12], event_storage[4], out[8];
    pm_ble_tx_state_t tx;
    pm_ble_tx_init(&tx, reply_storage, sizeof reply_storage,
                   event_storage, sizeof event_storage);

    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"12345", 5u));
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 5u && memcmp(out, "12345", 5u) == 0);
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"abcdef", 6u));
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 6u && memcmp(out, "abcdef", 6u) == 0);
}

static void failed_enqueue_cannot_expose_a_partial_record(void) {
    uint8_t reply_storage[8], event_storage[4], out[8];
    pm_ble_tx_state_t tx;
    pm_ble_tx_init(&tx, reply_storage, sizeof reply_storage,
                   event_storage, sizeof event_storage);

    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"abc", 3u));
    assert(!pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"xy", 2u));
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 3u && memcmp(out, "abc", 3u) == 0);
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 0u);
}

static void partial_take_finishes_one_record_before_switching_class(void) {
    uint8_t reply_storage[16], event_storage[16], out[3];
    pm_ble_tx_state_t tx;
    pm_ble_tx_init(&tx, reply_storage, sizeof reply_storage,
                   event_storage, sizeof event_storage);

    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_EVENT, (const uint8_t *)"abcdef", 6u));
    assert(pm_ble_tx_take(&tx, out, 2u) == 2u && memcmp(out, "ab", 2u) == 0);
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"ok", 2u));
    assert(pm_ble_tx_take(&tx, out, 2u) == 2u && memcmp(out, "cd", 2u) == 0);
    assert(pm_ble_tx_take(&tx, out, 2u) == 2u && memcmp(out, "ef", 2u) == 0);
    assert(pm_ble_tx_take(&tx, out, 2u) == 2u && memcmp(out, "ok", 2u) == 0);
}

static void tx_reset_drops_queued_and_partially_sent_records(void) {
    uint8_t reply_storage[16], event_storage[16], out[8];
    pm_ble_tx_state_t tx;
    pm_ble_tx_init(&tx, reply_storage, sizeof reply_storage,
                   event_storage, sizeof event_storage);
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_EVENT, (const uint8_t *)"stale", 5u));
    assert(pm_ble_tx_take(&tx, out, 2u) == 2u);

    pm_ble_tx_reset(&tx);
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 0u);
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"new", 3u));
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 3u && memcmp(out, "new", 3u) == 0);
}

int main(void) {
    arbitrary_fragments_emit_exact_lines();
    crlf_and_empty_lines_are_preserved_as_lines();
    maximum_command_payload_is_383_bytes();
    oversized_line_is_discarded_until_newline_then_recovers();
    rx_reset_drops_an_incomplete_line();
    replies_preempt_events_without_corruption();
    queue_wrap_preserves_record_bytes();
    failed_enqueue_cannot_expose_a_partial_record();
    partial_take_finishes_one_record_before_switching_class();
    tx_reset_drops_queued_and_partially_sent_records();
    return 0;
}
