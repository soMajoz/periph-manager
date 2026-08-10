#include "ble_pairing_state.h"

#include <assert.h>
#include <stdint.h>

static void unowned_two_second_hold_opens_for_sixty_seconds(void) {
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, false, 1000u);

    assert(pm_ble_pairing_poll(&state, true, false, 1000u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 2999u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 3000u) == PM_BLE_PAIRING_OPEN_WINDOW);
    assert(pm_ble_pairing_window_open(&state, 62999u));
    assert(!pm_ble_pairing_window_open(&state, 63000u));
}

static void owned_five_second_hold_resets_only_owner(void) {
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, true, 0u);

    assert(pm_ble_pairing_poll(&state, true, true, 0u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, true, 2000u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, true, 4999u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, true, 5000u) ==
           PM_BLE_PAIRING_RESET_OWNER_AND_OPEN);
    assert(pm_ble_pairing_window_open(&state, 64999u));
    assert(!pm_ble_pairing_window_open(&state, 65000u));
}

static void release_requires_a_new_full_hold(void) {
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, false, 0u);

    assert(pm_ble_pairing_poll(&state, true, false, 100u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, false, false, 1900u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 2000u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 3999u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 4000u) == PM_BLE_PAIRING_OPEN_WINDOW);
}

static void action_does_not_repeat_while_button_remains_held(void) {
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, true, 0u);

    assert(pm_ble_pairing_poll(&state, true, true, 0u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, true, 5000u) ==
           PM_BLE_PAIRING_RESET_OWNER_AND_OPEN);
    assert(pm_ble_pairing_poll(&state, true, false, 6000u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 12000u) == PM_BLE_PAIRING_NONE);
}

static void owner_creation_closes_the_pairing_window(void) {
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, false, 0u);

    assert(pm_ble_pairing_poll(&state, true, false, 0u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, 2000u) == PM_BLE_PAIRING_OPEN_WINDOW);
    assert(pm_ble_pairing_window_open(&state, 2500u));
    assert(pm_ble_pairing_poll(&state, true, true, 2500u) == PM_BLE_PAIRING_NONE);
    assert(!pm_ble_pairing_window_open(&state, 2500u));
    assert(pm_ble_pairing_poll(&state, true, true, 5000u) == PM_BLE_PAIRING_NONE);
}

static void unsigned_elapsed_time_survives_uint32_wrap(void) {
    const uint32_t pressed_at = UINT32_MAX - 1000u;
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, false, pressed_at);

    assert(pm_ble_pairing_poll(&state, true, false, pressed_at) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, pressed_at + 1999u) ==
           PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&state, true, false, pressed_at + 2000u) ==
           PM_BLE_PAIRING_OPEN_WINDOW);
    assert(pm_ble_pairing_window_open(&state, pressed_at + 61999u));
    assert(!pm_ble_pairing_window_open(&state, pressed_at + 62000u));
}

static void authorized_owner_reset_can_open_a_fresh_window(void) {
    pm_ble_pairing_state_t state;
    pm_ble_pairing_init(&state, true, 7000u);

    pm_ble_pairing_open_window(&state, 9000u);

    assert(pm_ble_pairing_window_open(&state, 68999u));
    assert(!pm_ble_pairing_window_open(&state, 69000u));
}

int main(void) {
    unowned_two_second_hold_opens_for_sixty_seconds();
    owned_five_second_hold_resets_only_owner();
    release_requires_a_new_full_hold();
    action_does_not_repeat_while_button_remains_held();
    owner_creation_closes_the_pairing_window();
    unsigned_elapsed_time_survives_uint32_wrap();
    authorized_owner_reset_can_open_a_fresh_window();
    return 0;
}
