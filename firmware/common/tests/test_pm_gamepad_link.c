#include "pm_gamepad_link.h"

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static pm_gamepad_state_t pressed_state(uint8_t tag) {
    const pm_gamepad_state_t state = {
        .buttons1 = tag,
        .buttons2 = PM_GAMEPAD_B2_A,
        .left_trigger = (uint8_t)(tag + 1U),
        .right_trigger = (uint8_t)(tag + 2U),
        .left_x = (int16_t)(1000 + tag),
        .left_y = (int16_t)(-1000 - tag),
        .right_x = (int16_t)(2000 + tag),
        .right_y = (int16_t)(-2000 - tag),
    };
    return state;
}

static bool states_equal(const pm_gamepad_state_t *left,
                         const pm_gamepad_state_t *right) {
    return memcmp(left, right, sizeof(*left)) == 0;
}

static uint16_t reference_crc16(const uint8_t *bytes, size_t length) {
    uint16_t crc = 0xFFFFU;
    size_t index;

    for (index = 0; index < length; ++index) {
        uint8_t bit;
        crc = (uint16_t)(crc ^ ((uint16_t)bytes[index] << 8U));
        for (bit = 0; bit < 8U; ++bit) {
            crc = (crc & 0x8000U) != 0U
                      ? (uint16_t)((crc << 1U) ^ 0x1021U)
                      : (uint16_t)(crc << 1U);
        }
    }
    return crc;
}

static pm_gamepad_parse_result_t feed_frame(pm_gamepad_parser_t *parser,
                                             const uint8_t frame[20],
                                             pm_gamepad_state_t *state,
                                             uint16_t *sequence,
                                             uint8_t *flags) {
    pm_gamepad_parse_result_t result = PM_GAMEPAD_PARSE_INCOMPLETE;
    size_t index;

    for (index = 0; index < PM_GAMEPAD_FRAME_SIZE; ++index) {
        result = pm_gamepad_parser_consume(parser, frame[index], state,
                                           sequence, flags);
        if (index + 1U < PM_GAMEPAD_FRAME_SIZE) {
            assert(result != PM_GAMEPAD_PARSE_ACCEPTED);
        }
    }
    return result;
}

static void test_exact_frame_layout_and_crc(void) {
    const pm_gamepad_state_t state = {
        .buttons1 = PM_GAMEPAD_B1_DPAD_UP,
        .buttons2 = PM_GAMEPAD_B2_A,
        .left_trigger = 0x11U,
        .right_trigger = 0x22U,
        .left_x = 0x1234,
        .left_y = -2,
        .right_x = INT16_MIN,
        .right_y = INT16_MAX,
    };
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE];
    uint16_t crc;

    assert(pm_gamepad_frame_encode(0x1234U, 0U, &state, frame));
    assert(frame[0] == 0xD5U);
    assert(frame[1] == 0x10U);
    assert(frame[2] == 0x01U);
    assert(frame[3] == 0x34U && frame[4] == 0x12U);
    assert(frame[5] == 0U);
    assert(memcmp(&frame[6],
                  (const uint8_t[]){0x01U, 0x10U, 0x11U, 0x22U,
                                    0x34U, 0x12U, 0xFEU, 0xFFU,
                                    0x00U, 0x80U, 0xFFU, 0x7FU},
                  12U) == 0);
    crc = reference_crc16(&frame[1], 17U);
    assert(crc == 0x2794U);
    assert(frame[18] == (uint8_t)(crc & 0xFFU));
    assert(frame[19] == (uint8_t)(crc >> 8U));
}

static void test_parser_rejects_length_version_and_crc(void) {
    const pm_gamepad_state_t state = pressed_state(1U);
    pm_gamepad_parser_t parser;
    pm_gamepad_state_t decoded;
    uint16_t sequence;
    uint8_t flags;
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE];

    assert(pm_gamepad_frame_encode(7U, 0U, &state, frame));

    pm_gamepad_parser_init(&parser);
    assert(pm_gamepad_parser_consume(&parser, frame[0], &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_INCOMPLETE);
    assert(pm_gamepad_parser_consume(&parser, 0x0FU, &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_REJECTED);

    pm_gamepad_parser_init(&parser);
    frame[2] = 2U;
    assert(pm_gamepad_parser_consume(&parser, frame[0], &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_INCOMPLETE);
    assert(pm_gamepad_parser_consume(&parser, frame[1], &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_INCOMPLETE);
    assert(pm_gamepad_parser_consume(&parser, frame[2], &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_REJECTED);

    assert(pm_gamepad_frame_encode(7U, 0U, &state, frame));
    frame[10] ^= 0x80U;
    pm_gamepad_parser_init(&parser);
    assert(feed_frame(&parser, frame, &decoded, &sequence, &flags) ==
           PM_GAMEPAD_PARSE_REJECTED);
}

static void test_transient_flag_round_trips_but_never_combines_with_barrier(void) {
    const pm_gamepad_state_t movement = pressed_state(2U);
    const pm_gamepad_state_t neutral = {0};
    pm_gamepad_parser_t parser;
    pm_gamepad_state_t decoded = {0};
    uint16_t sequence = 0U;
    uint8_t flags = 0U;
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE];

    assert(pm_gamepad_frame_encode(
        8U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement, frame));
    pm_gamepad_parser_init(&parser);
    assert(feed_frame(&parser, frame, &decoded, &sequence, &flags) ==
           PM_GAMEPAD_PARSE_ACCEPTED);
    assert(sequence == 8U);
    assert(flags == PM_GAMEPAD_FRAME_FLAG_TRANSIENT);
    assert(states_equal(&decoded, &movement));

    assert(!pm_gamepad_frame_encode(
        9U, PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER |
                PM_GAMEPAD_FRAME_FLAG_TRANSIENT,
        &neutral, frame));
}

static void test_parser_recovers_incrementally_after_corruption(void) {
    const pm_gamepad_state_t state = pressed_state(3U);
    pm_gamepad_parser_t parser;
    pm_gamepad_state_t decoded = {0};
    uint16_t sequence = 0;
    uint8_t flags = 0;
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE];
    size_t index;

    assert(pm_gamepad_frame_encode(42U, 0U, &state, frame));
    pm_gamepad_parser_init(&parser);
    assert(pm_gamepad_parser_consume(&parser, 0x99U, &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_INCOMPLETE);
    for (index = 0; index < PM_GAMEPAD_FRAME_SIZE; ++index) {
        const pm_gamepad_parse_result_t result = pm_gamepad_parser_consume(
            &parser, frame[index], &decoded, &sequence, &flags);
        if (index + 1U == PM_GAMEPAD_FRAME_SIZE) {
            assert(result == PM_GAMEPAD_PARSE_ACCEPTED);
        } else {
            assert(result == PM_GAMEPAD_PARSE_INCOMPLETE);
        }
    }
    assert(sequence == 42U);
    assert(flags == 0U);
    assert(states_equal(&decoded, &state));

    /* The valid sync byte is the final byte of a bad fixed-length frame. */
    pm_gamepad_parser_init(&parser);
    for (index = 0; index < PM_GAMEPAD_FRAME_SIZE - 1U; ++index) {
        const uint8_t byte = index == 0U ? 0xD5U
                             : index == 1U ? 0x10U
                             : index == 2U ? 0x01U
                                           : 0U;
        (void)pm_gamepad_parser_consume(&parser, byte, &decoded, &sequence,
                                        &flags);
    }
    assert(pm_gamepad_parser_consume(&parser, frame[0], &decoded, &sequence,
                                     &flags) == PM_GAMEPAD_PARSE_REJECTED);
    for (index = 1; index < PM_GAMEPAD_FRAME_SIZE; ++index) {
        const pm_gamepad_parse_result_t result = pm_gamepad_parser_consume(
            &parser, frame[index], &decoded, &sequence, &flags);
        if (index + 1U == PM_GAMEPAD_FRAME_SIZE) {
            assert(result == PM_GAMEPAD_PARSE_ACCEPTED);
        }
    }
    assert(sequence == 42U);
}

static void test_parser_sequence_wrap_and_stale_rejection(void) {
    const pm_gamepad_state_t state = pressed_state(4U);
    pm_gamepad_parser_t parser;
    pm_gamepad_state_t decoded;
    uint16_t sequence;
    uint8_t flags;
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE];

    pm_gamepad_parser_init(&parser);
    assert(pm_gamepad_frame_encode(UINT16_MAX, 0U, &state, frame));
    assert(feed_frame(&parser, frame, &decoded, &sequence, &flags) ==
           PM_GAMEPAD_PARSE_ACCEPTED);
    assert(pm_gamepad_frame_encode(0U, 0U, &state, frame));
    assert(feed_frame(&parser, frame, &decoded, &sequence, &flags) ==
           PM_GAMEPAD_PARSE_ACCEPTED);
    assert(sequence == 0U);

    assert(pm_gamepad_frame_encode(0U, 0U, &state, frame));
    assert(feed_frame(&parser, frame, &decoded, &sequence, &flags) ==
           PM_GAMEPAD_PARSE_REJECTED);
    assert(pm_gamepad_frame_encode(UINT16_MAX, 0U, &state, frame));
    assert(feed_frame(&parser, frame, &decoded, &sequence, &flags) ==
           PM_GAMEPAD_PARSE_REJECTED);
}

static void test_mailbox_replaces_regular_latest_state(void) {
    const pm_gamepad_state_t first = pressed_state(1U);
    const pm_gamepad_state_t second = pressed_state(2U);
    pm_gamepad_mailbox_t mailbox;
    pm_gamepad_state_t output;
    uint8_t flags;

    pm_gamepad_mailbox_init(&mailbox);
    assert(pm_gamepad_mailbox_publish(&mailbox, &first, 0U));
    assert(pm_gamepad_mailbox_publish(&mailbox, &second, 0U));
    assert(pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
    assert(flags == 0U);
    assert(states_equal(&output, &second));
    assert(pm_gamepad_mailbox_mark_sent(&mailbox));
    assert(!pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
}

static void test_mailbox_delivers_neutral_barrier_before_deferred_latest(void) {
    const pm_gamepad_state_t first = pressed_state(1U);
    const pm_gamepad_state_t newest = pressed_state(3U);
    const pm_gamepad_state_t neutral = {0};
    pm_gamepad_mailbox_t mailbox;
    pm_gamepad_state_t output;
    uint8_t flags;

    pm_gamepad_mailbox_init(&mailbox);
    assert(pm_gamepad_mailbox_publish(&mailbox, &first, 0U));
    assert(pm_gamepad_mailbox_publish(
        &mailbox, &neutral, PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER));
    assert(pm_gamepad_mailbox_publish(&mailbox, &newest, 0U));
    assert(!pm_gamepad_mailbox_publish(
        &mailbox, &neutral, PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER));

    assert(pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
    assert(flags == PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER);
    assert(pm_gamepad_is_neutral(&output));
    assert(pm_gamepad_mailbox_mark_sent(&mailbox));

    assert(pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
    assert(flags == 0U);
    assert(states_equal(&output, &newest));
    assert(pm_gamepad_mailbox_mark_sent(&mailbox));
    assert(!pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
}

static void test_mailbox_does_not_drop_replacement_while_send_is_inflight(void) {
    const pm_gamepad_state_t first = pressed_state(1U);
    const pm_gamepad_state_t newest = pressed_state(2U);
    pm_gamepad_mailbox_t mailbox;
    pm_gamepad_state_t output;
    uint8_t flags;

    pm_gamepad_mailbox_init(&mailbox);
    assert(pm_gamepad_mailbox_publish(&mailbox, &first, 0U));
    assert(pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
    assert(states_equal(&output, &first));
    assert(pm_gamepad_mailbox_publish(&mailbox, &newest, 0U));
    assert(pm_gamepad_mailbox_mark_sent(&mailbox));
    assert(pm_gamepad_mailbox_peek(&mailbox, &output, &flags));
    assert(states_equal(&output, &newest));
}

int main(void) {
    test_exact_frame_layout_and_crc();
    test_parser_rejects_length_version_and_crc();
    test_transient_flag_round_trips_but_never_combines_with_barrier();
    test_parser_recovers_incrementally_after_corruption();
    test_parser_sequence_wrap_and_stale_rejection();
    test_mailbox_replaces_regular_latest_state();
    test_mailbox_delivers_neutral_barrier_before_deferred_latest();
    test_mailbox_does_not_drop_replacement_while_send_is_inflight();
    return 0;
}
