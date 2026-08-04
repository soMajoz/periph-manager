#ifndef MOUSE_PROTOCOL_H
#define MOUSE_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    PROTOCOL_BOOT = 0,
    PROTOCOL_REPORT = 1
} hid_protocol_mode_t;

void set_mi00_protocol_mode(uint8_t protocol);
uint8_t get_mi00_protocol_mode(void);
size_t serialize_mi00_report(uint16_t buttons, int16_t x, int16_t y, int8_t wheel, int8_t pan, uint8_t* out_buf, size_t max_buf);

#endif // MOUSE_PROTOCOL_H
