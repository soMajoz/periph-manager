#include "mouse_protocol.h"
#include <string.h>

static uint8_t current_mi00_protocol = PROTOCOL_REPORT;

void set_mi00_protocol_mode(uint8_t protocol) {
    if (protocol == PROTOCOL_BOOT || protocol == PROTOCOL_REPORT) {
        current_mi00_protocol = protocol;
    }
}

uint8_t get_mi00_protocol_mode(void) {
    return current_mi00_protocol;
}

size_t serialize_mi00_report(uint8_t buttons, int16_t x, int16_t y, int8_t wheel, uint8_t* out_buf, size_t max_buf) {
    if (current_mi00_protocol == PROTOCOL_BOOT) {
        if (max_buf < 3) return 0;
        out_buf[0] = buttons;
        // Clamp to 8-bit signed limits for boot protocol
        int8_t clamp_x = (x > 127) ? 127 : ((x < -128) ? -128 : (int8_t)x);
        int8_t clamp_y = (y > 127) ? 127 : ((y < -128) ? -128 : (int8_t)y);
        out_buf[1] = (uint8_t)clamp_x;
        out_buf[2] = (uint8_t)clamp_y;
        return 3;
    } else {
        if (max_buf < 11) return 0;
        memset(out_buf, 0, 11);
        out_buf[0] = 0x01; // Report ID 1
        out_buf[1] = buttons;
        
        // UB-safe unsigned casting before shifting
        uint16_t ux = (uint16_t)x;
        uint16_t uy = (uint16_t)y;
        
        out_buf[2] = (uint8_t)(ux & 0xFF);
        out_buf[3] = (uint8_t)(ux >> 8);
        out_buf[4] = (uint8_t)(uy & 0xFF);
        out_buf[5] = (uint8_t)(uy >> 8);
        out_buf[6] = (uint8_t)wheel;
        // Bytes 7..10 remaining zero padded
        return 11;
    }
}
