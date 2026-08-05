#ifndef USB_DESCRIPTORS_H
#define USB_DESCRIPTORS_H

#include <stdint.h>

enum {
    ITF_NUM_MOUSE = 0,
    ITF_NUM_VENDOR = 1,
    ITF_NUM_TOTAL = 2
};

#define EPNUM_MOUSE   0x81
#define EPNUM_VENDOR_OUT 0x02
#define EPNUM_VENDOR_IN  0x82

#define CFG_TUD_HID_EP_BUFSIZE_MOUSE   8
#define CFG_TUD_HID_EP_BUFSIZE_VENDOR  20

extern const uint8_t hid_report_desc_mi00[73];
extern const uint8_t hid_report_desc_mi01[174];

#endif // USB_DESCRIPTORS_H
