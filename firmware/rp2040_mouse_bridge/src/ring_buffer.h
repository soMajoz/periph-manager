#ifndef RING_BUFFER_H
#define RING_BUFFER_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define PM1_FRAME_SIZE 64
#define RING_DEPTH 8

typedef struct {
    uint8_t frames[RING_DEPTH][PM1_FRAME_SIZE];
    volatile uint8_t head;
    volatile uint8_t tail;
    volatile uint8_t count;
    volatile uint32_t dropped_packets;
} pm1_ring_buffer_t;

void ring_init(pm1_ring_buffer_t* rb);
bool ring_push(pm1_ring_buffer_t* rb, const uint8_t* data, uint16_t len);
bool ring_pop(pm1_ring_buffer_t* rb, uint8_t* out_data);
void ring_flush(pm1_ring_buffer_t* rb);

#endif // RING_BUFFER_H
