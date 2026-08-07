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
        // TinyUSB passes the report ID separately. Keep the old full-frame
        // behavior only for a report-id-less legacy request.
        const uint16_t payload_bytes = report_id == VENDOR_REPORT_ID_LONG ? PM1_FRAME_SIZE - 1 :
                                       report_id == VENDOR_REPORT_ID_SHORT ? 6 : PM1_FRAME_SIZE;
        uint16_t len = (reqlen < payload_bytes) ? reqlen : payload_bytes;
        memcpy(buffer, report_id == 0 ? frame : &frame[1], len);
        return len;
    }
    // Acknowledge valid report IDs on Interface 1 without stalling enumeration probes
    if (report_id == 0 || report_id == VENDOR_REPORT_ID_SHORT || report_id == VENDOR_REPORT_ID_LONG ||
        report_id == 1 || report_id == 3 || report_id == 4) {
        const uint16_t payload_bytes = report_id == VENDOR_REPORT_ID_LONG ? PM1_FRAME_SIZE - 1 :
                                       report_id == VENDOR_REPORT_ID_SHORT ? 6 : PM1_FRAME_SIZE;
        uint16_t len = (reqlen < payload_bytes) ? reqlen : payload_bytes;
        memset(buffer, 0, len);
        return len;
    }
    return 0;
}

bool handle_aux_set_report(uint8_t instance, uint8_t report_id, const uint8_t *buffer, uint16_t bufsize, pm1_ring_buffer_t *rx_ring)
{
    if (instance != ITF_NUM_VENDOR || buffer == NULL || bufsize == 0 || bufsize > PM1_FRAME_SIZE || rx_ring == NULL) {
        return false;
    }

    // TinyUSB uses two different callback shapes here.  A control SET_REPORT
    // passes the report ID separately and strips it from the payload, while
    // an interrupt OUT transfer on Windows may arrive with report_id == 0
    // and either retain or omit the leading report-ID byte.  Normalize all
    // supported forms to the private 20-byte [report_id, payload...] frame
    // used by the rest of the bridge.
    uint8_t frame[PM1_FRAME_SIZE] = {0};

    if (buffer[0] == VENDOR_REPORT_ID_SHORT || buffer[0] == VENDOR_REPORT_ID_LONG) {
        memcpy(frame, buffer, bufsize);
        return ring_push(rx_ring, frame, PM1_FRAME_SIZE);
    }

    if (report_id == VENDOR_REPORT_ID_SHORT || report_id == VENDOR_REPORT_ID_LONG) {
        frame[0] = report_id;
        const uint16_t payload_size = bufsize < (PM1_FRAME_SIZE - 1) ? bufsize : (PM1_FRAME_SIZE - 1);
        memcpy(&frame[1], buffer, payload_size);
        return ring_push(rx_ring, frame, PM1_FRAME_SIZE);
    }

    // hidapi's Windows interrupt-OUT path can strip the report ID before
    // TinyUSB invokes this callback.  The bridge has only one long private
    // report on this endpoint, so restore that ID when the first byte is a
    // valid transport flags byte (0, START, END, or START|END).
    if (report_id == 0 && (buffer[0] == 0x00 || buffer[0] == 0x40 ||
                           buffer[0] == 0x80 || buffer[0] == 0xC0)) {
        frame[0] = VENDOR_REPORT_ID_LONG;
        const uint16_t payload_size = bufsize < (PM1_FRAME_SIZE - 1) ? bufsize : (PM1_FRAME_SIZE - 1);
        memcpy(&frame[1], buffer, payload_size);
        return ring_push(rx_ring, frame, PM1_FRAME_SIZE);
    }

    return false;
}
