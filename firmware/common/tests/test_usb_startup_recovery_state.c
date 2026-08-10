#include "usb_startup_recovery_state.h"

#include <assert.h>

static void ready_targets_finish_without_a_reset(void)
{
    usb_startup_recovery_state_t state;
    usb_startup_recovery_init(&state, 100, 3000);

    assert(usb_startup_recovery_poll(&state, 200, true, false, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
    assert(usb_startup_recovery_complete(&state));
    assert(usb_startup_recovery_attempts(&state) == 0);
}

static void timeout_recycles_only_after_teardown_and_off_time(void)
{
    usb_startup_recovery_state_t state;
    usb_startup_recovery_init(&state, 100, 3000);

    assert(usb_startup_recovery_poll(&state, 3099, false, true, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
    assert(usb_startup_recovery_poll(&state, 3100, false, true, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_POWER_OFF);
    usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_OFF,
                                       true, 3100, 3000, 500);
    assert(usb_startup_recovery_attempts(&state) == 1);

    // A stale or late OPEN notification must never complete recovery while
    // the root port is still off.
    assert(usb_startup_recovery_poll(&state, 3200, true, false, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
    assert(!usb_startup_recovery_complete(&state));
    assert(usb_startup_recovery_poll(&state, 3600, false, false, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
    assert(usb_startup_recovery_poll(&state, 3599, false, true, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
    assert(usb_startup_recovery_poll(&state, 3600, false, true, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_POWER_ON);
    usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_ON,
                                       true, 3600, 3000, 500);

    assert(!usb_startup_recovery_complete(&state));
    assert(usb_startup_recovery_poll(&state, 6599, false, true, 3000, 500, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
}

static void retry_budget_is_bounded(void)
{
    usb_startup_recovery_state_t state;
    usb_startup_recovery_init(&state, 0, 1);

    for (uint32_t attempt = 0; attempt < 3; ++attempt) {
        const uint32_t off_at = attempt * 3 + 1;
        assert(usb_startup_recovery_poll(&state, off_at, false, true, 1, 1, 3) ==
               USB_STARTUP_RECOVERY_ACTION_POWER_OFF);
        usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_OFF,
                                           true, off_at, 1, 1);
        assert(usb_startup_recovery_poll(&state, off_at + 1, false, true, 1, 1, 3) ==
               USB_STARTUP_RECOVERY_ACTION_POWER_ON);
        usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_ON,
                                           true, off_at + 1, 1, 1);
    }

    assert(usb_startup_recovery_poll(&state, 9, false, true, 1, 1, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
    assert(usb_startup_recovery_complete(&state));
    assert(usb_startup_recovery_attempts(&state) == 3);
}

static void failed_power_operation_never_leaves_state_stuck_off(void)
{
    usb_startup_recovery_state_t state;
    usb_startup_recovery_init(&state, 0, 1);

    assert(usb_startup_recovery_poll(&state, 1, false, true, 1, 1, 3) ==
           USB_STARTUP_RECOVERY_ACTION_POWER_OFF);
    usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_OFF,
                                       false, 1, 1, 1);
    assert(usb_startup_recovery_failures(&state) == 1);
    assert(usb_startup_recovery_poll(&state, 2, false, true, 1, 1, 3) ==
           USB_STARTUP_RECOVERY_ACTION_POWER_OFF);
    usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_OFF,
                                       true, 2, 1, 1);
    assert(usb_startup_recovery_poll(&state, 3, false, true, 1, 1, 3) ==
           USB_STARTUP_RECOVERY_ACTION_POWER_ON);
    usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_ON,
                                       false, 3, 1, 1);
    assert(usb_startup_recovery_failures(&state) == 2);
    assert(!usb_startup_recovery_complete(&state));
    assert(usb_startup_recovery_poll(&state, 4, false, true, 1, 1, 3) ==
           USB_STARTUP_RECOVERY_ACTION_POWER_ON);
    usb_startup_recovery_action_result(&state, USB_STARTUP_RECOVERY_ACTION_POWER_ON,
                                       true, 4, 1, 1);
    assert(usb_startup_recovery_poll(&state, 4, false, true, 1, 1, 3) ==
           USB_STARTUP_RECOVERY_ACTION_NONE);
}

int main(void)
{
    ready_targets_finish_without_a_reset();
    timeout_recycles_only_after_teardown_and_off_time();
    retry_budget_is_bounded();
    failed_power_operation_never_leaves_state_stuck_off();
    return 0;
}
