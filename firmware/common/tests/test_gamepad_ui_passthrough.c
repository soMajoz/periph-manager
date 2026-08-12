#include "gamepad_ui_passthrough.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

enum {
    KEY_ESCAPE = 0x29,
    KEY_TAB = 0x2b,
    KEY_SPACE = 0x2c,
};

static void tab_release_enters_and_leaves_native_ui_layer(void)
{
    gamepad_ui_passthrough_t layer;
    bool native = false;

    gamepad_ui_passthrough_init(&layer);
    assert(!gamepad_ui_passthrough_active(&layer));
    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, true, true, true));
    assert(!gamepad_ui_passthrough_peek_request(&layer, &native));

    assert(gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, true));
    assert(gamepad_ui_passthrough_peek_request(&layer, &native));
    assert(native);
    gamepad_ui_passthrough_complete_request(&layer, native);
    assert(gamepad_ui_passthrough_active(&layer));

    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, true, true, true));
    assert(gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, true));
    assert(gamepad_ui_passthrough_peek_request(&layer, &native));
    assert(!native);
    gamepad_ui_passthrough_complete_request(&layer, native);
    assert(!gamepad_ui_passthrough_active(&layer));
}

static void escape_never_changes_the_native_ui_layer(void)
{
    gamepad_ui_passthrough_t layer;
    bool native = false;

    gamepad_ui_passthrough_init(&layer);
    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_ESCAPE, false, true, true));
    assert(!gamepad_ui_passthrough_peek_request(&layer, &native));

    assert(gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, true));
    assert(gamepad_ui_passthrough_peek_request(&layer, &native));
    gamepad_ui_passthrough_complete_request(&layer, native);
    assert(native && gamepad_ui_passthrough_active(&layer));

    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_ESCAPE, true, true, true));
    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_ESCAPE, false, true, true));
    assert(!gamepad_ui_passthrough_peek_request(&layer, &native));
    assert(gamepad_ui_passthrough_active(&layer));
}

static void layer_is_apex_joystick_only_and_context_exit_is_safe(void)
{
    gamepad_ui_passthrough_t layer;
    bool native = false;

    gamepad_ui_passthrough_init(&layer);
    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, false, true));
    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, false));
    assert(!gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_SPACE, false, true, true));
    assert(!gamepad_ui_passthrough_peek_request(&layer, &native));

    assert(gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, true));
    assert(gamepad_ui_passthrough_peek_request(&layer, &native));
    gamepad_ui_passthrough_complete_request(&layer, native);
    assert(gamepad_ui_passthrough_active(&layer));

    assert(gamepad_ui_passthrough_reconcile(&layer, false, true));
    assert(gamepad_ui_passthrough_peek_request(&layer, &native));
    assert(!native);
    gamepad_ui_passthrough_complete_request(&layer, native);
    assert(!gamepad_ui_passthrough_active(&layer));
}

static void rapid_toggle_coalesces_to_the_latest_requested_layer(void)
{
    gamepad_ui_passthrough_t layer;
    bool native = true;

    gamepad_ui_passthrough_init(&layer);
    assert(gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, true));
    assert(gamepad_ui_passthrough_on_key_edge(
        &layer, KEY_TAB, false, true, true));
    assert(gamepad_ui_passthrough_peek_request(&layer, &native));
    assert(!native);
    gamepad_ui_passthrough_complete_request(&layer, native);
    assert(!gamepad_ui_passthrough_active(&layer));
}

int main(void)
{
    tab_release_enters_and_leaves_native_ui_layer();
    escape_never_changes_the_native_ui_layer();
    layer_is_apex_joystick_only_and_context_exit_is_safe();
    rapid_toggle_coalesces_to_the_latest_requested_layer();
    return 0;
}
