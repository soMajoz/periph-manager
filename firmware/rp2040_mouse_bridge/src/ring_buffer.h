#ifndef RING_BUFFER_H
#define RING_BUFFER_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <assert.h>

#define PM1_FRAME_SIZE 20
#define RING_DEPTH 32

#define VENDOR_REPORT_ID_SHORT 0x10
#define VENDOR_REPORT_ID_LONG  0x11

static_assert(PM1_FRAME_SIZE == 20, "PM1_FRAME_SIZE must match G502 HERO auxiliary packet size of 20 bytes");
static_assert((RING_DEPTH & (RING_DEPTH - 1)) == 0, "RING_DEPTH must be a power of two");

typedef struct {
    uint8_t frames[RING_DEPTH][PM1_FRAME_SIZE];
    volatile uint8_t head;
    volatile uint8_t tail;
    volatile uint8_t count;
    volatile uint32_t dropped_packets;
} pm1_ring_buffer_t;

static_assert(sizeof(((pm1_ring_buffer_t*)0)->frames[0]) == PM1_FRAME_SIZE, "Frame buffer boundary mismatch");
static_assert(sizeof(((pm1_ring_buffer_t*)0)->frames) == RING_DEPTH * PM1_FRAME_SIZE, "Ring buffer storage capacity mismatch");

void ring_init(pm1_ring_buffer_t* rb);
bool ring_push(pm1_ring_buffer_t* rb, const uint8_t* data, uint16_t len);
bool ring_peek(const pm1_ring_buffer_t* rb, uint8_t* out_data);
bool ring_pop(pm1_ring_buffer_t* rb, uint8_t* out_data);
void ring_flush(pm1_ring_buffer_t* rb);

#endif // RING_BUFFER_H
