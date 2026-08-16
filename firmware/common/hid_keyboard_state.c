#include "hid_keyboard_state.h"

#include <string.h>

enum {
    HID_KEYBOARD_BOOT_REPORT_SIZE = 8,
    HID_KEYBOARD_KEY_OFFSET = 2,
    HID_KEYBOARD_KEY_COUNT = 6,
    HID_KEYBOARD_ERROR_ROLLOVER = 1,
};

static bool reports_equal(const pm_hid_keyboard_report_t *left,
                          const pm_hid_keyboard_report_t *right) {
    return memcmp(left->bytes, right->bytes, HID_KEYBOARD_BOOT_REPORT_SIZE) == 0;
}

static bool has_rollover(const pm_hid_keyboard_report_t *report) {
    size_t index;

    for (index = HID_KEYBOARD_KEY_OFFSET;
         index < HID_KEYBOARD_BOOT_REPORT_SIZE;
         ++index) {
        if (report->bytes[index] == HID_KEYBOARD_ERROR_ROLLOVER) {
            return true;
        }
    }
    return false;
}

static bool contains_key(const pm_hid_keyboard_report_t *report,
                         size_t key_count,
                         uint8_t key) {
    size_t index;

    for (index = 0; index < key_count; ++index) {
        if (report->bytes[HID_KEYBOARD_KEY_OFFSET + index] == key) {
            return true;
        }
    }
    return false;
}

static void append_unique_keys(pm_hid_keyboard_report_t *merged,
                               size_t *key_count,
                               const pm_hid_keyboard_report_t *source) {
    size_t source_index;

    for (source_index = HID_KEYBOARD_KEY_OFFSET;
         source_index < HID_KEYBOARD_BOOT_REPORT_SIZE &&
         *key_count < HID_KEYBOARD_KEY_COUNT;
         ++source_index) {
        uint8_t key = source->bytes[source_index];
        if (key != 0U && !contains_key(merged, *key_count, key)) {
            merged->bytes[HID_KEYBOARD_KEY_OFFSET + *key_count] = key;
            ++*key_count;
        }
    }
}

bool hid_keyboard_merge_sources(const pm_hid_keyboard_report_t *sources,
                                size_t source_count,
                                pm_hid_keyboard_report_t *out) {
    size_t source_index;
    size_t key_count = 0;
    bool rollover_present = false;

    if (out == NULL || (sources == NULL && source_count != 0U)) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    for (source_index = 0; source_index < source_count; ++source_index) {
        out->bytes[0] = (uint8_t)(out->bytes[0] | sources[source_index].bytes[0]);
    }
    for (source_index = 0; source_index < source_count; ++source_index) {
        if (has_rollover(&sources[source_index])) {
            rollover_present = true;
            continue;
        }
        append_unique_keys(out, &key_count, &sources[source_index]);
    }
    
    // If no valid keys were merged but a rollover was reported, output the rollover state.
    if (key_count == 0 && rollover_present) {
        memset(&out->bytes[HID_KEYBOARD_KEY_OFFSET], HID_KEYBOARD_ERROR_ROLLOVER, HID_KEYBOARD_KEY_COUNT);
    }
    
    return true;
}

static pm_hid_keyboard_report_t merge_layers(const hid_keyboard_layers_t *state) {
    pm_hid_keyboard_report_t merged;
    const pm_hid_keyboard_report_t sources[2] = {
        state->physical,
        state->generated,
    };

    (void)hid_keyboard_merge_sources(sources, 2U, &merged);
    return merged;
}

static bool update_merged(hid_keyboard_layers_t *state) {
    pm_hid_keyboard_report_t merged = merge_layers(state);

    if (reports_equal(&state->merged, &merged)) {
        return false;
    }
    state->merged = merged;
    state->pending = true;
    return true;
}

bool hid_keyboard_normalize_boot(const uint8_t *data,
                                 size_t length,
                                 bool has_report_id,
                                 uint8_t report_id,
                                 pm_hid_keyboard_report_t *out) {
    size_t offset = 0;

    if (data == NULL || out == NULL) {
        return false;
    }
    if (has_report_id) {
        if (length != HID_KEYBOARD_BOOT_REPORT_SIZE + 1U || data[0] != report_id) {
            return false;
        }
        offset = 1;
    } else if (length != HID_KEYBOARD_BOOT_REPORT_SIZE) {
        return false;
    }
    memcpy(out->bytes, data + offset, HID_KEYBOARD_BOOT_REPORT_SIZE);
    return true;
}

void hid_keyboard_layers_init(hid_keyboard_layers_t *state) {
    if (state != NULL) {
        memset(state, 0, sizeof(*state));
    }
}

bool hid_keyboard_layers_set_physical(hid_keyboard_layers_t *state,
                                      const pm_hid_keyboard_report_t *report) {
    if (state == NULL || report == NULL || reports_equal(&state->physical, report)) {
        return false;
    }
    state->physical = *report;
    return update_merged(state);
}

bool hid_keyboard_layers_set_generated(hid_keyboard_layers_t *state,
                                       const pm_hid_keyboard_report_t *report) {
    if (state == NULL || report == NULL || reports_equal(&state->generated, report)) {
        return false;
    }
    state->generated = *report;
    return update_merged(state);
}

bool hid_keyboard_layers_clear_physical(hid_keyboard_layers_t *state) {
    pm_hid_keyboard_report_t neutral;

    if (state == NULL) {
        return false;
    }
    memset(&neutral, 0, sizeof(neutral));
    return hid_keyboard_layers_set_physical(state, &neutral);
}

bool hid_keyboard_layers_take_merged(hid_keyboard_layers_t *state,
                                     pm_hid_keyboard_report_t *out) {
    if (state == NULL || out == NULL || !state->pending) {
        return false;
    }
    *out = state->merged;
    state->pending = false;
    return true;
}

void hid_keyboard_output_init(hid_keyboard_output_state_t *state) {
    if (state != NULL) {
        memset(state, 0, sizeof(*state));
    }
}

bool hid_keyboard_output_set(hid_keyboard_output_state_t *state,
                             const pm_hid_keyboard_report_t *report) {
    if (state == NULL || report == NULL || reports_equal(&state->current, report)) {
        return false;
    }
    state->current = *report;
    state->pending = true;
    return true;
}

void hid_keyboard_output_force_neutral(hid_keyboard_output_state_t *state) {
    if (state != NULL) {
        memset(&state->current, 0, sizeof(state->current));
        state->pending = true;
    }
}

bool hid_keyboard_output_take(hid_keyboard_output_state_t *state,
                              pm_hid_keyboard_report_t *out) {
    if (state == NULL || out == NULL || !state->pending) {
        return false;
    }
    *out = state->current;
    state->pending = false;
    return true;
}

void hid_keyboard_output_retry(hid_keyboard_output_state_t *state) {
    if (state != NULL) {
        state->pending = true;
    }
}
