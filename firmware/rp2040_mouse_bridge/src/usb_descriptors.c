#include <string.h>

#include "tusb.h"
#include "usb_descriptors.h"
#include "serial_generator.h"
#include "xinput_descriptors.h"

#define USB_VID 0x046D
#define USB_PID 0xC08B

const uint8_t device_descriptor[] = {
    0x12, 0x01,
    0x00, 0x02,
    0x00, 0x00, 0x00,
    0x40,
    0x6D, 0x04,
    0x8B, 0xC0,
    0x04, 0x27,
    0x01, 0x02, 0x03, 0x01,
};

_Static_assert(sizeof(device_descriptor) == sizeof(tusb_desc_device_t),
               "USB device descriptor length mismatch");

const uint8_t hid_report_desc_mi00[73] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x10,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x10, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0x09, 0x38, 0x15, 0x81,
    0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0x05, 0x0C, 0x0A, 0x38, 0x02, 0x15, 0x81, 0x25,
    0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xC0, 0xC0,
};

// MI_01: standard boot keyboard.  The bridge keeps this interface present
// for composite compatibility; its first-release report source is idle.
const uint8_t hid_report_desc_mi01[63] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x75, 0x08,
    0x95, 0x01, 0x81, 0x01, 0x75, 0x01, 0x95, 0x05, 0x05, 0x08, 0x19, 0x01,
    0x29, 0x05, 0x91, 0x02, 0x75, 0x03, 0x95, 0x01, 0x91, 0x01, 0x75, 0x08,
    0x95, 0x06, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
    0x81, 0x00, 0xC0,
};

const uint8_t *tud_descriptor_device_cb(void)
{
    return device_descriptor;
}

const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance)
{
    switch (instance) {
    case ITF_NUM_MOUSE:
        return hid_report_desc_mi00;
    case ITF_NUM_KEYBOARD:
        return hid_report_desc_mi01;
    default:
        return NULL;
    }
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return pm_usb_configuration_descriptor();
}

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                const tusb_control_request_t *request)
{
    return pm_ms_os_10_vendor_control_xfer(rhport, stage, request);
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
    if (index == PM_MS_OS_10_STRING_INDEX) {
        return pm_usb_xinput_enabled()
            ? pm_ms_os_10_string_descriptor() : NULL;
    }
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
