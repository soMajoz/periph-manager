#include <string.h>

#include "tusb.h"
#include "usb_descriptors.h"
#include "serial_generator.h"

#define USB_VID 0x046D
#define USB_PID 0xC08B

static const tusb_desc_device_t device_descriptor = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0,
    .bDeviceProtocol = 0,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x2703,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

const uint8_t hid_report_desc_mi00[73] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x10,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x10, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0x09, 0x38, 0x15, 0x81,
    0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0x05, 0x0C, 0x0A, 0x38, 0x02, 0x15, 0x81, 0x25,
    0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xC0, 0xC0,
};

const uint8_t hid_report_desc_mi01[187] = {
    // Collection 0001:0006 (Generic Desktop / Keyboard, Report ID 1, 46 bytes)
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x75, 0x08, 0x95, 0x01, 0x81, 0x03, 0x19, 0x00,
    0x29, 0xA4, 0x15, 0x00, 0x26, 0xA4, 0x00, 0x75, 0x08, 0x95, 0x06, 0x81, 0x00, 0xC0,
    // Collection 0001:0080 (Generic Desktop / System Control, Report ID 4, 31 bytes)
    0x05, 0x01, 0x09, 0x80, 0xA1, 0x01, 0x85, 0x04, 0x09, 0x82, 0x09, 0x81, 0x09, 0x83, 0x15, 0x01,
    0x25, 0x03, 0x75, 0x02, 0x95, 0x01, 0x81, 0x60, 0x75, 0x06, 0x95, 0x01, 0x81, 0x03, 0xC0,
    // Collection 000C:0001 (Consumer / Consumer Control, Report ID 3, 25 bytes)
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, 0x19, 0x01, 0x2A, 0x8C, 0x02, 0x15, 0x01, 0x26,
    0x8C, 0x02, 0x75, 0x10, 0x95, 0x02, 0x81, 0x00, 0xC0,
    // Collection FF00:0001 (Vendor Defined Page 1 / Usage 1, Report ID 16, 36 bytes)
    0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x10, 0x09, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x06, 0x81, 0x00, 0x09, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95,
    0x06, 0x91, 0x00, 0xC0,
    // Collection FF00:0002 (Vendor Defined Page 1 / Usage 2, Report ID 17, 36 bytes)
    0x06, 0x00, 0xFF, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x11, 0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x13, 0x81, 0x00, 0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95,
    0x13, 0x91, 0x00,
    // Windows hidapi's control-output fallback uses the feature-report
    // buffer size internally. Keep a same-sized feature report so the
    // fallback can issue SET_REPORT for the long private channel.
    0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x13, 0xB1, 0x00,
    0xC0,
};

// MI_02: standard boot keyboard.  The bridge keeps this interface present
// for composite compatibility; its first-release report source is idle.
const uint8_t hid_report_desc_mi02[63] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x75, 0x08,
    0x95, 0x01, 0x81, 0x01, 0x75, 0x01, 0x95, 0x05, 0x05, 0x08, 0x19, 0x01,
    0x29, 0x05, 0x91, 0x02, 0x75, 0x03, 0x95, 0x01, 0x91, 0x01, 0x75, 0x08,
    0x95, 0x06, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
    0x81, 0x00, 0xC0,
};

// MI_03: generic gamepad with 16 buttons and four signed 16-bit axes.
const uint8_t hid_report_desc_mi03[57] = {
    0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x10,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x10, 0x81, 0x02, 0x05, 0x01,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x04, 0x09, 0x30,
    0x09, 0x31, 0x09, 0x33, 0x09, 0x34, 0x81, 0x02, 0xC0,
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + \
                          TUD_HID_DESC_LEN + \
                          TUD_HID_INOUT_DESC_LEN + \
                          TUD_HID_DESC_LEN + \
                          TUD_HID_DESC_LEN)

static const uint8_t configuration_descriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0x04, CONFIG_TOTAL_LEN,
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 300),

    // MI_00 (Interface 0): HID Mouse (Boot protocol, EP 1 IN: 8 bytes, 1 ms interval)
    TUD_HID_DESCRIPTOR(ITF_NUM_MOUSE, 0, HID_ITF_PROTOCOL_MOUSE,
                       sizeof(hid_report_desc_mi00), EPNUM_MOUSE,
                       CFG_TUD_HID_EP_BUFSIZE_MOUSE, 1),

    // MI_01 (Interface 1): Vendor / Auxiliary, isolated Interrupt OUT + IN.
    // HIDAPI's WriteFile path requires a real interrupt OUT endpoint; an
    // output item in the report descriptor alone is not sufficient on Windows.
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_VENDOR, 0, HID_ITF_PROTOCOL_NONE,
                             sizeof(hid_report_desc_mi01), EPNUM_VENDOR_OUT,
                             EPNUM_VENDOR_IN, CFG_TUD_HID_EP_BUFSIZE_VENDOR, 1),

    // MI_02: Boot keyboard kept idle until keyboard routing is enabled.
    TUD_HID_DESCRIPTOR(ITF_NUM_KEYBOARD, 0, HID_ITF_PROTOCOL_KEYBOARD,
                       sizeof(hid_report_desc_mi02), EPNUM_KEYBOARD,
                       CFG_TUD_HID_EP_BUFSIZE_KEYBOARD, 1),

    // MI_03: Generic gamepad/joystick output interface.
    TUD_HID_DESCRIPTOR(ITF_NUM_GAMEPAD, 0, HID_ITF_PROTOCOL_NONE,
                       sizeof(hid_report_desc_mi03), EPNUM_GAMEPAD,
                       CFG_TUD_HID_EP_BUFSIZE_GAMEPAD, 1),
};

const uint8_t *tud_descriptor_device_cb(void)
{
    return (const uint8_t *)&device_descriptor;
}

const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance)
{
    switch (instance) {
    case ITF_NUM_MOUSE:
        return hid_report_desc_mi00;
    case ITF_NUM_VENDOR:
        return hid_report_desc_mi01;
    case ITF_NUM_KEYBOARD:
        return hid_report_desc_mi02;
    case ITF_NUM_GAMEPAD:
        return hid_report_desc_mi03;
    default:
        return NULL;
    }
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return configuration_descriptor;
}

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
};

static const char *const string_descriptors[] = {
    (const char[]){0x09, 0x04},
    "Logitech",
    "G502 HERO Gaming Mouse",
    NULL,
};

static uint16_t string_descriptor[64];

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    size_t length = 0;
    if (index == STRID_LANGID) {
        memcpy(&string_descriptor[1], string_descriptors[0], 2);
        length = 1;
    } else if (index == STRID_SERIAL) {
        char serial[33] = {};
        generate_corsair_serial(serial, sizeof(serial));
        length = strlen(serial);
        for (size_t i = 0; i < length; ++i) {
            string_descriptor[1 + i] = serial[i];
        }
    } else {
        if (index >= sizeof(string_descriptors) / sizeof(string_descriptors[0])) {
            index = STRID_PRODUCT;
        }
        const char *text = string_descriptors[index];
        if (text == NULL) {
            return NULL;
        }
        length = strlen(text);
        if (length > 63) {
            length = 63;
        }
        for (size_t i = 0; i < length; ++i) {
            string_descriptor[1 + i] = text[i];
        }
    }
    string_descriptor[0] = (TUSB_DESC_STRING << 8) | (2 * length + 2);
    return string_descriptor;
}
