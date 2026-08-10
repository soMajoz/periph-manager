#include "hid_keyboard_bindings.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void expect_label(uint8_t usage, const char *expected)
{
    const char *actual = pm_hid_keyboard_usage_label(usage);
    assert(actual != NULL);
    assert(strcmp(actual, expected) == 0);
}

int main(void)
{
    expect_label(0x04, "A");
    expect_label(0x1D, "Z");
    expect_label(0x1E, "1");
    expect_label(0x27, "0");
    expect_label(0x29, "Escape");
    expect_label(0x39, "Caps Lock");
    expect_label(0x47, "Scroll Lock");
    expect_label(0x59, "NumPad 1");
    expect_label(0x62, "NumPad 0");
    expect_label(0x68, "F13");
    expect_label(0x73, "F24");
    expect_label(0xE0, "Left Ctrl");
    expect_label(0xE7, "Right GUI");
    assert(pm_hid_keyboard_usage_label(0x00) == NULL);
    assert(pm_hid_keyboard_usage_label(0x01) == NULL);
    assert(pm_hid_keyboard_usage_label(0xFF) == NULL);
    puts("hid_keyboard_bindings tests passed");
    return 0;
}
