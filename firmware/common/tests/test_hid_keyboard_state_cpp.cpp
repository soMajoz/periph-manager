#include "hid_keyboard_state.h"

#include <cassert>

int main() {
    const pm_hid_keyboard_report_t pressed = {{0x10, 0x00, 0x04, 0x00,
                                            0x00, 0x00, 0x00, 0x00}};
    hid_keyboard_output_state_t output = {};
    pm_hid_keyboard_report_t report = {};

    hid_keyboard_output_init(&output);
    assert(hid_keyboard_output_set(&output, &pressed));
    assert(hid_keyboard_output_take(&output, &report));
    assert(report.bytes[0] == 0x10U);
    assert(report.bytes[2] == 0x04U);
    return 0;
}
