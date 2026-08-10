#include "hid_lifecycle_state.h"

#include <assert.h>
#include <stdint.h>

static void test_mouse_and_keyboard_are_independent_in_both_orders(void)
{
    hid_lifecycle_slots_t slots;
    hid_lifecycle_init(&slots);

    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_is_open(&slots, HID_LIFECYCLE_MOUSE));
    assert(hid_lifecycle_is_open(&slots, HID_LIFECYCLE_KEYBOARD));

    hid_lifecycle_init(&slots);
    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_is_open(&slots, HID_LIFECYCLE_MOUSE));
    assert(hid_lifecycle_is_open(&slots, HID_LIFECYCLE_KEYBOARD));
}

static void test_duplicate_or_unknown_handles_cannot_replace_a_slot(void)
{
    hid_lifecycle_slots_t slots;
    hid_lifecycle_init(&slots);

    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(!hid_lifecycle_reserve(&slots, HID_LIFECYCLE_MOUSE, 0x12U));
    assert(!hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_MOUSE, 0x12U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(!hid_lifecycle_mark_closing(&slots, HID_LIFECYCLE_MOUSE, 0x12U));
    assert(hid_lifecycle_handle(&slots, HID_LIFECYCLE_MOUSE) == 0x11U);
}

static void test_open_failure_of_one_role_does_not_touch_the_other(void)
{
    hid_lifecycle_slots_t slots;
    hid_lifecycle_init(&slots);

    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_release_open_failure(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));

    assert(hid_lifecycle_is_open(&slots, HID_LIFECYCLE_MOUSE));
    assert(hid_lifecycle_state(&slots, HID_LIFECYCLE_KEYBOARD) == HID_LIFECYCLE_IDLE);
}

static void test_disconnect_is_idempotent_and_role_local(void)
{
    hid_lifecycle_slots_t slots;
    hid_lifecycle_init(&slots);

    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));

    assert(hid_lifecycle_mark_closing(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_mark_closing(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_finalize_close(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(!hid_lifecycle_finalize_close(&slots, HID_LIFECYCLE_MOUSE, 0x11U));
    assert(hid_lifecycle_state(&slots, HID_LIFECYCLE_MOUSE) == HID_LIFECYCLE_IDLE);
    assert(hid_lifecycle_is_open(&slots, HID_LIFECYCLE_KEYBOARD));
}

static void test_disconnect_during_open_cannot_be_overwritten(void)
{
    hid_lifecycle_slots_t slots;
    hid_lifecycle_init(&slots);

    assert(hid_lifecycle_reserve(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_mark_closing(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(!hid_lifecycle_publish_open(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
    assert(hid_lifecycle_finalize_close(&slots, HID_LIFECYCLE_KEYBOARD, 0x22U));
}

int main(void)
{
    test_mouse_and_keyboard_are_independent_in_both_orders();
    test_duplicate_or_unknown_handles_cannot_replace_a_slot();
    test_open_failure_of_one_role_does_not_touch_the_other();
    test_disconnect_is_idempotent_and_role_local();
    test_disconnect_during_open_cannot_be_overwritten();
    return 0;
}
