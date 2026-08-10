#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Canonical controller-side label for one USB HID Keyboard/Keypad usage.
// The returned pointer has static lifetime. Unsupported/error usages return
// NULL and are never offered to a binding client.
const char *pm_hid_keyboard_usage_label(uint8_t usage);

#ifdef __cplusplus
}
#endif
