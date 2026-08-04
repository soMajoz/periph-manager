#ifndef TINYUSB_API_CHECK_H
#define TINYUSB_API_CHECK_H

#include "tusb.h"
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

#define TINYUSB_SIG_OK(symbol, signature) \
    _Static_assert(_Generic(&(symbol), signature: 1, default: 0), \
                   "TinyUSB callback signature mismatch: " #symbol)

TINYUSB_SIG_OK(tud_umount_cb, tud_umount_cb_sig);
TINYUSB_SIG_OK(tud_suspend_cb, tud_suspend_cb_sig);
TINYUSB_SIG_OK(tud_hid_set_report_cb, tud_hid_set_report_cb_sig);
TINYUSB_SIG_OK(tud_hid_set_protocol_cb, tud_hid_set_protocol_cb_sig);
TINYUSB_SIG_OK(tud_hid_set_idle_cb, tud_hid_set_idle_cb_sig);

#undef TINYUSB_SIG_OK

#endif // TINYUSB_API_CHECK_H
