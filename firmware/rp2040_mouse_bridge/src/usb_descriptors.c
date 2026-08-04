#include <string.h>

#include "tusb.h"
#include "usb_descriptors.h"
#include "serial_generator.h"

#define USB_VID 0x1B1C
#define USB_PID 0x1B79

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
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

const uint8_t hid_report_desc_mi00[80] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x05, 0x81, 0x02, 0x75, 0x03, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02,
    0x81, 0x06, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0x06, 0x00,
    0xFF, 0x09, 0xF1, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x05, 0x81, 0x00, 0xC0, 0xC0,
};

const uint8_t hid_report_desc_mi01[34] = {
    0x06, 0x42, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08,
    0x95, 0x40, 0x81, 0x02, 0x09, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x91,
    0x02, 0xC0,
};

const uint8_t hid_report_desc_mi02[21] = {
    0x06, 0x42, 0xFF, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08,
    0x95, 0x40, 0x81, 0x02, 0xC0,
};

const uint8_t hid_report_desc_mi03[59] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x19, 0x00, 0x29, 0x97, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x98, 0x81, 0x02, 0x05, 0x08, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x03, 0x91, 0x02, 0x75, 0x05, 0x95, 0x01, 0x91, 0x03, 0xC0,
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + \
                          TUD_HID_DESC_LEN + \
                          TUD_HID_INOUT_DESC_LEN + \
                          TUD_HID_DESC_LEN + \
                          TUD_HID_DESC_LEN)

#define EPNUM_MI00_IN  0x81
#define EPNUM_MI01_OUT 0x02
#define EPNUM_MI01_IN  0x82
#define EPNUM_MI02_IN  0x83
#define EPNUM_MI03_IN  0x84

static const uint8_t configuration_descriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN,
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),

    // MI_00 (Interface 0): HID Mouse (Boot protocol, EP 1 IN: 8 bytes, 1 ms interval)
    TUD_HID_DESCRIPTOR(ITF_NUM_MOUSE, 0, HID_ITF_PROTOCOL_MOUSE,
                       sizeof(hid_report_desc_mi00), EPNUM_MI00_IN,
                       8, 1),

    // MI_01 (Interface 1): Vendor Control (No boot protocol, EP 2 OUT & IN: 64 bytes, 1 ms interval)
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_VENDOR_CTRL, 0, HID_ITF_PROTOCOL_NONE,
                             sizeof(hid_report_desc_mi01), EPNUM_MI01_OUT, EPNUM_MI01_IN,
                             64, 1),

    // MI_02 (Interface 2): Vendor Aux (No boot protocol, EP 3 IN: 64 bytes, 1 ms interval)
    TUD_HID_DESCRIPTOR(ITF_NUM_VENDOR_AUX, 0, HID_ITF_PROTOCOL_NONE,
                       sizeof(hid_report_desc_mi02), EPNUM_MI02_IN,
                       64, 1),

    // MI_03 (Interface 3): HID Keyboard / System Control (No boot protocol, EP 4 IN: 20 bytes, 1 ms interval)
    TUD_HID_DESCRIPTOR(ITF_NUM_KEYBOARD, 0, HID_ITF_PROTOCOL_NONE,
                       sizeof(hid_report_desc_mi03), EPNUM_MI03_IN,
                       20, 1),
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
    case ITF_NUM_VENDOR_CTRL:
        return hid_report_desc_mi01;
    case ITF_NUM_VENDOR_AUX:
        return hid_report_desc_mi02;
    case ITF_NUM_KEYBOARD:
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
    "Corsair",
    "CORSAIR SABRE RGB PRO Gaming Mouse",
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
            return NULL;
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
