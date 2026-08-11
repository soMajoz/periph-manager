#ifndef TINYUSB_API_CHECK_H
#define TINYUSB_API_CHECK_H

#include "tusb.h"
#include "device/usbd_pvt.h"
#include <stdbool.h>
#include <stdint.h>

// Ensure standard C11 static_assert support
_Static_assert(sizeof(uint8_t) == 1, "C11 static_assert compiler feature check failed");

// Verify the actual TinyUSB device callback declarations, rather than merely
// spelling compatible typedefs.  GET_PROTOCOL has no application callback in
// TinyUSB; the stack owns that state and exposes tud_hid_n_get_protocol().
typedef void (*tud_umount_cb_sig)(void);
typedef void (*tud_suspend_cb_sig)(bool remote_wakeup_en);
typedef void (*tud_hid_set_report_cb_sig)(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, const uint8_t* buffer, uint16_t bufsize);
typedef void (*tud_hid_set_protocol_cb_sig)(uint8_t instance, uint8_t protocol);
typedef bool (*tud_hid_set_idle_cb_sig)(uint8_t instance, uint8_t idle_rate);
typedef bool (*tud_vendor_control_xfer_cb_sig)(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request);
typedef usbd_class_driver_t const *(*usbd_app_driver_get_cb_sig)(uint8_t *driver_count);

#define TINYUSB_SIG_OK(symbol, signature) \
    _Static_assert(_Generic(&(symbol), signature: 1, default: 0), \
                   "TinyUSB callback signature mismatch: " #symbol)

TINYUSB_SIG_OK(tud_umount_cb, tud_umount_cb_sig);
TINYUSB_SIG_OK(tud_suspend_cb, tud_suspend_cb_sig);
TINYUSB_SIG_OK(tud_hid_set_report_cb, tud_hid_set_report_cb_sig);
TINYUSB_SIG_OK(tud_hid_set_protocol_cb, tud_hid_set_protocol_cb_sig);
TINYUSB_SIG_OK(tud_hid_set_idle_cb, tud_hid_set_idle_cb_sig);
TINYUSB_SIG_OK(tud_vendor_control_xfer_cb, tud_vendor_control_xfer_cb_sig);
TINYUSB_SIG_OK(usbd_app_driver_get_cb, usbd_app_driver_get_cb_sig);

#undef TINYUSB_SIG_OK

#endif // TINYUSB_API_CHECK_H
