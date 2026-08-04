#include "ring_buffer.h"
#include <string.h>

void ring_init(pm1_ring_buffer_t* rb) {
    if (rb == NULL) return;
    rb->head = 0;
    rb->tail = 0;
    rb->count = 0;
    rb->dropped_packets = 0;
}

bool ring_push(pm1_ring_buffer_t* rb, const uint8_t* data, uint16_t len) {
    if (rb == NULL || data == NULL || len == 0 || len > PM1_FRAME_SIZE) return false;
    if (data[0] != VENDOR_REPORT_ID_SHORT && data[0] != VENDOR_REPORT_ID_LONG) {
        return false;
    }
    if (rb->count >= RING_DEPTH) {
        rb->dropped_packets++;
        return false;
    }
    memset(rb->frames[rb->head], 0, PM1_FRAME_SIZE);
    memcpy(rb->frames[rb->head], data, len);
    rb->head = (uint8_t)((rb->head + 1u) % RING_DEPTH);
    rb->count++;
    return true;
}

bool ring_pop(pm1_ring_buffer_t* rb, uint8_t* out_data) {
    if (rb == NULL || out_data == NULL || rb->count == 0) return false;
    memcpy(out_data, rb->frames[rb->tail], PM1_FRAME_SIZE);
    rb->tail = (uint8_t)((rb->tail + 1u) % RING_DEPTH);
    rb->count--;
    return true;
}

bool ring_peek(const pm1_ring_buffer_t* rb, uint8_t* out_data) {
    if (rb == NULL || out_data == NULL || rb->count == 0) return false;
    memcpy(out_data, rb->frames[rb->tail], PM1_FRAME_SIZE);
    return true;
}

void ring_flush(pm1_ring_buffer_t* rb) {
    if (rb == NULL) return;
    rb->head = 0;
    rb->tail = 0;
    rb->count = 0;
}
