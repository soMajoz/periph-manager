#ifndef PM_GAMEPAD_LINK_H
#define PM_GAMEPAD_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pm_gamepad_state.h"

enum {
    PM_GAMEPAD_FRAME_SYNC = 0xD5,
    PM_GAMEPAD_FRAME_LENGTH_FIELD = 0x10,
    PM_GAMEPAD_FRAME_VERSION = 1,
    PM_GAMEPAD_FRAME_SIZE = 20,
    PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER = 0x01,
    // The RP2040 must enumerate the HID-only USB configuration while this
    // bit is set. It is transported with every complete state frame so a
    // reset on either MCU converges without a separate control transaction.
    PM_GAMEPAD_FRAME_FLAG_XINPUT_DISABLED = 0x02,
};

typedef enum {
    PM_GAMEPAD_PARSE_INCOMPLETE = 0,
    PM_GAMEPAD_PARSE_ACCEPTED,
    PM_GAMEPAD_PARSE_REJECTED,
} pm_gamepad_parse_result_t;

typedef struct {
    uint8_t bytes[PM_GAMEPAD_FRAME_SIZE];
    uint8_t count;
    bool sequence_known;
    uint16_t last_sequence;
} pm_gamepad_parser_t;

typedef enum {
    PM_GAMEPAD_MAILBOX_SLOT_NONE = 0,
    PM_GAMEPAD_MAILBOX_SLOT_BARRIER,
    PM_GAMEPAD_MAILBOX_SLOT_LATEST,
} pm_gamepad_mailbox_slot_t;

typedef struct {
    pm_gamepad_state_t barrier;
    pm_gamepad_state_t latest;
    pm_gamepad_state_t inflight;
    uint32_t latest_generation;
    uint32_t inflight_generation;
    uint8_t barrier_flags;
    uint8_t latest_flags;
    uint8_t inflight_flags;
    pm_gamepad_mailbox_slot_t inflight_slot;
    bool barrier_pending;
    bool latest_pending;
} pm_gamepad_mailbox_t;

#ifdef __cplusplus
extern "C" {
#endif

uint16_t pm_gamepad_crc16_ccitt_false(const uint8_t *bytes, size_t length);
bool pm_gamepad_frame_encode(uint16_t sequence,
                             uint8_t flags,
                             const pm_gamepad_state_t *state,
                             uint8_t frame[PM_GAMEPAD_FRAME_SIZE]);
void pm_gamepad_parser_init(pm_gamepad_parser_t *parser);
pm_gamepad_parse_result_t pm_gamepad_parser_consume(
    pm_gamepad_parser_t *parser,
    uint8_t byte,
    pm_gamepad_state_t *state,
    uint16_t *sequence,
    uint8_t *flags);

void pm_gamepad_mailbox_init(pm_gamepad_mailbox_t *mailbox);
bool pm_gamepad_mailbox_publish(pm_gamepad_mailbox_t *mailbox,
                                const pm_gamepad_state_t *state,
                                uint8_t flags);
bool pm_gamepad_mailbox_peek(pm_gamepad_mailbox_t *mailbox,
                             pm_gamepad_state_t *state,
                             uint8_t *flags);
bool pm_gamepad_mailbox_mark_sent(pm_gamepad_mailbox_t *mailbox);

#ifdef __cplusplus
}
#endif

#endif
