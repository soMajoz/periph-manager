#include "pm_gamepad_mapping.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    PM_GAMEPAD_SNAPSHOT_HEADER_SIZE = 6,
    PM_GAMEPAD_SNAPSHOT_ENTRY_SIZE = 3,
    PM_GAMEPAD_LEGACY_TUNING_SIZE = 10,
    PM_GAMEPAD_SNAPSHOT_TUNING_SIZE =
        PM_GAMEPAD_LEGACY_TUNING_SIZE + PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS,
    /* Native Apex mouse sensitivity in Q8.8.  The translator converts this
     * angular scale into the fixed 500 deg/s ALC look profile. */
    PM_GAMEPAD_DEFAULT_SENSITIVITY_Q8_8 = 1280,
    PM_GAMEPAD_DEFAULT_DEADZONE = 0,
    PM_GAMEPAD_DEFAULT_CURVE_Q8_8 = 256,
    PM_GAMEPAD_DEFAULT_RADIAL_MAX = 32767,
    PM_GAMEPAD_PREVIOUS_SENSITIVITY_Q8_8 = 256,
    PM_GAMEPAD_PREVIOUS_DEADZONE = 0,
    PM_GAMEPAD_INTERMEDIATE_SENSITIVITY_Q8_8 = 1024,
    PM_GAMEPAD_INTERMEDIATE_DEADZONE = 3000,
    PM_GAMEPAD_LAST_AUTOMATIC_SENSITIVITY_Q8_8 = 4096,
    PM_GAMEPAD_LAST_AUTOMATIC_DEADZONE = 10000,
    PM_GAMEPAD_LAST_LINEAR_SENSITIVITY_Q8_8 = 4096,
    PM_GAMEPAD_LAST_LINEAR_DEADZONE = 0,
    PM_GAMEPAD_LAST_DIRECT_SENSITIVITY_Q8_8 = 8192,
};

static const pm_gamepad_mapping_entry_t DEFAULT_ENTRIES[] = {
    {PM_GAMEPAD_TARGET_LS_UP, PM_GAMEPAD_SOURCE_KEY_W},
    {PM_GAMEPAD_TARGET_LS_LEFT, PM_GAMEPAD_SOURCE_KEY_A},
    {PM_GAMEPAD_TARGET_LS_DOWN, PM_GAMEPAD_SOURCE_KEY_S},
    {PM_GAMEPAD_TARGET_LS_RIGHT, PM_GAMEPAD_SOURCE_KEY_D},
    {PM_GAMEPAD_TARGET_RS_VECTOR, PM_GAMEPAD_SOURCE_MOUSE_XY},
    {PM_GAMEPAD_TARGET_RT, PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1},
    {PM_GAMEPAD_TARGET_LT, PM_GAMEPAD_SOURCE_MOUSE_BUTTON_2},
    {PM_GAMEPAD_TARGET_A, PM_GAMEPAD_SOURCE_KEY_SPACE},
    {PM_GAMEPAD_TARGET_B, PM_GAMEPAD_SOURCE_KEY_LEFT_CTRL},
    {PM_GAMEPAD_TARGET_X, PM_GAMEPAD_SOURCE_KEY_E},
    {PM_GAMEPAD_TARGET_Y, PM_GAMEPAD_SOURCE_KEY_R},
    {PM_GAMEPAD_TARGET_LB, PM_GAMEPAD_SOURCE_KEY_Q},
    {PM_GAMEPAD_TARGET_RB, PM_GAMEPAD_SOURCE_MOUSE_BUTTON_4},
    {PM_GAMEPAD_TARGET_LS_CLICK, PM_GAMEPAD_SOURCE_KEY_LEFT_SHIFT},
    {PM_GAMEPAD_TARGET_RS_CLICK, PM_GAMEPAD_SOURCE_MOUSE_BUTTON_3},
    {PM_GAMEPAD_TARGET_DPAD_UP, PM_GAMEPAD_SOURCE_KEY_ARROW_UP},
    {PM_GAMEPAD_TARGET_DPAD_DOWN, PM_GAMEPAD_SOURCE_KEY_ARROW_DOWN},
    {PM_GAMEPAD_TARGET_DPAD_LEFT, PM_GAMEPAD_SOURCE_KEY_ARROW_LEFT},
    {PM_GAMEPAD_TARGET_DPAD_RIGHT, PM_GAMEPAD_SOURCE_KEY_ARROW_RIGHT},
    {PM_GAMEPAD_TARGET_BACK, PM_GAMEPAD_SOURCE_KEY_M},
    {PM_GAMEPAD_TARGET_START, PM_GAMEPAD_SOURCE_KEY_TAB},
    {PM_GAMEPAD_TARGET_BACK, PM_GAMEPAD_SOURCE_KEY_ESCAPE},
};

_Static_assert(sizeof(DEFAULT_ENTRIES) / sizeof(DEFAULT_ENTRIES[0]) == 22U,
               "approved default mapping must remain complete");
_Static_assert(PM_GAMEPAD_SNAPSHOT_HEADER_SIZE +
                   PM_GAMEPAD_MAPPING_MAX_ENTRIES *
                       PM_GAMEPAD_SNAPSHOT_ENTRY_SIZE +
                   PM_GAMEPAD_SNAPSHOT_TUNING_SIZE ==
                   PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE,
               "maximum snapshot shape must remain 216 bytes");

static void inventory_mouse_defaults(pm_gamepad_mapping_t *mapping) {
    memset(mapping->inventory_mouse_targets, 0,
           sizeof(mapping->inventory_mouse_targets));
    mapping->inventory_mouse_targets[0] = PM_GAMEPAD_TARGET_A;
    mapping->inventory_mouse_targets[1] = PM_GAMEPAD_TARGET_B;
}

static void validation_set(pm_gamepad_validation_t *result,
                           pm_gamepad_validation_error_t error,
                           uint16_t duplicate_count) {
    if (result != NULL) {
        result->error = error;
        result->duplicate_count = duplicate_count;
    }
}

static bool target_valid(uint8_t target) {
    return target >= PM_GAMEPAD_TARGET_A &&
           target <= PM_GAMEPAD_TARGET_RS_VECTOR;
}

static bool source_valid(uint16_t source) {
    if (source >= 0x0004U && source <= 0x00E7U) {
        return true;
    }
    if (source >= 0x0101U && source <= 0x0108U) {
        return true;
    }
    return (source >= PM_GAMEPAD_SOURCE_WHEEL_UP &&
            source <= PM_GAMEPAD_SOURCE_WHEEL_RIGHT) ||
           source == PM_GAMEPAD_SOURCE_MOUSE_XY;
}

static bool tuning_valid(const pm_gamepad_mapping_t *mapping) {
    return mapping->sensitivity_q8_8 >= PM_GAMEPAD_SENSITIVITY_MIN &&
           mapping->sensitivity_q8_8 <= PM_GAMEPAD_SENSITIVITY_MAX &&
           mapping->curve_q8_8 >= PM_GAMEPAD_CURVE_MIN &&
           mapping->curve_q8_8 <= PM_GAMEPAD_CURVE_MAX &&
           mapping->radial_max != 0U &&
           mapping->radial_max <= (uint16_t)INT16_MAX &&
           mapping->deadzone <= mapping->radial_max;
}

static void write_u16_le(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)(value & 0xFFU);
    bytes[1] = (uint8_t)(value >> 8U);
}

static uint16_t read_u16_le(const uint8_t *bytes) {
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8U);
}

static void write_u32_le(uint8_t *bytes, uint32_t value) {
    bytes[0] = (uint8_t)(value & 0xFFU);
    bytes[1] = (uint8_t)((value >> 8U) & 0xFFU);
    bytes[2] = (uint8_t)((value >> 16U) & 0xFFU);
    bytes[3] = (uint8_t)(value >> 24U);
}

static uint32_t read_u32_le(const uint8_t *bytes) {
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8U) |
           ((uint32_t)bytes[2] << 16U) |
           ((uint32_t)bytes[3] << 24U);
}

static uint64_t integer_sqrt(uint64_t value) {
    uint64_t result = 0U;
    uint64_t bit = UINT64_C(1) << 62U;

    while (bit > value) {
        bit >>= 2U;
    }
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1U) + bit;
        } else {
            result >>= 1U;
        }
        bit >>= 2U;
    }
    return result;
}

static int16_t clamp_i64_to_i16(int64_t value) {
    if (value > INT16_MAX) {
        return INT16_MAX;
    }
    if (value < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)value;
}

static bool keyboard_source_active(const pm_gamepad_physical_t *physical,
                                   uint8_t usage) {
    uint8_t index;

    if (usage >= 0xE0U && usage <= 0xE7U) {
        return (physical->modifiers &
                (uint8_t)(1U << (usage - 0xE0U))) != 0U;
    }
    for (index = 0U; index < PM_GAMEPAD_PHYSICAL_KEY_SLOTS; ++index) {
        if (physical->keys[index] == usage) {
            return true;
        }
    }
    return false;
}

static bool source_active(const pm_gamepad_physical_t *physical,
                          uint16_t source) {
    if (source <= 0x00FFU) {
        return keyboard_source_active(physical, (uint8_t)source);
    }
    if (source >= 0x0101U && source <= 0x0108U) {
        return (physical->mouse_buttons &
                (uint8_t)(1U << (source - 0x0101U))) != 0U;
    }
    switch (source) {
    case PM_GAMEPAD_SOURCE_WHEEL_UP:
        return physical->wheel_vertical > 0;
    case PM_GAMEPAD_SOURCE_WHEEL_DOWN:
        return physical->wheel_vertical < 0;
    case PM_GAMEPAD_SOURCE_WHEEL_LEFT:
        return physical->wheel_horizontal < 0;
    case PM_GAMEPAD_SOURCE_WHEEL_RIGHT:
        return physical->wheel_horizontal > 0;
    case PM_GAMEPAD_SOURCE_MOUSE_XY:
        return physical->mouse_x != 0 || physical->mouse_y != 0;
    default:
        return false;
    }
}

static int16_t digital_axis(bool negative, bool positive) {
    if (negative == positive) {
        return 0;
    }
    return positive ? INT16_MAX : (int16_t)-INT16_MAX;
}

static void scale_vector_to_magnitude(int64_t x, int64_t y,
                                      uint32_t magnitude,
                                      int16_t *out_x, int16_t *out_y) {
    const uint64_t current = integer_sqrt(
        (uint64_t)(x * x) + (uint64_t)(y * y));

    if (current == 0U || magnitude == 0U) {
        *out_x = 0;
        *out_y = 0;
        return;
    }
    *out_x = clamp_i64_to_i16((x * (int64_t)magnitude) /
                              (int64_t)current);
    *out_y = clamp_i64_to_i16((y * (int64_t)magnitude) /
                              (int64_t)current);
}

static void tuned_mouse_vector(const pm_gamepad_mapping_t *mapping,
                               const pm_gamepad_physical_t *physical,
                               int16_t *out_x, int16_t *out_y) {
    /* The observed Xbox path uses the same sign as HID for horizontal look,
     * but the opposite sign for vertical look. Keep this base orientation in
     * one place so physical look and generated mouse deltas agree. */
    int64_t x = (int64_t)physical->mouse_x * mapping->sensitivity_q8_8;
    int64_t y = -(int64_t)physical->mouse_y * mapping->sensitivity_q8_8;
    const uint32_t radial = mapping->radial_max;
    uint64_t magnitude;
    uint32_t curved;

    if ((mapping->flags & PM_GAMEPAD_TUNING_INVERT_X) != 0U) {
        x = -x;
    }
    if ((mapping->flags & PM_GAMEPAD_TUNING_INVERT_Y) != 0U) {
        y = -y;
    }
    magnitude = integer_sqrt((uint64_t)(x * x) + (uint64_t)(y * y));
    if (magnitude == 0U) {
        *out_x = 0;
        *out_y = 0;
        return;
    }
    if (magnitude > radial) {
        magnitude = radial;
    }

    curved = (uint32_t)magnitude;
    if (mapping->curve_q8_8 > 256U) {
        const uint32_t weight = mapping->curve_q8_8 - 256U;
        const uint32_t quadratic =
            (uint32_t)((magnitude * magnitude) / radial);
        curved = (uint32_t)(((uint64_t)curved * (256U - weight) +
                             (uint64_t)quadratic * weight) /
                            256U);
    } else if (mapping->curve_q8_8 < 256U) {
        const uint32_t weight =
            (uint32_t)(((256U - mapping->curve_q8_8) * 256U) /
                       (256U - PM_GAMEPAD_CURVE_MIN));
        const uint32_t root =
            (uint32_t)integer_sqrt(magnitude * radial);
        curved = (uint32_t)(((uint64_t)curved * (256U - weight) +
                             (uint64_t)root * weight) /
                            256U);
    }
    if (curved > radial) {
        curved = radial;
    }
    if (curved != 0U && mapping->deadzone != 0U) {
        curved = mapping->deadzone +
                 (uint32_t)(((uint64_t)curved *
                             (radial - mapping->deadzone)) /
                            radial);
    }
    scale_vector_to_magnitude(x, y, curved, out_x, out_y);
}

void pm_gamepad_mapping_defaults(pm_gamepad_mapping_t *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->revision = 1U;
    out->count = (uint8_t)(sizeof(DEFAULT_ENTRIES) /
                           sizeof(DEFAULT_ENTRIES[0]));
    memcpy(out->entries, DEFAULT_ENTRIES, sizeof(DEFAULT_ENTRIES));
    out->sensitivity_q8_8 = PM_GAMEPAD_DEFAULT_SENSITIVITY_Q8_8;
    out->deadzone = PM_GAMEPAD_DEFAULT_DEADZONE;
    out->curve_q8_8 = PM_GAMEPAD_DEFAULT_CURVE_Q8_8;
    out->radial_max = PM_GAMEPAD_DEFAULT_RADIAL_MAX;
    inventory_mouse_defaults(out);
}

static bool same_factory_mapping(const pm_gamepad_mapping_t *left,
                                 const pm_gamepad_mapping_t *right) {
    if (left->count != right->count ||
        left->sensitivity_q8_8 != right->sensitivity_q8_8 ||
        left->deadzone != right->deadzone ||
        left->curve_q8_8 != right->curve_q8_8 ||
        left->radial_max != right->radial_max ||
        left->flags != right->flags ||
        left->reserved != right->reserved ||
        memcmp(left->inventory_mouse_targets,
               right->inventory_mouse_targets,
               sizeof(left->inventory_mouse_targets)) != 0) {
        return false;
    }
    for (uint8_t index = 0U; index < right->count; ++index) {
        if (left->entries[index].target != right->entries[index].target ||
            left->entries[index].source != right->entries[index].source) {
            return false;
        }
    }
    return true;
}

bool pm_gamepad_mapping_upgrade_legacy_defaults(pm_gamepad_mapping_t *mapping) {
    pm_gamepad_mapping_t previous;
    pm_gamepad_mapping_t intermediate;
    pm_gamepad_mapping_t legacy;
    uint8_t write = 0U;

    if (mapping == NULL || mapping->revision == UINT32_MAX) {
        return false;
    }
    /* 8192 was the final direct-delta 32x preset. Its numeric value has no
     * valid meaning after sensitivity became native Apex sensitivity, so
     * migrate it even when the user customized bindings or axis inversion. */
    if (mapping->sensitivity_q8_8 ==
        PM_GAMEPAD_LAST_DIRECT_SENSITIVITY_Q8_8) {
        mapping->sensitivity_q8_8 = PM_GAMEPAD_DEFAULT_SENSITIVITY_Q8_8;
        ++mapping->revision;
        return true;
    }
    pm_gamepad_mapping_defaults(&previous);
    previous.revision = mapping->revision;
    previous.sensitivity_q8_8 = PM_GAMEPAD_PREVIOUS_SENSITIVITY_Q8_8;
    previous.deadzone = PM_GAMEPAD_PREVIOUS_DEADZONE;

    intermediate = previous;
    intermediate.sensitivity_q8_8 =
        PM_GAMEPAD_INTERMEDIATE_SENSITIVITY_Q8_8;
    intermediate.deadzone = PM_GAMEPAD_INTERMEDIATE_DEADZONE;

    /* Preserve customized bindings while replacing only the two exact
     * response presets shipped during field testing. */
    if (((mapping->sensitivity_q8_8 ==
              PM_GAMEPAD_LAST_AUTOMATIC_SENSITIVITY_Q8_8 &&
          mapping->deadzone == PM_GAMEPAD_LAST_AUTOMATIC_DEADZONE) ||
         (mapping->sensitivity_q8_8 ==
              PM_GAMEPAD_LAST_LINEAR_SENSITIVITY_Q8_8 &&
          mapping->deadzone == PM_GAMEPAD_LAST_LINEAR_DEADZONE)) &&
        mapping->curve_q8_8 == PM_GAMEPAD_DEFAULT_CURVE_Q8_8 &&
        mapping->radial_max == PM_GAMEPAD_DEFAULT_RADIAL_MAX &&
        mapping->flags == 0U && mapping->reserved == 0U) {
        mapping->sensitivity_q8_8 = PM_GAMEPAD_DEFAULT_SENSITIVITY_Q8_8;
        mapping->deadzone = PM_GAMEPAD_DEFAULT_DEADZONE;
        ++mapping->revision;
        return true;
    }

    /* Upgrade the exact 22-entry factory map shipped before mouse-look
     * tuning.  Any customized entry or tuning value keeps the user's map. */
    if (same_factory_mapping(mapping, &previous) ||
        same_factory_mapping(mapping, &intermediate)) {
        const uint32_t next_revision = mapping->revision + 1U;
        pm_gamepad_mapping_defaults(mapping);
        mapping->revision = next_revision;
        return true;
    }

    legacy = previous;
    for (uint8_t index = 0U; index < legacy.count; ++index) {
        pm_gamepad_mapping_entry_t entry = legacy.entries[index];
        if (entry.target == PM_GAMEPAD_TARGET_BACK &&
            entry.source == PM_GAMEPAD_SOURCE_KEY_M) {
            continue;
        }
        if (entry.target == PM_GAMEPAD_TARGET_START &&
            entry.source == PM_GAMEPAD_SOURCE_KEY_TAB) {
            entry.target = PM_GAMEPAD_TARGET_BACK;
        }
        legacy.entries[write++] = entry;
    }
    legacy.count = write;
    legacy.revision = mapping->revision;

    if (!same_factory_mapping(mapping, &legacy)) {
        return false;
    }
    const uint32_t next_revision = mapping->revision + 1U;
    pm_gamepad_mapping_defaults(mapping);
    mapping->revision = next_revision;
    return true;
}

bool pm_gamepad_mapping_validate(const pm_gamepad_mapping_t *mapping,
                                 pm_gamepad_validation_t *result) {
    uint16_t duplicates = 0U;
    uint8_t left;

    validation_set(result, PM_GAMEPAD_VALIDATION_OK, 0U);
    if (mapping == NULL) {
        validation_set(result, PM_GAMEPAD_VALIDATION_NULL, 0U);
        return false;
    }
    if (mapping->count > PM_GAMEPAD_MAPPING_MAX_ENTRIES) {
        validation_set(result, PM_GAMEPAD_VALIDATION_COUNT, 0U);
        return false;
    }
    for (left = 0U; left < mapping->count; ++left) {
        uint8_t right;
        if (!target_valid(mapping->entries[left].target)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TARGET, duplicates);
            return false;
        }
        if (!source_valid(mapping->entries[left].source)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_SOURCE, duplicates);
            return false;
        }
        for (right = (uint8_t)(left + 1U); right < mapping->count; ++right) {
            if (mapping->entries[left].target ==
                    mapping->entries[right].target &&
                mapping->entries[left].source ==
                    mapping->entries[right].source) {
                ++duplicates;
            }
        }
    }
    if (!tuning_valid(mapping)) {
        validation_set(result, PM_GAMEPAD_VALIDATION_TUNING, duplicates);
        return false;
    }
    if ((mapping->flags &
         (uint8_t)~PM_GAMEPAD_TUNING_VALID_FLAGS) != 0U ||
        mapping->reserved != 0U) {
        validation_set(result, PM_GAMEPAD_VALIDATION_FLAGS, duplicates);
        return false;
    }
    for (uint8_t button = 0U;
         button < PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS; ++button) {
        const uint8_t target = mapping->inventory_mouse_targets[button];
        if (target != 0U && !target_valid(target)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TARGET, duplicates);
            return false;
        }
    }
    validation_set(result, PM_GAMEPAD_VALIDATION_OK, duplicates);
    return true;
}

bool pm_gamepad_mapping_mutate(const pm_gamepad_mapping_t *current,
                               uint32_t expected_revision,
                               uint8_t operation, uint8_t target,
                               uint16_t source,
                               pm_gamepad_mapping_t *next,
                               pm_gamepad_validation_t *result) {
    pm_gamepad_mapping_t candidate;
    pm_gamepad_validation_t current_validation;
    bool duplicate_attempt = false;
    uint8_t index;

    validation_set(result, PM_GAMEPAD_VALIDATION_OK, 0U);
    if (current == NULL || next == NULL) {
        validation_set(result, PM_GAMEPAD_VALIDATION_NULL, 0U);
        return false;
    }
    if (!pm_gamepad_mapping_validate(current, &current_validation)) {
        validation_set(result, current_validation.error,
                       current_validation.duplicate_count);
        return false;
    }
    if (current->revision != expected_revision) {
        validation_set(result, PM_GAMEPAD_VALIDATION_STALE_REVISION,
                       current_validation.duplicate_count);
        return false;
    }
    if (current->revision == UINT32_MAX) {
        validation_set(result, PM_GAMEPAD_VALIDATION_REVISION_OVERFLOW,
                       current_validation.duplicate_count);
        return false;
    }

    candidate = *current;
    switch (operation) {
    case PM_GAMEPAD_MAPPING_ADD:
        if (!target_valid(target)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TARGET, 0U);
            return false;
        }
        if (!source_valid(source)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_SOURCE, 0U);
            return false;
        }
        for (index = 0U; index < candidate.count; ++index) {
            if (candidate.entries[index].target == target &&
                candidate.entries[index].source == source) {
                duplicate_attempt = true;
                break;
            }
        }
        if (!duplicate_attempt) {
            if (candidate.count == PM_GAMEPAD_MAPPING_MAX_ENTRIES) {
                validation_set(result, PM_GAMEPAD_VALIDATION_COUNT, 0U);
                return false;
            }
            candidate.entries[candidate.count].target = target;
            candidate.entries[candidate.count].source = source;
            ++candidate.count;
        }
        break;
    case PM_GAMEPAD_MAPPING_REMOVE: {
        uint8_t write = 0U;
        bool found = false;
        if (!target_valid(target)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TARGET, 0U);
            return false;
        }
        if (!source_valid(source)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_SOURCE, 0U);
            return false;
        }
        for (index = 0U; index < candidate.count; ++index) {
            if (candidate.entries[index].target == target &&
                candidate.entries[index].source == source) {
                found = true;
            } else {
                candidate.entries[write++] = candidate.entries[index];
            }
        }
        if (!found) {
            validation_set(result, PM_GAMEPAD_VALIDATION_NOT_FOUND, 0U);
            return false;
        }
        candidate.count = write;
        break;
    }
    case PM_GAMEPAD_MAPPING_CLEAR_TARGET: {
        uint8_t write = 0U;
        if (!target_valid(target)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TARGET, 0U);
            return false;
        }
        for (index = 0U; index < candidate.count; ++index) {
            if (candidate.entries[index].target != target) {
                candidate.entries[write++] = candidate.entries[index];
            }
        }
        candidate.count = write;
        break;
    }
    case PM_GAMEPAD_MAPPING_RESET_DEFAULTS:
        pm_gamepad_mapping_defaults(&candidate);
        break;
    case PM_GAMEPAD_MAPPING_SET_SENSITIVITY:
        if (target != 0U || source < PM_GAMEPAD_SENSITIVITY_MIN ||
            source > PM_GAMEPAD_SENSITIVITY_MAX) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TUNING, 0U);
            return false;
        }
        candidate.sensitivity_q8_8 = source;
        break;
    case PM_GAMEPAD_MAPPING_SET_DEADZONE:
        if (target != 0U || source > candidate.radial_max) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TUNING, 0U);
            return false;
        }
        candidate.deadzone = source;
        break;
    case PM_GAMEPAD_MAPPING_REPLACE_TARGET: {
        uint8_t write = 0U;
        if (!target_valid(target)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_TARGET, 0U);
            return false;
        }
        if (!source_valid(source)) {
            validation_set(result, PM_GAMEPAD_VALIDATION_SOURCE, 0U);
            return false;
        }
        for (index = 0U; index < candidate.count; ++index) {
            if (candidate.entries[index].target != target) {
                candidate.entries[write++] = candidate.entries[index];
            }
        }
        if (write == PM_GAMEPAD_MAPPING_MAX_ENTRIES) {
            validation_set(result, PM_GAMEPAD_VALIDATION_COUNT, 0U);
            return false;
        }
        candidate.entries[write].target = target;
        candidate.entries[write].source = source;
        candidate.count = (uint8_t)(write + 1U);
        break;
    }
    case PM_GAMEPAD_MAPPING_SET_INVENTORY_MOUSE:
        if (source < PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1 ||
            source >= PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1 +
                          PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS ||
            (target != 0U && !target_valid(target))) {
            validation_set(result, PM_GAMEPAD_VALIDATION_SOURCE, 0U);
            return false;
        }
        candidate.inventory_mouse_targets[
            source - PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1] = target;
        break;
    case PM_GAMEPAD_MAPPING_RESET_INVENTORY_MOUSE:
        if (target != 0U || source != 0U) {
            validation_set(result, PM_GAMEPAD_VALIDATION_OPERATION, 0U);
            return false;
        }
        inventory_mouse_defaults(&candidate);
        break;
    default:
        validation_set(result, PM_GAMEPAD_VALIDATION_OPERATION, 0U);
        return false;
    }

    candidate.revision = current->revision + 1U;
    if (!pm_gamepad_mapping_validate(&candidate, result)) {
        return false;
    }
    if (duplicate_attempt && result != NULL) {
        ++result->duplicate_count;
    }
    *next = candidate;
    return true;
}

size_t pm_gamepad_mapping_encode(const pm_gamepad_mapping_t *mapping,
                                 uint8_t *bytes, size_t capacity) {
    pm_gamepad_validation_t validation;
    size_t offset;
    size_t required;
    uint8_t index;

    if (mapping == NULL || bytes == NULL ||
        !pm_gamepad_mapping_validate(mapping, &validation)) {
        return 0U;
    }
    required = PM_GAMEPAD_SNAPSHOT_HEADER_SIZE +
               (size_t)mapping->count * PM_GAMEPAD_SNAPSHOT_ENTRY_SIZE +
               PM_GAMEPAD_SNAPSHOT_TUNING_SIZE;
    if (required > capacity) {
        return 0U;
    }
    bytes[0] = PM_GAMEPAD_MAPPING_VERSION;
    write_u32_le(&bytes[1], mapping->revision);
    bytes[5] = mapping->count;
    offset = PM_GAMEPAD_SNAPSHOT_HEADER_SIZE;
    for (index = 0U; index < mapping->count; ++index) {
        bytes[offset] = mapping->entries[index].target;
        write_u16_le(&bytes[offset + 1U], mapping->entries[index].source);
        offset += PM_GAMEPAD_SNAPSHOT_ENTRY_SIZE;
    }
    write_u16_le(&bytes[offset], mapping->sensitivity_q8_8);
    write_u16_le(&bytes[offset + 2U], mapping->deadzone);
    write_u16_le(&bytes[offset + 4U], mapping->curve_q8_8);
    write_u16_le(&bytes[offset + 6U], mapping->radial_max);
    bytes[offset + 8U] = mapping->flags;
    bytes[offset + 9U] = mapping->reserved;
    memcpy(&bytes[offset + PM_GAMEPAD_LEGACY_TUNING_SIZE],
           mapping->inventory_mouse_targets,
           PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS);
    return required;
}

bool pm_gamepad_mapping_decode(const uint8_t *bytes, size_t length,
                               pm_gamepad_mapping_t *out) {
    pm_gamepad_mapping_t decoded;
    pm_gamepad_validation_t validation;
    size_t expected;
    size_t offset;
    uint8_t index;

    if (bytes == NULL || out == NULL ||
        length < PM_GAMEPAD_SNAPSHOT_HEADER_SIZE ||
        (bytes[0] != PM_GAMEPAD_MAPPING_VERSION &&
         bytes[0] != PM_GAMEPAD_MAPPING_LEGACY_VERSION) ||
        bytes[5] > PM_GAMEPAD_MAPPING_MAX_ENTRIES) {
        return false;
    }
    const size_t tuning_size =
        bytes[0] == PM_GAMEPAD_MAPPING_LEGACY_VERSION
            ? PM_GAMEPAD_LEGACY_TUNING_SIZE
            : PM_GAMEPAD_SNAPSHOT_TUNING_SIZE;
    expected = PM_GAMEPAD_SNAPSHOT_HEADER_SIZE +
               (size_t)bytes[5] * PM_GAMEPAD_SNAPSHOT_ENTRY_SIZE +
               tuning_size;
    if (length != expected) {
        return false;
    }

    memset(&decoded, 0, sizeof(decoded));
    decoded.revision = read_u32_le(&bytes[1]);
    decoded.count = bytes[5];
    offset = PM_GAMEPAD_SNAPSHOT_HEADER_SIZE;
    for (index = 0U; index < decoded.count; ++index) {
        decoded.entries[index].target = bytes[offset];
        decoded.entries[index].source = read_u16_le(&bytes[offset + 1U]);
        offset += PM_GAMEPAD_SNAPSHOT_ENTRY_SIZE;
    }
    decoded.sensitivity_q8_8 = read_u16_le(&bytes[offset]);
    decoded.deadzone = read_u16_le(&bytes[offset + 2U]);
    decoded.curve_q8_8 = read_u16_le(&bytes[offset + 4U]);
    decoded.radial_max = read_u16_le(&bytes[offset + 6U]);
    decoded.flags = bytes[offset + 8U];
    decoded.reserved = bytes[offset + 9U];
    if (bytes[0] == PM_GAMEPAD_MAPPING_LEGACY_VERSION) {
        inventory_mouse_defaults(&decoded);
    } else {
        memcpy(decoded.inventory_mouse_targets,
               &bytes[offset + PM_GAMEPAD_LEGACY_TUNING_SIZE],
               PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS);
    }
    if (!pm_gamepad_mapping_validate(&decoded, &validation)) {
        return false;
    }
    *out = decoded;
    return true;
}

void pm_gamepad_mapping_apply_inventory_mouse(
    const pm_gamepad_mapping_t *mapping, uint8_t mouse_buttons,
    pm_gamepad_state_t *state) {
    pm_gamepad_mapping_t inventory;
    pm_gamepad_physical_t physical;

    if (state == NULL) return;
    memset(state, 0, sizeof(*state));
    if (mapping == NULL) return;
    inventory = *mapping;
    inventory.count = 0U;
    for (uint8_t button = 0U;
         button < PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS; ++button) {
        const uint8_t target = mapping->inventory_mouse_targets[button];
        if (target == 0U || inventory.count >= PM_GAMEPAD_MAPPING_MAX_ENTRIES) {
            continue;
        }
        inventory.entries[inventory.count].target = target;
        inventory.entries[inventory.count].source =
            (uint16_t)(PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1 + button);
        ++inventory.count;
    }
    memset(&physical, 0, sizeof(physical));
    physical.mouse_buttons = mouse_buttons;
    pm_gamepad_mapping_apply(&inventory, &physical, state);
}

void pm_gamepad_mapping_apply(const pm_gamepad_mapping_t *mapping,
                              const pm_gamepad_physical_t *physical,
                              pm_gamepad_state_t *state) {
    bool ls_up = false;
    bool ls_down = false;
    bool ls_left = false;
    bool ls_right = false;
    bool rs_up = false;
    bool rs_down = false;
    bool rs_left = false;
    bool rs_right = false;
    bool dpad_up = false;
    bool dpad_down = false;
    bool dpad_left = false;
    bool dpad_right = false;
    bool mouse_vector = false;
    uint8_t index;
    int16_t physical_rs_x = 0;
    int16_t physical_rs_y = 0;
    int16_t overlay_rs_x;
    int16_t overlay_rs_y;

    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
    if (mapping == NULL || physical == NULL ||
        mapping->count > PM_GAMEPAD_MAPPING_MAX_ENTRIES ||
        !tuning_valid(mapping) ||
        (mapping->flags &
         (uint8_t)~PM_GAMEPAD_TUNING_VALID_FLAGS) != 0U) {
        return;
    }
    for (index = 0U; index < mapping->count; ++index) {
        const pm_gamepad_mapping_entry_t *entry = &mapping->entries[index];
        if (!source_active(physical, entry->source)) {
            continue;
        }
        switch (entry->target) {
        case PM_GAMEPAD_TARGET_A: state->buttons2 |= PM_GAMEPAD_B2_A; break;
        case PM_GAMEPAD_TARGET_B: state->buttons2 |= PM_GAMEPAD_B2_B; break;
        case PM_GAMEPAD_TARGET_X: state->buttons2 |= PM_GAMEPAD_B2_X; break;
        case PM_GAMEPAD_TARGET_Y: state->buttons2 |= PM_GAMEPAD_B2_Y; break;
        case PM_GAMEPAD_TARGET_LB:
            state->buttons2 |= PM_GAMEPAD_B2_LEFT_BUMPER;
            break;
        case PM_GAMEPAD_TARGET_RB:
            state->buttons2 |= PM_GAMEPAD_B2_RIGHT_BUMPER;
            break;
        case PM_GAMEPAD_TARGET_LT: state->left_trigger = UINT8_MAX; break;
        case PM_GAMEPAD_TARGET_RT: state->right_trigger = UINT8_MAX; break;
        case PM_GAMEPAD_TARGET_BACK:
            state->buttons1 |= PM_GAMEPAD_B1_BACK;
            break;
        case PM_GAMEPAD_TARGET_START:
            state->buttons1 |= PM_GAMEPAD_B1_START;
            break;
        case PM_GAMEPAD_TARGET_GUIDE:
            state->buttons2 |= PM_GAMEPAD_B2_GUIDE;
            break;
        case PM_GAMEPAD_TARGET_DPAD_UP:
            dpad_up = true;
            break;
        case PM_GAMEPAD_TARGET_DPAD_DOWN:
            dpad_down = true;
            break;
        case PM_GAMEPAD_TARGET_DPAD_LEFT:
            dpad_left = true;
            break;
        case PM_GAMEPAD_TARGET_DPAD_RIGHT:
            dpad_right = true;
            break;
        case PM_GAMEPAD_TARGET_LS_CLICK:
            state->buttons1 |= PM_GAMEPAD_B1_LEFT_STICK;
            break;
        case PM_GAMEPAD_TARGET_RS_CLICK:
            state->buttons1 |= PM_GAMEPAD_B1_RIGHT_STICK;
            break;
        case PM_GAMEPAD_TARGET_LS_UP: ls_up = true; break;
        case PM_GAMEPAD_TARGET_LS_DOWN: ls_down = true; break;
        case PM_GAMEPAD_TARGET_LS_LEFT: ls_left = true; break;
        case PM_GAMEPAD_TARGET_LS_RIGHT: ls_right = true; break;
        case PM_GAMEPAD_TARGET_RS_UP: rs_up = true; break;
        case PM_GAMEPAD_TARGET_RS_DOWN: rs_down = true; break;
        case PM_GAMEPAD_TARGET_RS_LEFT: rs_left = true; break;
        case PM_GAMEPAD_TARGET_RS_RIGHT: rs_right = true; break;
        case PM_GAMEPAD_TARGET_RS_VECTOR:
            if (entry->source == PM_GAMEPAD_SOURCE_MOUSE_XY) {
                mouse_vector = true;
            }
            break;
        default:
            break;
        }
    }

    state->left_x = digital_axis(ls_left, ls_right);
    state->left_y = digital_axis(ls_down, ls_up);
    if (dpad_up != dpad_down) {
        state->buttons1 |= dpad_up ? PM_GAMEPAD_B1_DPAD_UP
                                  : PM_GAMEPAD_B1_DPAD_DOWN;
    }
    if (dpad_left != dpad_right) {
        state->buttons1 |= dpad_left ? PM_GAMEPAD_B1_DPAD_LEFT
                                    : PM_GAMEPAD_B1_DPAD_RIGHT;
    }
    if (mouse_vector) {
        tuned_mouse_vector(mapping, physical,
                           &physical_rs_x, &physical_rs_y);
    }
    overlay_rs_x = digital_axis(rs_left, rs_right);
    overlay_rs_y = digital_axis(rs_down, rs_up);
    pm_gamepad_radial_compose(physical_rs_x, physical_rs_y,
                              overlay_rs_x, overlay_rs_y,
                              mapping->radial_max,
                              &state->right_x, &state->right_y);
}
