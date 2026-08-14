#ifndef XINPUT_DESCRIPTORS_H
#define XINPUT_DESCRIPTORS_H

#include <stdbool.h>
#include <stdint.h>

#include "tusb.h"

enum {
    PM_USB_CONFIGURATION_DESCRIPTOR_FULL_LENGTH = 243,
    PM_USB_CONFIGURATION_DESCRIPTOR_HID_ONLY_LENGTH = 91,
    PM_MS_OS_10_COMPAT_ID_DESCRIPTOR_LENGTH = 40,
    PM_MS_OS_10_STRING_INDEX = 0xEE,
    PM_MS_OS_10_VENDOR_CODE = 0x20,
};

extern const uint8_t configuration_descriptor_full[
    PM_USB_CONFIGURATION_DESCRIPTOR_FULL_LENGTH];
extern const uint8_t configuration_descriptor_hid_only[
    PM_USB_CONFIGURATION_DESCRIPTOR_HID_ONLY_LENGTH];
extern const uint8_t
    pm_ms_os_10_compat_id_descriptor[PM_MS_OS_10_COMPAT_ID_DESCRIPTOR_LENGTH];

const uint16_t *pm_ms_os_10_string_descriptor(void);
const uint8_t *pm_usb_configuration_descriptor(void);
bool pm_usb_xinput_enabled(void);
void pm_usb_set_xinput_enabled(bool enabled);
bool pm_ms_os_10_vendor_control_xfer(uint8_t rhport, uint8_t stage,
                                     const tusb_control_request_t *request);

#endif // XINPUT_DESCRIPTORS_H
