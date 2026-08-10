#ifndef HID_LIFECYCLE_STATE_H
#define HID_LIFECYCLE_STATE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    HID_LIFECYCLE_MOUSE = 0,
    HID_LIFECYCLE_KEYBOARD = 1,
    HID_LIFECYCLE_KEYBOARD_AUX1 = 2,
    HID_LIFECYCLE_KEYBOARD_AUX2 = 3,
    HID_LIFECYCLE_KEYBOARD_AUX3 = 4,
    HID_LIFECYCLE_ROLE_COUNT = 5,
} hid_lifecycle_role_t;

typedef enum {
    HID_LIFECYCLE_IDLE = 0,
    HID_LIFECYCLE_OPENING,
    HID_LIFECYCLE_OPEN,
    HID_LIFECYCLE_CLOSING,
} hid_lifecycle_state_t;

typedef struct {
    uintptr_t handle;
    hid_lifecycle_state_t state;
} hid_lifecycle_slot_t;

typedef struct {
    hid_lifecycle_slot_t slots[HID_LIFECYCLE_ROLE_COUNT];
} hid_lifecycle_slots_t;

#ifdef __cplusplus
extern "C" {
#endif

void hid_lifecycle_init(hid_lifecycle_slots_t *slots);
bool hid_lifecycle_reserve(hid_lifecycle_slots_t *slots,
                           hid_lifecycle_role_t role,
                           uintptr_t handle);
bool hid_lifecycle_publish_open(hid_lifecycle_slots_t *slots,
                                hid_lifecycle_role_t role,
                                uintptr_t handle);
bool hid_lifecycle_release_open_failure(hid_lifecycle_slots_t *slots,
                                        hid_lifecycle_role_t role,
                                        uintptr_t handle);
bool hid_lifecycle_mark_closing(hid_lifecycle_slots_t *slots,
                                hid_lifecycle_role_t role,
                                uintptr_t handle);
bool hid_lifecycle_finalize_close(hid_lifecycle_slots_t *slots,
                                  hid_lifecycle_role_t role,
                                  uintptr_t handle);
hid_lifecycle_state_t hid_lifecycle_state(const hid_lifecycle_slots_t *slots,
                                          hid_lifecycle_role_t role);
uintptr_t hid_lifecycle_handle(const hid_lifecycle_slots_t *slots,
                               hid_lifecycle_role_t role);
bool hid_lifecycle_is_open(const hid_lifecycle_slots_t *slots,
                           hid_lifecycle_role_t role);

#ifdef __cplusplus
}
#endif

#endif
