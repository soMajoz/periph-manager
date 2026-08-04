#ifndef USB_DESCRIPTORS_H
#define USB_DESCRIPTORS_H

#include <stdint.h>

enum {
    ITF_NUM_MOUSE = 0,
    ITF_NUM_VENDOR_CTRL,
    ITF_NUM_VENDOR_AUX,
    ITF_NUM_KEYBOARD,
    ITF_NUM_TOTAL
};

extern const uint8_t hid_report_desc_mi00[80];
extern const uint8_t hid_report_desc_mi01[34];
extern const uint8_t hid_report_desc_mi02[21];
extern const uint8_t hid_report_desc_mi03[59];

#endif // USB_DESCRIPTORS_H
