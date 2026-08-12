#include "pm_gamepad_link.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    PM_GAMEPAD_STATE_OFFSET = 6,
    PM_GAMEPAD_CRC_OFFSET = 18,
    PM_GAMEPAD_CRC_INPUT_OFFSET = 1,
    PM_GAMEPAD_CRC_INPUT_LENGTH = 17,
    PM_GAMEPAD_VALID_FLAGS = PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER |
                             PM_GAMEPAD_FRAME_FLAG_TRANSIENT,
};

static void write_i16_le(uint8_t *destination, int16_t value) {
    const uint16_t encoded = (uint16_t)value;
    destination[0] = (uint8_t)(encoded & 0xFFU);
    destination[1] = (uint8_t)(encoded >> 8U);
}

static int16_t read_i16_le(const uint8_t *source) {
    const uint16_t encoded =
        (uint16_t)source[0] | ((uint16_t)source[1] << 8U);
    return (int16_t)encoded;
}

static void encode_state(const pm_gamepad_state_t *state, uint8_t *bytes) {
    bytes[0] = state->buttons1;
    bytes[1] = state->buttons2;
    bytes[2] = state->left_trigger;
    bytes[3] = state->right_trigger;
    write_i16_le(&bytes[4], state->left_x);
    write_i16_le(&bytes[6], state->left_y);
    write_i16_le(&bytes[8], state->right_x);
    write_i16_le(&bytes[10], state->right_y);
}

static void decode_state(const uint8_t *bytes, pm_gamepad_state_t *state) {
    state->buttons1 = bytes[0];
    state->buttons2 = bytes[1];
    state->left_trigger = bytes[2];
    state->right_trigger = bytes[3];
    state->left_x = read_i16_le(&bytes[4]);
    state->left_y = read_i16_le(&bytes[6]);
    state->right_x = read_i16_le(&bytes[8]);
    state->right_y = read_i16_le(&bytes[10]);
}

static void parser_recover(pm_gamepad_parser_t *parser) {
    uint8_t index;

    for (index = 1U; index < parser->count; ++index) {
        if (parser->bytes[index] == PM_GAMEPAD_FRAME_SYNC) {
            const uint8_t remaining = (uint8_t)(parser->count - index);
            memmove(parser->bytes, &parser->bytes[index], remaining);
            parser->count = remaining;
            return;
        }
    }
    parser->count = 0U;
}

static bool sequence_is_newer(uint16_t candidate, uint16_t previous) {
    const uint16_t delta = (uint16_t)(candidate - previous);
    return delta != 0U && delta < 0x8000U;
}

uint16_t pm_gamepad_crc16_ccitt_false(const uint8_t *bytes, size_t length) {
    uint16_t crc = 0xFFFFU;
    size_t index;

    if (bytes == NULL && length != 0U) {
        return 0U;
    }
    for (index = 0; index < length; ++index) {
        uint8_t bit;
        crc = (uint16_t)(crc ^ ((uint16_t)bytes[index] << 8U));
        for (bit = 0U; bit < 8U; ++bit) {
            crc = (crc & 0x8000U) != 0U
                      ? (uint16_t)((crc << 1U) ^ 0x1021U)
                      : (uint16_t)(crc << 1U);
        }
    }
    return crc;
}

bool pm_gamepad_frame_encode(uint16_t sequence,
                             uint8_t flags,
                             const pm_gamepad_state_t *state,
                             uint8_t frame[PM_GAMEPAD_FRAME_SIZE]) {
    uint16_t crc;

    if (state == NULL || frame == NULL ||
        (flags & (uint8_t)~PM_GAMEPAD_VALID_FLAGS) != 0U ||
        ((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U &&
         (flags & PM_GAMEPAD_FRAME_FLAG_TRANSIENT) != 0U) ||
        ((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U &&
         !pm_gamepad_is_neutral(state))) {
        return false;
    }
    frame[0] = PM_GAMEPAD_FRAME_SYNC;
    frame[1] = PM_GAMEPAD_FRAME_LENGTH_FIELD;
    frame[2] = PM_GAMEPAD_FRAME_VERSION;
    frame[3] = (uint8_t)(sequence & 0xFFU);
    frame[4] = (uint8_t)(sequence >> 8U);
    frame[5] = flags;
    encode_state(state, &frame[PM_GAMEPAD_STATE_OFFSET]);
    crc = pm_gamepad_crc16_ccitt_false(&frame[PM_GAMEPAD_CRC_INPUT_OFFSET],
                                       PM_GAMEPAD_CRC_INPUT_LENGTH);
    frame[PM_GAMEPAD_CRC_OFFSET] = (uint8_t)(crc & 0xFFU);
    frame[PM_GAMEPAD_CRC_OFFSET + 1U] = (uint8_t)(crc >> 8U);
    return true;
}

void pm_gamepad_parser_init(pm_gamepad_parser_t *parser) {
    if (parser != NULL) {
        memset(parser, 0, sizeof(*parser));
    }
}

pm_gamepad_parse_result_t pm_gamepad_parser_consume(
    pm_gamepad_parser_t *parser,
    uint8_t byte,
    pm_gamepad_state_t *state,
    uint16_t *sequence,
    uint8_t *flags) {
    uint16_t decoded_sequence;
    uint16_t expected_crc;
    uint16_t actual_crc;
    pm_gamepad_state_t decoded_state;

    if (parser == NULL) {
        return PM_GAMEPAD_PARSE_REJECTED;
    }
    if (parser->count == 0U) {
        if (byte != PM_GAMEPAD_FRAME_SYNC) {
            return PM_GAMEPAD_PARSE_INCOMPLETE;
        }
        parser->bytes[0] = byte;
        parser->count = 1U;
        return PM_GAMEPAD_PARSE_INCOMPLETE;
    }

    parser->bytes[parser->count++] = byte;
    if (parser->count == 2U && byte != PM_GAMEPAD_FRAME_LENGTH_FIELD) {
        parser_recover(parser);
        return PM_GAMEPAD_PARSE_REJECTED;
    }
    if (parser->count == 3U && byte != PM_GAMEPAD_FRAME_VERSION) {
        parser_recover(parser);
        return PM_GAMEPAD_PARSE_REJECTED;
    }
    if (parser->count < PM_GAMEPAD_FRAME_SIZE) {
        return PM_GAMEPAD_PARSE_INCOMPLETE;
    }

    expected_crc = pm_gamepad_crc16_ccitt_false(
        &parser->bytes[PM_GAMEPAD_CRC_INPUT_OFFSET],
        PM_GAMEPAD_CRC_INPUT_LENGTH);
    actual_crc = (uint16_t)parser->bytes[PM_GAMEPAD_CRC_OFFSET] |
                 ((uint16_t)parser->bytes[PM_GAMEPAD_CRC_OFFSET + 1U] << 8U);
    decode_state(&parser->bytes[PM_GAMEPAD_STATE_OFFSET], &decoded_state);
    decoded_sequence = (uint16_t)parser->bytes[3] |
                       ((uint16_t)parser->bytes[4] << 8U);

    if (expected_crc != actual_crc ||
        (parser->bytes[5] & (uint8_t)~PM_GAMEPAD_VALID_FLAGS) != 0U ||
        ((parser->bytes[5] & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U &&
         (parser->bytes[5] & PM_GAMEPAD_FRAME_FLAG_TRANSIENT) != 0U) ||
        ((parser->bytes[5] & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U &&
         !pm_gamepad_is_neutral(&decoded_state)) ||
        (parser->sequence_known &&
         !sequence_is_newer(decoded_sequence, parser->last_sequence))) {
        parser_recover(parser);
        return PM_GAMEPAD_PARSE_REJECTED;
    }

    parser->count = 0U;
    parser->sequence_known = true;
    parser->last_sequence = decoded_sequence;
    if (state != NULL) {
        *state = decoded_state;
    }
    if (sequence != NULL) {
        *sequence = decoded_sequence;
    }
    if (flags != NULL) {
        *flags = parser->bytes[5];
    }
    return PM_GAMEPAD_PARSE_ACCEPTED;
}

void pm_gamepad_mailbox_init(pm_gamepad_mailbox_t *mailbox) {
    if (mailbox != NULL) {
        memset(mailbox, 0, sizeof(*mailbox));
    }
}

bool pm_gamepad_mailbox_publish(pm_gamepad_mailbox_t *mailbox,
                                const pm_gamepad_state_t *state,
                                uint8_t flags) {
    if (mailbox == NULL || state == NULL ||
        (flags & (uint8_t)~PM_GAMEPAD_VALID_FLAGS) != 0U) {
        return false;
    }
    if ((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U) {
        if ((flags & PM_GAMEPAD_FRAME_FLAG_TRANSIENT) != 0U ||
            !pm_gamepad_is_neutral(state) || mailbox->barrier_pending) {
            return false;
        }
        mailbox->barrier = *state;
        mailbox->barrier_flags = flags;
        mailbox->barrier_pending = true;
        return true;
    }

    mailbox->latest = *state;
    mailbox->latest_flags = flags;
    ++mailbox->latest_generation;
    mailbox->latest_pending = true;
    return true;
}

bool pm_gamepad_mailbox_peek(pm_gamepad_mailbox_t *mailbox,
                             pm_gamepad_state_t *state,
                             uint8_t *flags) {
    if (mailbox == NULL || state == NULL || flags == NULL) {
        return false;
    }
    if (mailbox->inflight_slot == PM_GAMEPAD_MAILBOX_SLOT_NONE) {
        if (mailbox->barrier_pending) {
            mailbox->inflight = mailbox->barrier;
            mailbox->inflight_flags = mailbox->barrier_flags;
            mailbox->inflight_slot = PM_GAMEPAD_MAILBOX_SLOT_BARRIER;
        } else if (mailbox->latest_pending) {
            mailbox->inflight = mailbox->latest;
            mailbox->inflight_flags = mailbox->latest_flags;
            mailbox->inflight_generation = mailbox->latest_generation;
            mailbox->inflight_slot = PM_GAMEPAD_MAILBOX_SLOT_LATEST;
        } else {
            return false;
        }
    }
    *state = mailbox->inflight;
    *flags = mailbox->inflight_flags;
    return true;
}

bool pm_gamepad_mailbox_mark_sent(pm_gamepad_mailbox_t *mailbox) {
    if (mailbox == NULL ||
        mailbox->inflight_slot == PM_GAMEPAD_MAILBOX_SLOT_NONE) {
        return false;
    }
    if (mailbox->inflight_slot == PM_GAMEPAD_MAILBOX_SLOT_BARRIER) {
        mailbox->barrier_pending = false;
    } else if (mailbox->latest_generation == mailbox->inflight_generation) {
        mailbox->latest_pending = false;
    }
    mailbox->inflight_slot = PM_GAMEPAD_MAILBOX_SLOT_NONE;
    mailbox->inflight_flags = 0U;
    return true;
}
