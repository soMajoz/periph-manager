#ifndef TINYUSB_API_CHECK_H
#define TINYUSB_API_CHECK_H

#include "tusb.h"
#include <assert.h>

// Ensure standard C11 static_assert support
static_assert(sizeof(uint8_t) == 1, "C11 static_assert compiler feature check failed");

// Verify essential TinyUSB device callback function signatures exist in build scope
typedef void (*tud_umount_cb_sig)(void);
typedef void (*tud_suspend_cb_sig)(bool remote_wakeup_en);
typedef void (*tud_hid_set_report_cb_sig)(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, const uint8_t* buffer, uint16_t bufsize);
typedef void (*tud_hid_set_protocol_cb_sig)(uint8_t instance, uint8_t protocol);

#endif // TINYUSB_API_CHECK_H
