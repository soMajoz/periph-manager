#include "aux_interfaces.h"
#include <string.h>

uint16_t handle_aux_get_report(uint8_t instance, uint8_t report_id, uint8_t *buffer, uint16_t reqlen)
{
    if (instance == 2) { // MI_02 Vendor Aux
        if (report_id == 1 || report_id == 2) {
            uint16_t len = (reqlen < 64) ? reqlen : 64;
            memset(buffer, 0, len);
            return len;
        }
    } else if (instance == 3) { // MI_03 Keyboard
        (void)report_id;
        uint16_t len = (reqlen < 20) ? reqlen : 20;
        memset(buffer, 0, len);
        return len;
    }
    return 0;
}

bool handle_aux_set_report(uint8_t instance, uint8_t report_id, const uint8_t *buffer, uint16_t bufsize)
{
    (void)buffer;
    if (instance == 2) { // MI_02 Vendor Aux
        // Acknowledge vendor SET_REPORT requests silently without mutation
        return (report_id == 1 || report_id == 2) && (bufsize <= 64);
    } else if (instance == 3) { // MI_03 Keyboard LED Output Report (1 byte)
        // Acknowledge keyboard LED indicator status set without stalling endpoint
        (void)report_id;
        return bufsize <= 1;
    }
    return false;
}
