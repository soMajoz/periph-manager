#ifndef HID_KEYBOARD_STATE_H
#define HID_KEYBOARD_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t bytes[8];
} pm_hid_keyboard_report_t;

typedef struct {
    pm_hid_keyboard_report_t physical;
    pm_hid_keyboard_report_t generated;
    pm_hid_keyboard_report_t merged;
    bool pending;
} hid_keyboard_layers_t;

typedef struct {
    pm_hid_keyboard_report_t current;
    bool pending;
} hid_keyboard_output_state_t;

#ifdef __cplusplus
extern "C" {
#endif

bool hid_keyboard_normalize_boot(const uint8_t *data,
                                 size_t length,
                                 bool has_report_id,
                                 uint8_t report_id,
                                 pm_hid_keyboard_report_t *out);
bool hid_keyboard_merge_sources(const pm_hid_keyboard_report_t *sources,
                                size_t source_count,
                                pm_hid_keyboard_report_t *out);

void hid_keyboard_layers_init(hid_keyboard_layers_t *state);
bool hid_keyboard_layers_set_physical(hid_keyboard_layers_t *state,
                                      const pm_hid_keyboard_report_t *report);
bool hid_keyboard_layers_set_generated(hid_keyboard_layers_t *state,
                                       const pm_hid_keyboard_report_t *report);
bool hid_keyboard_layers_clear_physical(hid_keyboard_layers_t *state);
bool hid_keyboard_layers_take_merged(hid_keyboard_layers_t *state,
                                     pm_hid_keyboard_report_t *out);

void hid_keyboard_output_init(hid_keyboard_output_state_t *state);
bool hid_keyboard_output_set(hid_keyboard_output_state_t *state,
                             const pm_hid_keyboard_report_t *report);
void hid_keyboard_output_force_neutral(hid_keyboard_output_state_t *state);
bool hid_keyboard_output_take(hid_keyboard_output_state_t *state,
                              pm_hid_keyboard_report_t *out);
void hid_keyboard_output_retry(hid_keyboard_output_state_t *state);

#ifdef __cplusplus
}
#endif

#endif
