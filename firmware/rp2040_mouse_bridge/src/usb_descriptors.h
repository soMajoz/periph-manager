#ifndef USB_DESCRIPTORS_H
#define USB_DESCRIPTORS_H

#include <stdint.h>

enum {
    ITF_NUM_MOUSE = 0,
    ITF_NUM_VENDOR = 1,
    ITF_NUM_KEYBOARD = 2,
    ITF_NUM_GAMEPAD = 3,
    ITF_NUM_TOTAL = 4
};

#define EPNUM_MOUSE   0x81
#define EPNUM_VENDOR_OUT 0x02
#define EPNUM_VENDOR_IN  0x82
#define EPNUM_KEYBOARD 0x83
#define EPNUM_GAMEPAD 0x84

#define CFG_TUD_HID_EP_BUFSIZE_MOUSE   8
#define CFG_TUD_HID_EP_BUFSIZE_VENDOR  20
#define CFG_TUD_HID_EP_BUFSIZE_KEYBOARD 8
#define CFG_TUD_HID_EP_BUFSIZE_GAMEPAD  10

extern const uint8_t hid_report_desc_mi00[73];
extern const uint8_t hid_report_desc_mi01[187];
extern const uint8_t hid_report_desc_mi02[63];
extern const uint8_t hid_report_desc_mi03[57];

#endif // USB_DESCRIPTORS_H
