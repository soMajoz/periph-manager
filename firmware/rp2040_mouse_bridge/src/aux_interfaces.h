#ifndef AUX_INTERFACES_H
#define AUX_INTERFACES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ring_buffer.h"
#include "usb_descriptors.h"

uint16_t handle_aux_get_report(uint8_t instance, uint8_t report_id, uint8_t *buffer, uint16_t reqlen, pm1_ring_buffer_t *tx_ring);
bool handle_aux_set_report(uint8_t instance, uint8_t report_id, const uint8_t *buffer, uint16_t bufsize, pm1_ring_buffer_t *rx_ring);

bool bridge_queue_keyboard_report(const uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD]);
bool bridge_take_keyboard_report(uint8_t report[CFG_TUD_HID_EP_BUFSIZE_KEYBOARD]);
void bridge_flush_keyboard_reports(void);
bool bridge_queue_gamepad_report(const uint8_t report[CFG_TUD_HID_EP_BUFSIZE_GAMEPAD]);
bool bridge_take_gamepad_report(uint8_t report[CFG_TUD_HID_EP_BUFSIZE_GAMEPAD]);

#endif // AUX_INTERFACES_H
