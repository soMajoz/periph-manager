#include "hid_keyboard_led_mailbox.h"

#include <assert.h>
#include <stdio.h>

static void test_coalesces_duplicates_and_intermediate_states(void)
{
    pm_hid_keyboard_led_mailbox_t mailbox;
    pm_hid_keyboard_led_mailbox_init(&mailbox);

    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x02));
    assert(pm_hid_keyboard_led_mailbox_has_pending(&mailbox));
    assert(!pm_hid_keyboard_led_mailbox_update(&mailbox, 0x02));
    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x03));

    uint8_t mask = 0;
    uint32_t generation = 0;
    assert(pm_hid_keyboard_led_mailbox_try_begin(&mailbox, &mask, &generation));
    assert(!pm_hid_keyboard_led_mailbox_has_pending(&mailbox));
    assert(mask == 0x03);
    pm_hid_keyboard_led_mailbox_finish(&mailbox, generation, true);
    assert(!pm_hid_keyboard_led_mailbox_has_pending(&mailbox));
    assert(!pm_hid_keyboard_led_mailbox_try_begin(&mailbox, &mask, &generation));
}

static void test_one_in_flight_coalesces_newer_state(void)
{
    pm_hid_keyboard_led_mailbox_t mailbox;
    pm_hid_keyboard_led_mailbox_init(&mailbox);
    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x01));

    uint8_t mask = 0;
    uint32_t first_generation = 0;
    assert(pm_hid_keyboard_led_mailbox_try_begin(
        &mailbox, &mask, &first_generation));
    assert(mask == 0x01);

    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x04));
    uint32_t second_generation = 0;
    assert(!pm_hid_keyboard_led_mailbox_try_begin(
        &mailbox, &mask, &second_generation));
    pm_hid_keyboard_led_mailbox_finish(&mailbox, first_generation, true);
    assert(pm_hid_keyboard_led_mailbox_try_begin(
        &mailbox, &mask, &second_generation));
    assert(mask == 0x04);
    assert(second_generation != first_generation);
}

static void test_transfer_error_opens_circuit_until_reconnect(void)
{
    pm_hid_keyboard_led_mailbox_t mailbox;
    pm_hid_keyboard_led_mailbox_init(&mailbox);
    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x04));

    uint8_t mask = 0;
    uint32_t generation = 0;
    assert(pm_hid_keyboard_led_mailbox_try_begin(&mailbox, &mask, &generation));
    pm_hid_keyboard_led_mailbox_finish(&mailbox, generation, true);
    assert(pm_hid_keyboard_led_mailbox_on_transfer_error(&mailbox));
    assert(!pm_hid_keyboard_led_mailbox_on_transfer_error(&mailbox));

    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x00));
    assert(!pm_hid_keyboard_led_mailbox_try_begin(&mailbox, &mask, &generation));

    pm_hid_keyboard_led_mailbox_reconnect(&mailbox);
    assert(pm_hid_keyboard_led_mailbox_try_begin(&mailbox, &mask, &generation));
    assert(mask == 0x00);
}

static void test_healthy_input_acknowledges_led_write(void)
{
    pm_hid_keyboard_led_mailbox_t mailbox;
    pm_hid_keyboard_led_mailbox_init(&mailbox);
    assert(pm_hid_keyboard_led_mailbox_update(&mailbox, 0x02));

    uint8_t mask = 0;
    uint32_t generation = 0;
    assert(pm_hid_keyboard_led_mailbox_try_begin(&mailbox, &mask, &generation));
    pm_hid_keyboard_led_mailbox_finish(&mailbox, generation, true);
    pm_hid_keyboard_led_mailbox_observe_input(&mailbox, true);
    assert(!pm_hid_keyboard_led_mailbox_on_transfer_error(&mailbox));
}

int main(void)
{
    test_coalesces_duplicates_and_intermediate_states();
    test_one_in_flight_coalesces_newer_state();
    test_transfer_error_opens_circuit_until_reconnect();
    test_healthy_input_acknowledges_led_write();
    puts("hid_keyboard_led_mailbox tests passed");
    return 0;
}
