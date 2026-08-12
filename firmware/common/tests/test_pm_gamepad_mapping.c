#include "pm_gamepad_mapping.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static bool contains_pair(const pm_gamepad_mapping_t *mapping,
                          uint8_t target, uint16_t source) {
    uint8_t index;
    for (index = 0U; index < mapping->count; ++index) {
        if (mapping->entries[index].target == target &&
            mapping->entries[index].source == source) {
            return true;
        }
    }
    return false;
}

static void set_key(pm_gamepad_physical_t *physical, uint8_t usage) {
    physical->keys[0] = usage;
}

static void make_legacy_default(pm_gamepad_mapping_t *mapping) {
    uint8_t write = 0U;
    pm_gamepad_mapping_defaults(mapping);
    for (uint8_t index = 0U; index < mapping->count; ++index) {
        pm_gamepad_mapping_entry_t entry = mapping->entries[index];
        if (entry.target == PM_GAMEPAD_TARGET_BACK &&
            entry.source == PM_GAMEPAD_SOURCE_KEY_M) {
            continue;
        }
        if (entry.target == PM_GAMEPAD_TARGET_START &&
            entry.source == PM_GAMEPAD_SOURCE_KEY_TAB) {
            entry.target = PM_GAMEPAD_TARGET_BACK;
        }
        mapping->entries[write++] = entry;
    }
    mapping->count = write;
    mapping->sensitivity_q8_8 = 256U;
    mapping->deadzone = 0U;
}

static void test_ids_defaults_and_snapshot_shape(void) {
    pm_gamepad_mapping_t mapping;
    pm_gamepad_mapping_t decoded;
    pm_gamepad_validation_t validation;
    uint8_t encoded[PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE];
    size_t size;

    assert(PM_GAMEPAD_TARGET_A == 1);
    assert(PM_GAMEPAD_TARGET_RS_VECTOR == 26);
    assert(PM_GAMEPAD_SOURCE_KEY_M == 0x0010U);
    assert(PM_GAMEPAD_SOURCE_KEY_W == 0x001AU);
    assert(PM_GAMEPAD_SOURCE_KEY_LEFT_CTRL == 0x00E0U);
    assert(PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1 == 0x0101U);
    assert(PM_GAMEPAD_SOURCE_WHEEL_UP == 0x0201U);
    assert(PM_GAMEPAD_SOURCE_WHEEL_RIGHT == 0x0204U);
    assert(PM_GAMEPAD_SOURCE_MOUSE_XY == 0x0301U);
    assert(PM_GAMEPAD_MAPPING_MAX_ENTRIES == 64);
    assert(PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE == 216);

    pm_gamepad_mapping_defaults(&mapping);
    assert(mapping.revision == 1U);
    assert(mapping.count == 22U);
    assert(mapping.sensitivity_q8_8 == 1280U);
    assert(mapping.deadzone == 0U);
    assert(mapping.curve_q8_8 == 256U);
    assert(mapping.radial_max == 32767U);
    assert(mapping.flags == 0U && mapping.reserved == 0U);
    assert(mapping.inventory_mouse_targets[0] == PM_GAMEPAD_TARGET_A);
    assert(mapping.inventory_mouse_targets[1] == PM_GAMEPAD_TARGET_B);
    assert(pm_gamepad_mapping_validate(&mapping, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_OK);
    assert(validation.duplicate_count == 0U);

    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LS_UP,
                         PM_GAMEPAD_SOURCE_KEY_W));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LS_LEFT,
                         PM_GAMEPAD_SOURCE_KEY_A));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LS_DOWN,
                         PM_GAMEPAD_SOURCE_KEY_S));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LS_RIGHT,
                         PM_GAMEPAD_SOURCE_KEY_D));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_RS_VECTOR,
                         PM_GAMEPAD_SOURCE_MOUSE_XY));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_RT,
                         PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LT,
                         PM_GAMEPAD_SOURCE_MOUSE_BUTTON_2));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_A,
                         PM_GAMEPAD_SOURCE_KEY_SPACE));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_B,
                         PM_GAMEPAD_SOURCE_KEY_LEFT_CTRL));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_X,
                         PM_GAMEPAD_SOURCE_KEY_E));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_Y,
                         PM_GAMEPAD_SOURCE_KEY_R));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LB,
                         PM_GAMEPAD_SOURCE_KEY_Q));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_RB,
                         PM_GAMEPAD_SOURCE_MOUSE_BUTTON_4));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_LS_CLICK,
                         PM_GAMEPAD_SOURCE_KEY_LEFT_SHIFT));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_RS_CLICK,
                         PM_GAMEPAD_SOURCE_MOUSE_BUTTON_3));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_DPAD_UP,
                         PM_GAMEPAD_SOURCE_KEY_ARROW_UP));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_DPAD_DOWN,
                         PM_GAMEPAD_SOURCE_KEY_ARROW_DOWN));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_DPAD_LEFT,
                         PM_GAMEPAD_SOURCE_KEY_ARROW_LEFT));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_DPAD_RIGHT,
                         PM_GAMEPAD_SOURCE_KEY_ARROW_RIGHT));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_BACK,
                         PM_GAMEPAD_SOURCE_KEY_M));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_START,
                         PM_GAMEPAD_SOURCE_KEY_TAB));
    assert(contains_pair(&mapping, PM_GAMEPAD_TARGET_BACK,
                         PM_GAMEPAD_SOURCE_KEY_ESCAPE));
    assert(!contains_pair(&mapping, PM_GAMEPAD_TARGET_BACK,
                          PM_GAMEPAD_SOURCE_KEY_TAB));
    for (uint8_t index = 0U; index < mapping.count; ++index) {
        assert(mapping.entries[index].target != PM_GAMEPAD_TARGET_GUIDE);
    }

    size = pm_gamepad_mapping_encode(&mapping, encoded, sizeof(encoded));
    assert(size == 24U + (size_t)mapping.count * 3U);
    assert(encoded[0] == PM_GAMEPAD_MAPPING_VERSION);
    assert(encoded[1] == 1U && encoded[2] == 0U &&
           encoded[3] == 0U && encoded[4] == 0U);
    assert(encoded[5] == mapping.count);
    memset(&decoded, 0, sizeof(decoded));
    assert(pm_gamepad_mapping_decode(encoded, size, &decoded));
    assert(decoded.revision == mapping.revision);
    assert(decoded.count == mapping.count);
    assert(decoded.entries[20].target == mapping.entries[20].target);
    assert(decoded.entries[20].source == mapping.entries[20].source);
}

static void test_maximum_snapshot_is_exactly_216_bytes(void) {
    pm_gamepad_mapping_t mapping;
    pm_gamepad_mapping_t decoded;
    uint8_t encoded[PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE];
    uint8_t index;

    pm_gamepad_mapping_defaults(&mapping);
    mapping.count = PM_GAMEPAD_MAPPING_MAX_ENTRIES;
    for (index = 0U; index < mapping.count; ++index) {
        mapping.entries[index].target =
            (uint8_t)(PM_GAMEPAD_TARGET_A +
                      (index % PM_GAMEPAD_TARGET_COUNT));
        mapping.entries[index].source = (uint16_t)(0x0004U + index);
    }
    assert(pm_gamepad_mapping_encode(&mapping, encoded, sizeof(encoded)) ==
           PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE);
    assert(pm_gamepad_mapping_decode(encoded, sizeof(encoded), &decoded));
    assert(decoded.count == PM_GAMEPAD_MAPPING_MAX_ENTRIES);
}

static void test_v1_snapshot_migrates_inventory_defaults_in_ram(void) {
    pm_gamepad_mapping_t mapping;
    pm_gamepad_mapping_t decoded;
    uint8_t encoded[PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE];

    pm_gamepad_mapping_defaults(&mapping);
    const size_t size = pm_gamepad_mapping_encode(
        &mapping, encoded, sizeof(encoded));
    assert(size > PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS);
    encoded[0] = PM_GAMEPAD_MAPPING_LEGACY_VERSION;
    assert(pm_gamepad_mapping_decode(
        encoded, size - PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS, &decoded));
    assert(decoded.revision == mapping.revision);
    assert(decoded.inventory_mouse_targets[0] == PM_GAMEPAD_TARGET_A);
    assert(decoded.inventory_mouse_targets[1] == PM_GAMEPAD_TARGET_B);
    for (uint8_t index = 2U;
         index < PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS; ++index) {
        assert(decoded.inventory_mouse_targets[index] == 0U);
    }
}

static void test_only_exact_legacy_defaults_are_upgraded(void) {
    pm_gamepad_mapping_t legacy;
    pm_gamepad_mapping_t previous;
    pm_gamepad_mapping_t customized;

    make_legacy_default(&legacy);
    legacy.revision = 7U;
    assert(legacy.count == 21U);
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&legacy));
    assert(legacy.revision == 8U);
    assert(legacy.count == 22U);
    assert(contains_pair(&legacy, PM_GAMEPAD_TARGET_BACK,
                         PM_GAMEPAD_SOURCE_KEY_M));
    assert(contains_pair(&legacy, PM_GAMEPAD_TARGET_START,
                         PM_GAMEPAD_SOURCE_KEY_TAB));
    assert(!contains_pair(&legacy, PM_GAMEPAD_TARGET_BACK,
                          PM_GAMEPAD_SOURCE_KEY_TAB));
    assert(!pm_gamepad_mapping_upgrade_legacy_defaults(&legacy));

    pm_gamepad_mapping_defaults(&previous);
    previous.revision = 19U;
    previous.sensitivity_q8_8 = 256U;
    previous.deadzone = 0U;
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&previous));
    assert(previous.revision == 20U);
    assert(previous.sensitivity_q8_8 == 1280U);
    assert(previous.deadzone == 0U);

    pm_gamepad_mapping_defaults(&previous);
    previous.revision = 22U;
    previous.entries[0].source = PM_GAMEPAD_SOURCE_KEY_ARROW_UP;
    previous.sensitivity_q8_8 = 4096U;
    previous.deadzone = 0U;
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&previous));
    assert(previous.revision == 23U);
    assert(previous.entries[0].source == PM_GAMEPAD_SOURCE_KEY_ARROW_UP);
    assert(previous.sensitivity_q8_8 == 1280U);
    assert(previous.deadzone == 0U);

    pm_gamepad_mapping_defaults(&previous);
    previous.revision = 20U;
    previous.sensitivity_q8_8 = 1024U;
    previous.deadzone = 3000U;
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&previous));
    assert(previous.revision == 21U);
    assert(previous.sensitivity_q8_8 == 1280U);
    assert(previous.deadzone == 0U);

    pm_gamepad_mapping_defaults(&previous);
    previous.revision = 21U;
    previous.sensitivity_q8_8 = 4096U;
    previous.deadzone = 0U;
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&previous));
    assert(previous.revision == 22U);
    assert(previous.sensitivity_q8_8 == 1280U);
    assert(previous.deadzone == 0U);
    assert(!pm_gamepad_mapping_upgrade_legacy_defaults(&previous));

    pm_gamepad_mapping_defaults(&previous);
    previous.revision = 23U;
    previous.entries[0].source = PM_GAMEPAD_SOURCE_KEY_ARROW_UP;
    previous.sensitivity_q8_8 = 8192U;
    previous.flags = PM_GAMEPAD_TUNING_INVERT_X;
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&previous));
    assert(previous.revision == 24U);
    assert(previous.entries[0].source == PM_GAMEPAD_SOURCE_KEY_ARROW_UP);
    assert(previous.sensitivity_q8_8 == 1280U);
    assert(previous.flags == PM_GAMEPAD_TUNING_INVERT_X);

    pm_gamepad_mapping_defaults(&previous);
    previous.revision = 71U;
    previous.entries[0].source = PM_GAMEPAD_SOURCE_KEY_ARROW_UP;
    previous.sensitivity_q8_8 = 4096U;
    previous.deadzone = 10000U;
    assert(pm_gamepad_mapping_upgrade_legacy_defaults(&previous));
    assert(previous.revision == 72U);
    assert(previous.entries[0].source == PM_GAMEPAD_SOURCE_KEY_ARROW_UP);
    assert(previous.sensitivity_q8_8 == 1280U);
    assert(previous.deadzone == 0U);

    make_legacy_default(&customized);
    customized.entries[0].source = PM_GAMEPAD_SOURCE_KEY_ARROW_UP;
    assert(!pm_gamepad_mapping_upgrade_legacy_defaults(&customized));
    assert(customized.count == 21U);
    assert(contains_pair(&customized, PM_GAMEPAD_TARGET_BACK,
                         PM_GAMEPAD_SOURCE_KEY_TAB));
}

static void test_many_to_many_and_duplicate_add_are_canonical(void) {
    pm_gamepad_mapping_t current;
    pm_gamepad_mapping_t next;
    pm_gamepad_validation_t validation;
    pm_gamepad_physical_t physical = {0};
    pm_gamepad_state_t state;
    uint8_t original_count;

    pm_gamepad_mapping_defaults(&current);
    original_count = current.count;
    next = current;
    next.entries[1] = next.entries[0];
    assert(pm_gamepad_mapping_validate(&next, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_OK);
    assert(validation.duplicate_count == 1U);

    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_X, PM_GAMEPAD_SOURCE_KEY_SPACE,
        &next, &validation));
    assert(next.count == (uint8_t)(original_count + 1U));
    assert(next.revision == current.revision + 1U);

    current = next;
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_KEY_ENTER,
        &next, &validation));
    assert(next.count == (uint8_t)(original_count + 2U));

    current = next;
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_KEY_SPACE,
        &next, &validation));
    assert(next.count == current.count);
    assert(next.revision == current.revision + 1U);
    assert(validation.duplicate_count == 1U);

    set_key(&physical, PM_GAMEPAD_SOURCE_KEY_SPACE);
    pm_gamepad_mapping_apply(&next, &physical, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert((state.buttons2 & PM_GAMEPAD_B2_X) != 0U);

    memset(&physical, 0, sizeof(physical));
    set_key(&physical, PM_GAMEPAD_SOURCE_KEY_ENTER);
    pm_gamepad_mapping_apply(&next, &physical, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) != 0U);
}

static void test_remove_clear_and_reset_operations(void) {
    pm_gamepad_mapping_t current;
    pm_gamepad_mapping_t next;
    pm_gamepad_validation_t validation;

    pm_gamepad_mapping_defaults(&current);
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_REMOVE,
        PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_KEY_SPACE,
        &next, &validation));
    assert(!contains_pair(&next, PM_GAMEPAD_TARGET_A,
                          PM_GAMEPAD_SOURCE_KEY_SPACE));
    current = next;
    assert(!pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_REMOVE,
        PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_KEY_SPACE,
        &next, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_NOT_FOUND);

    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_X, PM_GAMEPAD_SOURCE_KEY_ENTER,
        &next, &validation));
    current = next;
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_CLEAR_TARGET,
        PM_GAMEPAD_TARGET_X, 0U, &next, &validation));
    for (uint8_t index = 0U; index < next.count; ++index) {
        assert(next.entries[index].target != PM_GAMEPAD_TARGET_X);
    }

    current = next;
    current.sensitivity_q8_8 = 1024U;
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_RESET_DEFAULTS,
        0U, 0U, &next, &validation));
    assert(next.revision == current.revision + 1U);
    assert(next.count == 22U);
    assert(next.sensitivity_q8_8 == 1280U);
    assert(next.deadzone == 0U);
    assert(contains_pair(&next, PM_GAMEPAD_TARGET_X,
                         PM_GAMEPAD_SOURCE_KEY_E));
}

static void test_hot_mouse_tuning_mutations(void) {
    pm_gamepad_mapping_t current;
    pm_gamepad_mapping_t next;
    pm_gamepad_validation_t validation;

    pm_gamepad_mapping_defaults(&current);
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_SET_SENSITIVITY,
        0U, 1536U, &next, &validation));
    assert(next.sensitivity_q8_8 == 1536U);
    assert(next.revision == current.revision + 1U);
    current = next;
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_SET_DEADZONE,
        0U, 4500U, &next, &validation));
    assert(next.deadzone == 4500U);
    assert(!pm_gamepad_mapping_mutate(
        &next, next.revision, PM_GAMEPAD_MAPPING_SET_SENSITIVITY,
        1U, 1024U, &current, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_TUNING);
    assert(!pm_gamepad_mapping_mutate(
        &next, next.revision, PM_GAMEPAD_MAPPING_SET_DEADZONE,
        0U, UINT16_MAX, &current, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_TUNING);
}

static void test_replace_target_is_atomic(void) {
    pm_gamepad_mapping_t current;
    pm_gamepad_mapping_t next;
    pm_gamepad_validation_t validation;
    uint8_t start_count = 0U;

    pm_gamepad_mapping_defaults(&current);
    assert(contains_pair(&current, PM_GAMEPAD_TARGET_START,
                         PM_GAMEPAD_SOURCE_KEY_TAB));
    assert(contains_pair(&current, PM_GAMEPAD_TARGET_BACK,
                         PM_GAMEPAD_SOURCE_KEY_ESCAPE));
    assert(pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_REPLACE_TARGET,
        PM_GAMEPAD_TARGET_START, PM_GAMEPAD_SOURCE_KEY_ENTER,
        &next, &validation));
    for (uint8_t index = 0U; index < next.count; ++index) {
        if (next.entries[index].target == PM_GAMEPAD_TARGET_START) {
            ++start_count;
            assert(next.entries[index].source == PM_GAMEPAD_SOURCE_KEY_ENTER);
        }
    }
    assert(start_count == 1U);
    assert(next.revision == current.revision + 1U);
}

static void test_socd_triggers_modifiers_wheel_and_tuning(void) {
    pm_gamepad_mapping_t mapping;
    pm_gamepad_mapping_t next;
    pm_gamepad_validation_t validation;
    pm_gamepad_physical_t physical = {0};
    pm_gamepad_state_t state;

    pm_gamepad_mapping_defaults(&mapping);
    physical.keys[0] = PM_GAMEPAD_SOURCE_KEY_W;
    physical.keys[1] = PM_GAMEPAD_SOURCE_KEY_S;
    physical.keys[2] = PM_GAMEPAD_SOURCE_KEY_A;
    physical.keys[3] = PM_GAMEPAD_SOURCE_KEY_D;
    physical.keys[4] = PM_GAMEPAD_SOURCE_KEY_ARROW_UP;
    physical.keys[5] = PM_GAMEPAD_SOURCE_KEY_ARROW_DOWN;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.left_x == 0 && state.left_y == 0);
    assert((state.buttons1 & (PM_GAMEPAD_B1_DPAD_UP |
                              PM_GAMEPAD_B1_DPAD_DOWN)) == 0U);

    memset(&physical, 0, sizeof(physical));
    physical.mouse_buttons = 0x03U;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.left_trigger == 255U);
    assert(state.right_trigger == 255U);

    memset(&physical, 0, sizeof(physical));
    physical.modifiers = 0x01U;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_B) != 0U);
    physical.modifiers = 0x10U;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_B) == 0U);

    assert(pm_gamepad_mapping_mutate(
        &mapping, mapping.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_WHEEL_UP,
        &next, &validation));
    memset(&physical, 0, sizeof(physical));
    physical.wheel_vertical = 1;
    pm_gamepad_mapping_apply(&next, &physical, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    physical.wheel_vertical = 0;
    pm_gamepad_mapping_apply(&next, &physical, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) == 0U);

    memset(&physical, 0, sizeof(physical));
    mapping.sensitivity_q8_8 = 256U;
    mapping.deadzone = 0U;
    physical.mouse_x = 10;
    physical.mouse_y = -20;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x == 2560);
    assert(state.right_y == 5120);
    mapping.sensitivity_q8_8 = 128U;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x == 1280);
    assert(state.right_y == 2560);
    mapping.flags = PM_GAMEPAD_TUNING_INVERT_X |
                    PM_GAMEPAD_TUNING_INVERT_Y;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x == -1280);
    assert(state.right_y == -2560);

    mapping.flags = 0U;
    mapping.sensitivity_q8_8 = 256U;
    mapping.deadzone = 1000U;
    physical.mouse_x = 1;
    physical.mouse_y = 0;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x >= 1000 && state.right_x < 1300);
    mapping.deadzone = 0U;
    mapping.curve_q8_8 = PM_GAMEPAD_CURVE_MAX;
    physical.mouse_x = 10;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x > 0 && state.right_x < 2560);
    mapping.curve_q8_8 = PM_GAMEPAD_CURVE_MIN;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x > 2560 && state.right_x <= mapping.radial_max);

    pm_gamepad_mapping_defaults(&mapping);
    physical.mouse_x = 1;
    physical.mouse_y = 0;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x == 1280);
    assert(state.right_y == 0);
    physical.mouse_x = 2;
    pm_gamepad_mapping_apply(&mapping, &physical, &state);
    assert(state.right_x == 2560);
    assert(state.right_y == 0);
}

static void test_validation_mutation_rejection_and_previous_preservation(void) {
    pm_gamepad_mapping_t current;
    pm_gamepad_mapping_t next;
    pm_gamepad_mapping_t sentinel;
    pm_gamepad_validation_t validation;
    uint8_t encoded[PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE];
    size_t size;

    pm_gamepad_mapping_defaults(&current);
    memset(&sentinel, 0xA5, sizeof(sentinel));
    next = sentinel;
    assert(!pm_gamepad_mapping_mutate(
        &current, current.revision + 1U, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_KEY_ENTER,
        &next, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_STALE_REVISION);
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);

    assert(!pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        0U, PM_GAMEPAD_SOURCE_KEY_ENTER, &next, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_TARGET);
    assert(!pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_A, 0x0401U, &next, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_SOURCE);

    pm_gamepad_mapping_defaults(&current);
    current.count = PM_GAMEPAD_MAPPING_MAX_ENTRIES;
    for (uint8_t index = 0U; index < current.count; ++index) {
        current.entries[index].target = PM_GAMEPAD_TARGET_A;
        current.entries[index].source = (uint16_t)(0x0004U + index);
    }
    next = sentinel;
    assert(!pm_gamepad_mapping_mutate(
        &current, current.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_B, 0x0044U, &next, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_COUNT);
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);

    current.count = PM_GAMEPAD_MAPPING_MAX_ENTRIES + 1U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));
    assert(validation.error == PM_GAMEPAD_VALIDATION_COUNT);
    pm_gamepad_mapping_defaults(&current);
    current.sensitivity_q8_8 = PM_GAMEPAD_SENSITIVITY_MIN - 1U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));
    current.sensitivity_q8_8 = PM_GAMEPAD_SENSITIVITY_MAX + 1U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));
    pm_gamepad_mapping_defaults(&current);
    current.curve_q8_8 = PM_GAMEPAD_CURVE_MIN - 1U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));
    current.curve_q8_8 = PM_GAMEPAD_CURVE_MAX + 1U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));
    pm_gamepad_mapping_defaults(&current);
    current.deadzone = current.radial_max + 1U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));
    pm_gamepad_mapping_defaults(&current);
    current.flags = 0x80U;
    assert(!pm_gamepad_mapping_validate(&current, &validation));

    pm_gamepad_mapping_defaults(&current);
    size = pm_gamepad_mapping_encode(&current, encoded, sizeof(encoded));
    assert(size > 0U);
    next = sentinel;
    encoded[0] = (uint8_t)(PM_GAMEPAD_MAPPING_VERSION + 1U);
    assert(!pm_gamepad_mapping_decode(encoded, size, &next));
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);

    assert(pm_gamepad_mapping_encode(&current, encoded, sizeof(encoded)) == size);
    encoded[5] = PM_GAMEPAD_MAPPING_MAX_ENTRIES + 1U;
    assert(!pm_gamepad_mapping_decode(encoded, size, &next));
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);

    assert(pm_gamepad_mapping_encode(&current, encoded, sizeof(encoded)) == size);
    encoded[6] = 0U;
    assert(!pm_gamepad_mapping_decode(encoded, size, &next));
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);

    assert(pm_gamepad_mapping_encode(&current, encoded, sizeof(encoded)) == size);
    encoded[7] = 0x01U;
    encoded[8] = 0x04U;
    assert(!pm_gamepad_mapping_decode(encoded, size, &next));
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);
    assert(!pm_gamepad_mapping_decode(encoded, size - 1U, &next));
    assert(memcmp(&next, &sentinel, sizeof(next)) == 0);
}

static void test_inventory_mouse_layer_is_independent_and_mutable(void) {
    pm_gamepad_mapping_t mapping;
    pm_gamepad_mapping_t next;
    pm_gamepad_validation_t validation;
    pm_gamepad_state_t state;

    pm_gamepad_mapping_defaults(&mapping);
    pm_gamepad_mapping_apply_inventory_mouse(&mapping, 0x03U, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert((state.buttons2 & PM_GAMEPAD_B2_B) != 0U);
    assert(state.left_trigger == 0U && state.right_trigger == 0U);

    assert(pm_gamepad_mapping_mutate(
        &mapping, mapping.revision,
        PM_GAMEPAD_MAPPING_SET_INVENTORY_MOUSE,
        PM_GAMEPAD_TARGET_X, PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1,
        &next, &validation));
    pm_gamepad_mapping_apply_inventory_mouse(&next, 0x01U, &state);
    assert((state.buttons2 & PM_GAMEPAD_B2_X) != 0U);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) == 0U);
    /* Gameplay remains RT on the same physical left button. */
    pm_gamepad_physical_t physical = {0};
    physical.mouse_buttons = 0x01U;
    pm_gamepad_mapping_apply(&next, &physical, &state);
    assert(state.right_trigger == UINT8_MAX);
    assert((state.buttons2 & PM_GAMEPAD_B2_X) == 0U);

    mapping = next;
    assert(pm_gamepad_mapping_mutate(
        &mapping, mapping.revision,
        PM_GAMEPAD_MAPPING_SET_INVENTORY_MOUSE,
        0U, PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1,
        &next, &validation));
    pm_gamepad_mapping_apply_inventory_mouse(&next, 0x01U, &state);
    assert(pm_gamepad_is_neutral(&state));

    mapping = next;
    assert(pm_gamepad_mapping_mutate(
        &mapping, mapping.revision,
        PM_GAMEPAD_MAPPING_RESET_INVENTORY_MOUSE, 0U, 0U,
        &next, &validation));
    assert(next.inventory_mouse_targets[0] == PM_GAMEPAD_TARGET_A);
    assert(next.inventory_mouse_targets[1] == PM_GAMEPAD_TARGET_B);
}

int main(void) {
    test_ids_defaults_and_snapshot_shape();
    test_maximum_snapshot_is_exactly_216_bytes();
    test_v1_snapshot_migrates_inventory_defaults_in_ram();
    test_only_exact_legacy_defaults_are_upgraded();
    test_many_to_many_and_duplicate_add_are_canonical();
    test_remove_clear_and_reset_operations();
    test_hot_mouse_tuning_mutations();
    test_replace_target_is_atomic();
    test_socd_triggers_modifiers_wheel_and_tuning();
    test_validation_mutation_rejection_and_previous_preservation();
    test_inventory_mouse_layer_is_independent_and_mutable();
    return 0;
}
