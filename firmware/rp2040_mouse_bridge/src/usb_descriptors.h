#ifndef USB_DESCRIPTORS_H
#define USB_DESCRIPTORS_H

#include <stdint.h>

enum {
    ITF_NUM_MOUSE = 0,
    ITF_NUM_VENDOR = 1,
    ITF_NUM_KEYBOARD = 2,
    ITF_NUM_XINPUT_CONTROL = 3,
    ITF_NUM_XINPUT_AUDIO = 4,
    ITF_NUM_XINPUT_PLUGIN = 5,
    ITF_NUM_XINPUT_SECURITY = 6,
    ITF_NUM_TOTAL = 7
};

#define EPNUM_MOUSE   0x81
#define EPNUM_VENDOR_OUT 0x02
#define EPNUM_VENDOR_IN  0x82
#define EPNUM_KEYBOARD 0x83
#define EPNUM_XINPUT_OUT 0x04
#define EPNUM_XINPUT_IN 0x84
#define EPNUM_XINPUT_AUDIO_OUT 0x05
#define EPNUM_XINPUT_AUDIO_IN 0x85
#define EPNUM_XINPUT_AUX_OUT 0x06
#define EPNUM_XINPUT_AUX_IN 0x86
#define EPNUM_XINPUT_PLUGIN_IN 0x87

#define CFG_TUD_HID_EP_BUFSIZE_MOUSE   8
#define CFG_TUD_HID_EP_BUFSIZE_VENDOR  20
#define CFG_TUD_HID_EP_BUFSIZE_KEYBOARD 8
// Transitional storage width for the legacy optional gamepad queue. It is
// not a USB endpoint size; Task 3 removes this queue after the Windows gate.
#define CFG_TUD_HID_EP_BUFSIZE_GAMEPAD 11

extern const uint8_t hid_report_desc_mi00[73];
extern const uint8_t hid_report_desc_mi01[187];
extern const uint8_t hid_report_desc_mi02[63];

#endif // USB_DESCRIPTORS_H
