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

size_t serialize_mi00_report(uint16_t buttons, int16_t x, int16_t y, int8_t wheel, int8_t pan, uint8_t* out_buf, size_t max_buf) {
    if (out_buf == NULL) return 0;
    if (current_mi00_protocol == PROTOCOL_BOOT) {
        if (max_buf < 3) return 0;
        out_buf[0] = (uint8_t)(buttons & 0xFFu);
        // The standard Boot Mouse report is exactly three bytes.  Keep the
        // range symmetric with the HID descriptor's logical limits.
        int8_t clamp_x = (x > 127) ? 127 : ((x < -127) ? -127 : (int8_t)x);
        int8_t clamp_y = (y > 127) ? 127 : ((y < -127) ? -127 : (int8_t)y);
        out_buf[1] = (uint8_t)clamp_x;
        out_buf[2] = (uint8_t)clamp_y;
        return 3;
    } else {
        if (max_buf < 8) return 0;
        memset(out_buf, 0, 8);
        // MI_00 has no Report ID in its descriptor.  Report Protocol is
        // an eight-byte payload: 16-bit buttons, 16-bit X/Y, vertical wheel,
        // and horizontal wheel / tilt (pan).
        uint16_t ubuttons = (uint16_t)buttons;
        uint16_t ux = (uint16_t)x;
        uint16_t uy = (uint16_t)y;
        
        out_buf[0] = (uint8_t)(ubuttons & 0xFFu);
        out_buf[1] = (uint8_t)((ubuttons >> 8u) & 0xFFu);
        out_buf[2] = (uint8_t)(ux & 0xFFu);
        out_buf[3] = (uint8_t)((ux >> 8u) & 0xFFu);
        out_buf[4] = (uint8_t)(uy & 0xFFu);
        out_buf[5] = (uint8_t)((uy >> 8u) & 0xFFu);
        out_buf[6] = (uint8_t)wheel;
        out_buf[7] = (uint8_t)pan;
        return 8;
    }
}
