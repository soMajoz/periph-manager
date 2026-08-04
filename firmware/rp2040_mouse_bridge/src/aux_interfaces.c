#include "aux_interfaces.h"
#include "usb_descriptors.h"
#include <string.h>

uint16_t handle_aux_get_report(uint8_t instance, uint8_t report_id, uint8_t *buffer, uint16_t reqlen, pm1_ring_buffer_t *tx_ring)
{
    if (instance != ITF_NUM_VENDOR || buffer == NULL || reqlen == 0) {
        return 0;
    }
    uint8_t frame[PM1_FRAME_SIZE] = {0};
    if (tx_ring != NULL && ring_pop(tx_ring, frame)) {
        uint16_t len = (reqlen < PM1_FRAME_SIZE) ? reqlen : PM1_FRAME_SIZE;
        memcpy(buffer, frame, len);
        return len;
    }
    // Acknowledge valid report IDs on Interface 1 without stalling enumeration probes
    if (report_id == 0 || report_id == VENDOR_REPORT_ID_SHORT || report_id == VENDOR_REPORT_ID_LONG ||
        report_id == 1 || report_id == 3 || report_id == 4) {
        uint16_t len = (reqlen < PM1_FRAME_SIZE) ? reqlen : PM1_FRAME_SIZE;
        memset(buffer, 0, len);
        if (report_id != 0 && len > 0) {
            buffer[0] = report_id;
        }
        return len;
    }
    return 0;
}

bool handle_aux_set_report(uint8_t instance, uint8_t report_id, const uint8_t *buffer, uint16_t bufsize, pm1_ring_buffer_t *rx_ring)
{
    if (instance != ITF_NUM_VENDOR || buffer == NULL || bufsize == 0 || bufsize > PM1_FRAME_SIZE || rx_ring == NULL) {
        return false;
    }
    if (report_id != 0 && report_id != VENDOR_REPORT_ID_SHORT && report_id != VENDOR_REPORT_ID_LONG) {
        return false;
    }
    return ring_push(rx_ring, buffer, bufsize);
}
