#include "xinput_output.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static bool sequence_is_newer(uint16_t candidate, uint16_t previous) {
    const uint16_t delta = (uint16_t)(candidate - previous);
    return delta != 0U && delta < 0x8000U;
}

static bool queue_neutral_barrier(xinput_output_t *output) {
    static const pm_gamepad_state_t neutral = {0};
    return pm_gamepad_mailbox_publish(
        &output->mailbox, &neutral,
        PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER);
}

void xinput_output_init(xinput_output_t *output) {
    if (output == NULL) {
        return;
    }
    memset(output, 0, sizeof(*output));
    pm_gamepad_mailbox_init(&output->mailbox);
    (void)queue_neutral_barrier(output);
}

bool xinput_output_accept(xinput_output_t *output,
                          uint32_t now_ms,
                          uint16_t sequence,
                          uint8_t flags,
                          const pm_gamepad_state_t *state) {
    const uint8_t valid_flags =
        PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER |
        PM_GAMEPAD_FRAME_FLAG_TRANSIENT;
    if (output == NULL || state == NULL ||
        (flags & (uint8_t)~valid_flags) != 0U ||
        (output->sequence_known &&
         !sequence_is_newer(sequence, output->last_sequence))) {
        return false;
    }
    if ((flags & PM_GAMEPAD_FRAME_FLAG_TRANSIENT) != 0U) {
        if ((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U) {
            return false;
        }
        /* A stick report is a state, not a motion delta.  Coalesce a burst to
         * its newest vector, but keep it outside the latest-state mailbox so
         * the following zero vector cannot erase it before the USB poll. */
        output->transient = *state;
        output->transient_pending = true;
    } else if (!pm_gamepad_mailbox_publish(&output->mailbox, state, flags)) {
        return false;
    }
    output->last_sequence = sequence;
    output->sequence_known = true;
    output->last_accepted_ms = now_ms;
    output->accepted_once = true;
    output->stale_neutral_queued = false;
    return true;
}

bool xinput_output_take(xinput_output_t *output,
                        pm_xinput_report_t *report) {
    pm_gamepad_state_t state;
    uint8_t flags;

    if (output == NULL || report == NULL) {
        return false;
    }
    if (output->retry_pending) {
        *report = output->last_report;
        output->retry_pending = false;
        return true;
    }
    if (!output->mailbox.barrier_pending && output->transient_pending) {
        state = output->transient;
        output->transient_pending = false;
    } else {
        if (!pm_gamepad_mailbox_peek(&output->mailbox, &state, &flags)) {
            return false;
        }
        (void)flags;
        (void)pm_gamepad_mailbox_mark_sent(&output->mailbox);
    }
    pm_gamepad_to_xinput(&state, report);
    output->last_report = *report;
    output->last_report_valid = true;
    return true;
}

void xinput_output_retry(xinput_output_t *output) {
    if (output != NULL && output->last_report_valid) {
        output->retry_pending = true;
    }
}

bool xinput_output_service_stale(xinput_output_t *output,
                                 uint32_t now_ms,
                                 uint32_t timeout_ms) {
    if (output == NULL || timeout_ms == 0U || !output->accepted_once ||
        output->stale_neutral_queued ||
        (uint32_t)(now_ms - output->last_accepted_ms) < timeout_ms) {
        return false;
    }

    /* A stale pressed latest/retry must never follow the safety neutral. */
    pm_gamepad_mailbox_init(&output->mailbox);
    output->transient_pending = false;
    output->retry_pending = false;
    output->last_report_valid = false;
    output->sequence_known = false;
    if (!queue_neutral_barrier(output)) {
        return false;
    }
    output->stale_neutral_queued = true;
    return true;
}
