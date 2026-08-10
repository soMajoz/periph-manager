#include "ble_stream_core.h"

#include <limits.h>

void pm_ble_rx_init(pm_ble_rx_state_t *state) {
    pm_ble_rx_reset(state);
}

void pm_ble_rx_reset(pm_ble_rx_state_t *state) {
    if (state == NULL) {
        return;
    }
    state->length = 0u;
    state->discarding_oversized_line = false;
}

pm_ble_rx_result_t pm_ble_rx_push(pm_ble_rx_state_t *state,
                                  const uint8_t *bytes,
                                  size_t size,
                                  pm_ble_line_callback_t callback,
                                  void *context) {
    pm_ble_rx_result_t result = PM_BLE_RX_OK;
    size_t byte_index;

    if (state == NULL || (bytes == NULL && size != 0u)) {
        return PM_BLE_RX_LINE_TOO_LONG;
    }

    for (byte_index = 0u; byte_index < size; ++byte_index) {
        const uint8_t byte = bytes[byte_index];

        if (state->discarding_oversized_line) {
            if (byte == (uint8_t)'\n') {
                state->discarding_oversized_line = false;
                state->length = 0u;
            }
            continue;
        }

        if (byte == (uint8_t)'\n') {
            size_t line_size = state->length;
            if (line_size > 0u && state->line[line_size - 1u] == (uint8_t)'\r') {
                --line_size;
            }
            if (callback != NULL) {
                callback(state->line, line_size, context);
            }
            state->length = 0u;
            continue;
        }

        if (state->length >= PM_BLE_RX_CAPACITY - 1u) {
            state->length = 0u;
            state->discarding_oversized_line = true;
            result = PM_BLE_RX_LINE_TOO_LONG;
            continue;
        }

        state->line[state->length] = byte;
        ++state->length;
    }

    return result;
}

static void ring_init(pm_ble_tx_ring_t *ring, uint8_t *storage, size_t capacity) {
    ring->storage = storage;
    ring->capacity = capacity;
    ring->read_index = 0u;
    ring->write_index = 0u;
    ring->used = 0u;
}

static void ring_reset(pm_ble_tx_ring_t *ring) {
    ring->read_index = 0u;
    ring->write_index = 0u;
    ring->used = 0u;
}

static void ring_write_byte(pm_ble_tx_ring_t *ring, uint8_t value) {
    ring->storage[ring->write_index] = value;
    ring->write_index = (ring->write_index + 1u) % ring->capacity;
    ++ring->used;
}

static uint8_t ring_read_byte(pm_ble_tx_ring_t *ring) {
    const uint8_t value = ring->storage[ring->read_index];
    ring->read_index = (ring->read_index + 1u) % ring->capacity;
    --ring->used;
    return value;
}

static pm_ble_tx_ring_t *ring_for_class(pm_ble_tx_state_t *state,
                                        pm_ble_tx_class_t message_class) {
    if (message_class == PM_BLE_TX_REPLY) {
        return &state->replies;
    }
    if (message_class == PM_BLE_TX_EVENT) {
        return &state->events;
    }
    return NULL;
}

void pm_ble_tx_init(pm_ble_tx_state_t *state,
                    uint8_t *reply_storage,
                    size_t reply_capacity,
                    uint8_t *event_storage,
                    size_t event_capacity) {
    if (state == NULL) {
        return;
    }
    ring_init(&state->replies, reply_storage, reply_capacity);
    ring_init(&state->events, event_storage, event_capacity);
    state->active_remaining = 0u;
    state->active_class = PM_BLE_TX_REPLY;
    state->active_record = false;
}

void pm_ble_tx_reset(pm_ble_tx_state_t *state) {
    if (state == NULL) {
        return;
    }
    ring_reset(&state->replies);
    ring_reset(&state->events);
    state->active_remaining = 0u;
    state->active_class = PM_BLE_TX_REPLY;
    state->active_record = false;
}

bool pm_ble_tx_enqueue(pm_ble_tx_state_t *state,
                       pm_ble_tx_class_t message_class,
                       const uint8_t *bytes,
                       size_t size) {
    pm_ble_tx_ring_t *ring;
    size_t byte_index;

    if (state == NULL || bytes == NULL || size == 0u || size > UINT16_MAX) {
        return false;
    }
    ring = ring_for_class(state, message_class);
    if (ring == NULL || ring->storage == NULL || ring->capacity < 2u ||
        size + 2u > ring->capacity - ring->used) {
        return false;
    }

    ring_write_byte(ring, (uint8_t)(size & 0xffu));
    ring_write_byte(ring, (uint8_t)((size >> 8u) & 0xffu));
    for (byte_index = 0u; byte_index < size; ++byte_index) {
        ring_write_byte(ring, bytes[byte_index]);
    }
    return true;
}

static bool select_next_record(pm_ble_tx_state_t *state) {
    pm_ble_tx_ring_t *ring;
    uint16_t record_size;

    if (state->replies.used >= 2u) {
        state->active_class = PM_BLE_TX_REPLY;
    } else if (state->events.used >= 2u) {
        state->active_class = PM_BLE_TX_EVENT;
    } else {
        return false;
    }

    ring = ring_for_class(state, state->active_class);
    record_size = ring_read_byte(ring);
    record_size |= (uint16_t)((uint16_t)ring_read_byte(ring) << 8u);
    state->active_remaining = record_size;
    state->active_record = record_size != 0u;
    return state->active_record;
}

size_t pm_ble_tx_take(pm_ble_tx_state_t *state,
                      uint8_t *output,
                      size_t output_capacity) {
    pm_ble_tx_ring_t *ring;
    size_t take_size;
    size_t byte_index;

    if (state == NULL || output == NULL || output_capacity == 0u) {
        return 0u;
    }
    if (!state->active_record && !select_next_record(state)) {
        return 0u;
    }

    ring = ring_for_class(state, state->active_class);
    take_size = state->active_remaining < output_capacity
                    ? state->active_remaining
                    : output_capacity;
    for (byte_index = 0u; byte_index < take_size; ++byte_index) {
        output[byte_index] = ring_read_byte(ring);
    }
    state->active_remaining -= take_size;
    if (state->active_remaining == 0u) {
        state->active_record = false;
    }
    return take_size;
}
