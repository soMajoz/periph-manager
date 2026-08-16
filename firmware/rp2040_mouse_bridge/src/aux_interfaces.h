#ifndef AUX_INTERFACES_H
#define AUX_INTERFACES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "usb_descriptors.h"

bool bridge_queue_keyboard_report(const uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD]);
bool bridge_take_keyboard_report(uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD]);
void bridge_flush_keyboard_reports(void);

#endif // AUX_INTERFACES_H
