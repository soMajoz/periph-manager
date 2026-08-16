#include "xinput_descriptors.h"

#include "usb_descriptors.h"

// The first three interfaces are the captured G502-compatible mouse/private
// channel/boot keyboard descriptors. The remaining four interfaces are the
// Xbox 360 wired-controller descriptor block from the audited MIT GP2040-CE
// reference, with interface and endpoint numbers reserved by this composite.
const uint8_t configuration_descriptor_full[] = {
    // Configuration: 6 interfaces, remote wakeup, 300 mA.
    0x09, 0x02, 0xD3, 0x00, 0x06, 0x01, 0x04, 0xA0, 0x96,

    // MI_00: HID boot mouse, EP 0x81 IN, 8 bytes, 1 ms.
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x49, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01,

    // MI_01: HID boot keyboard, EP 0x82 IN, 8 bytes, 1 ms.
    0x09, 0x04, 0x01, 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3F, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x01,

    // Windows must expose MI_02..MI_05 as one XInput function. Without this
    // IAD usbccgp creates three extra unclaimed child devices for MI_03..MI_05.
    0x08, 0x0B, 0x02, 0x04, 0xFF, 0x5D, 0x01, 0x00,

    // MI_02: Xbox 360 control interface (FF/5D/01).
    0x09, 0x04, 0x02, 0x00, 0x02, 0xFF, 0x5D, 0x01, 0x00,
    0x11, 0x21, 0x00, 0x01, 0x01, 0x25, 0x84, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x13, 0x04, 0x08, 0x00, 0x00,
    0x07, 0x05, 0x04, 0x03, 0x20, 0x00, 0x08,
    0x07, 0x05, 0x84, 0x03, 0x20, 0x00, 0x01,

    // MI_03: Xbox 360 audio interface (FF/5D/03).
    0x09, 0x04, 0x03, 0x00, 0x04, 0xFF, 0x5D, 0x03, 0x00,
    0x1B, 0x21, 0x00, 0x01, 0x01, 0x01, 0x85, 0x40,
    0x01, 0x05, 0x20, 0x16, 0x86, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x16, 0x06, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
    0x07, 0x05, 0x05, 0x03, 0x20, 0x00, 0x04,
    0x07, 0x05, 0x85, 0x03, 0x20, 0x00, 0x02,
    0x07, 0x05, 0x06, 0x03, 0x20, 0x00, 0x10,
    0x07, 0x05, 0x86, 0x03, 0x20, 0x00, 0x40,

    // MI_04: Xbox 360 plug-in module interface (FF/5D/02).
    0x09, 0x04, 0x04, 0x00, 0x01, 0xFF, 0x5D, 0x02, 0x00,
    0x09, 0x21, 0x00, 0x01, 0x01, 0x22, 0x87, 0x03, 0x00,
    0x07, 0x05, 0x87, 0x03, 0x20, 0x00, 0x10,

    // MI_05: Xbox Security Method 3 interface (FF/FD/13).
    0x09, 0x04, 0x05, 0x00, 0x00, 0xFF, 0xFD, 0x13, 0x00,
    0x06, 0x41, 0x00, 0x01, 0x01, 0x03,
};

_Static_assert(sizeof(configuration_descriptor_full) ==
                   PM_USB_CONFIGURATION_DESCRIPTOR_FULL_LENGTH,
               "composite configuration descriptor length mismatch");

// Same stable mouse, private PM1 and keyboard interfaces without the XInput
// IAD/function. Switching to this descriptor makes Windows remove the Xbox
// child device as if the controller cable had been unplugged.
const uint8_t configuration_descriptor_hid_only[] = {
    // Configuration: 2 HID interfaces, remote wakeup, 300 mA.
    0x09, 0x02, 0x3B, 0x00, 0x02, 0x01, 0x04, 0xA0, 0x96,

    // MI_00: HID boot mouse, EP 0x81 IN, 8 bytes, 1 ms.
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x49, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01,

    // MI_01: HID boot keyboard, EP 0x82 IN, 8 bytes, 1 ms.
    0x09, 0x04, 0x01, 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3F, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x01,
};

_Static_assert(sizeof(configuration_descriptor_hid_only) ==
                   PM_USB_CONFIGURATION_DESCRIPTOR_HID_ONLY_LENGTH,
               "HID-only configuration descriptor length mismatch");

// Microsoft OS 1.0 Extended Compatible ID descriptor. Windows associates
// only MI_02 with the in-box XUSB stack; the Logitech-compatible HID
// interfaces keep their existing drivers and identity.
const uint8_t pm_ms_os_10_compat_id_descriptor[] = {
    0x28, 0x00, 0x00, 0x00, // dwLength = 40
    0x00, 0x01,             // bcdVersion = 1.00
    0x04, 0x00,             // wIndex = Extended Compat ID
    0x01,                   // bCount
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x02, // bFirstInterfaceNumber = MI_02
    0x01, // reserved
    0x58, 0x55, 0x53, 0x42, 0x31, 0x30, 0x00, 0x00, // XUSB10
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // sub-compatible ID
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

_Static_assert(sizeof(pm_ms_os_10_compat_id_descriptor) ==
                   PM_MS_OS_10_COMPAT_ID_DESCRIPTOR_LENGTH,
               "MS OS compatible-ID descriptor length mismatch");

static const uint16_t ms_os_10_string_descriptor[] = {
    (uint16_t)((TUSB_DESC_STRING << 8) | 18),
    'M', 'S', 'F', 'T', '1', '0', '0', PM_MS_OS_10_VENDOR_CODE,
};

static bool ms_os_request_active;
static bool xinput_enabled = true;

const uint8_t *pm_usb_configuration_descriptor(void)
{
    return xinput_enabled ? configuration_descriptor_full
                          : configuration_descriptor_hid_only;
}

bool pm_usb_xinput_enabled(void)
{
    return xinput_enabled;
}

void pm_usb_set_xinput_enabled(bool enabled)
{
    xinput_enabled = enabled;
    if (!enabled) ms_os_request_active = false;
}

const uint16_t *pm_ms_os_10_string_descriptor(void)
{
    return ms_os_10_string_descriptor;
}

bool pm_ms_os_10_vendor_control_xfer(uint8_t rhport, uint8_t stage,
                                     const tusb_control_request_t *request)
{
    if (!xinput_enabled) {
        ms_os_request_active = false;
        return false;
    }
    if (stage == CONTROL_STAGE_SETUP) {
        ms_os_request_active = false;
        if (request == NULL ||
            request->bmRequestType_bit.direction != TUSB_DIR_IN ||
            request->bmRequestType_bit.type != TUSB_REQ_TYPE_VENDOR ||
            request->bmRequestType_bit.recipient != TUSB_REQ_RCPT_DEVICE ||
            request->bRequest != PM_MS_OS_10_VENDOR_CODE ||
            request->wIndex != 0x0004) {
            return false;
        }
        ms_os_request_active = true;
        return tud_control_xfer(
            rhport, request,
            (void *)(uintptr_t)pm_ms_os_10_compat_id_descriptor,
            sizeof(pm_ms_os_10_compat_id_descriptor));
    }

    if (!ms_os_request_active) {
        return false;
    }
    if (stage == CONTROL_STAGE_ACK) {
        ms_os_request_active = false;
    }
    return true;
}
