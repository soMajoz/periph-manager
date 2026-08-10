#include "hid_lifecycle_state.h"

#include <string.h>

static bool valid_role(hid_lifecycle_role_t role)
{
    return role >= HID_LIFECYCLE_MOUSE && role < HID_LIFECYCLE_ROLE_COUNT;
}

static hid_lifecycle_slot_t *mutable_slot(hid_lifecycle_slots_t *slots,
                                          hid_lifecycle_role_t role)
{
    if (slots == NULL || !valid_role(role)) {
        return NULL;
    }
    return &slots->slots[role];
}

static const hid_lifecycle_slot_t *const_slot(const hid_lifecycle_slots_t *slots,
                                              hid_lifecycle_role_t role)
{
    if (slots == NULL || !valid_role(role)) {
        return NULL;
    }
    return &slots->slots[role];
}

void hid_lifecycle_init(hid_lifecycle_slots_t *slots)
{
    if (slots != NULL) {
        memset(slots, 0, sizeof(*slots));
    }
}

bool hid_lifecycle_reserve(hid_lifecycle_slots_t *slots,
                           hid_lifecycle_role_t role,
                           uintptr_t handle)
{
    hid_lifecycle_slot_t *slot = mutable_slot(slots, role);
    if (slot == NULL || handle == 0U || slot->state != HID_LIFECYCLE_IDLE) {
        return false;
    }
    slot->handle = handle;
    slot->state = HID_LIFECYCLE_OPENING;
    return true;
}

bool hid_lifecycle_publish_open(hid_lifecycle_slots_t *slots,
                                hid_lifecycle_role_t role,
                                uintptr_t handle)
{
    hid_lifecycle_slot_t *slot = mutable_slot(slots, role);
    if (slot == NULL || slot->handle != handle || slot->state != HID_LIFECYCLE_OPENING) {
        return false;
    }
    slot->state = HID_LIFECYCLE_OPEN;
    return true;
}

bool hid_lifecycle_release_open_failure(hid_lifecycle_slots_t *slots,
                                        hid_lifecycle_role_t role,
                                        uintptr_t handle)
{
    hid_lifecycle_slot_t *slot = mutable_slot(slots, role);
    if (slot == NULL || slot->handle != handle || slot->state != HID_LIFECYCLE_OPENING) {
        return false;
    }
    slot->handle = 0U;
    slot->state = HID_LIFECYCLE_IDLE;
    return true;
}

bool hid_lifecycle_mark_closing(hid_lifecycle_slots_t *slots,
                                hid_lifecycle_role_t role,
                                uintptr_t handle)
{
    hid_lifecycle_slot_t *slot = mutable_slot(slots, role);
    if (slot == NULL || slot->handle != handle || slot->state == HID_LIFECYCLE_IDLE) {
        return false;
    }
    slot->state = HID_LIFECYCLE_CLOSING;
    return true;
}

bool hid_lifecycle_finalize_close(hid_lifecycle_slots_t *slots,
                                  hid_lifecycle_role_t role,
                                  uintptr_t handle)
{
    hid_lifecycle_slot_t *slot = mutable_slot(slots, role);
    if (slot == NULL || slot->handle != handle || slot->state != HID_LIFECYCLE_CLOSING) {
        return false;
    }
    slot->handle = 0U;
    slot->state = HID_LIFECYCLE_IDLE;
    return true;
}

hid_lifecycle_state_t hid_lifecycle_state(const hid_lifecycle_slots_t *slots,
                                          hid_lifecycle_role_t role)
{
    const hid_lifecycle_slot_t *slot = const_slot(slots, role);
    return slot == NULL ? HID_LIFECYCLE_IDLE : slot->state;
}

uintptr_t hid_lifecycle_handle(const hid_lifecycle_slots_t *slots,
                               hid_lifecycle_role_t role)
{
    const hid_lifecycle_slot_t *slot = const_slot(slots, role);
    return slot == NULL ? 0U : slot->handle;
}

bool hid_lifecycle_is_open(const hid_lifecycle_slots_t *slots,
                           hid_lifecycle_role_t role)
{
    return hid_lifecycle_state(slots, role) == HID_LIFECYCLE_OPEN;
}
