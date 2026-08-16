#include "gamepad_runtime.hpp"

#include <assert.h>

static gamepad_runtime_tx_frame_t take_output(gamepad_runtime_t *runtime) {
    gamepad_runtime_tx_frame_t output = {};
    assert(gamepad_runtime_take_tx_frame(runtime, &output));
    return output;
}

static uint8_t decode_flags(const gamepad_runtime_tx_frame_t &output) {
    assert(output.kind == GAMEPAD_RUNTIME_TX_GAMEPAD);
    pm_gamepad_parser_t parser = {};
    pm_gamepad_state_t state = {};
    uint16_t sequence = 0U;
    uint8_t flags = 0U;
    pm_gamepad_parse_result_t result = PM_GAMEPAD_PARSE_INCOMPLETE;
    pm_gamepad_parser_init(&parser);
    for (size_t index = 0U; index < PM_GAMEPAD_FRAME_SIZE; ++index) {
        result = pm_gamepad_parser_consume(
            &parser, output.gamepad_frame[index], &state, &sequence, &flags);
    }
    assert(result == PM_GAMEPAD_PARSE_ACCEPTED);
    assert(pm_gamepad_is_neutral(&state));
    return flags;
}

static void complete(gamepad_runtime_t *runtime,
                     const gamepad_runtime_tx_frame_t &output) {
    assert(gamepad_runtime_complete_tx_frame(runtime, output.token, true));
}

int main() {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_init(&runtime, false);

    gamepad_runtime_tx_frame_t output = take_output(&runtime);
    complete(&runtime, output);

    assert(gamepad_runtime_set_xinput_enabled(&runtime, false));
    output = take_output(&runtime);
    uint8_t flags = decode_flags(output);
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U);
    assert((flags & PM_GAMEPAD_FRAME_FLAG_XINPUT_DISABLED) != 0U);
    complete(&runtime, output);

    assert(gamepad_runtime_set_xinput_enabled(&runtime, true));
    output = take_output(&runtime);
    flags = decode_flags(output);
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U);
    assert((flags & PM_GAMEPAD_FRAME_FLAG_XINPUT_DISABLED) == 0U);
    complete(&runtime, output);
    return 0;
}
