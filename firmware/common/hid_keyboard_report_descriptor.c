#include "hid_keyboard_report_descriptor.h"

#include <limits.h>
#include <string.h>

enum {
    HID_ITEM_TYPE_MAIN = 0,
    HID_ITEM_TYPE_GLOBAL = 1,
    HID_ITEM_TYPE_LOCAL = 2,
    HID_MAIN_TAG_INPUT = 8,
    HID_MAIN_TAG_OUTPUT = 9,
    HID_GLOBAL_TAG_USAGE_PAGE = 0,
    HID_GLOBAL_TAG_REPORT_SIZE = 7,
    HID_GLOBAL_TAG_REPORT_ID = 8,
    HID_GLOBAL_TAG_REPORT_COUNT = 9,
    HID_GLOBAL_TAG_PUSH = 10,
    HID_GLOBAL_TAG_POP = 11,
    HID_LOCAL_TAG_USAGE_MINIMUM = 1,
    HID_LOCAL_TAG_USAGE_MAXIMUM = 2,
    HID_USAGE_PAGE_KEYBOARD = 0x07,
    HID_USAGE_PAGE_LED = 0x08,
    HID_INPUT_CONSTANT = 0x01,
    HID_INPUT_VARIABLE = 0x02,
    HID_OUTPUT_CONSTANT = 0x01,
    HID_GLOBAL_STACK_DEPTH = 8,
    HID_NKRO_REPORT_CANDIDATES = 8,
    HID_KEYBOARD_MODIFIER_USAGE_MINIMUM = 0xE0,
    HID_KEYBOARD_MODIFIER_USAGE_MAXIMUM = 0xE7,
    HID_KEYBOARD_BOOT_KEY_SLOTS = 6,
    HID_KEYBOARD_ERROR_ROLLOVER = 1,
};

typedef struct {
    uint32_t usage_page;
    uint32_t report_size;
    uint32_t report_count;
    uint8_t report_id;
} nkro_global_state_t;

typedef struct {
    bool has_minimum;
    bool has_maximum;
    uint32_t minimum;
    uint32_t maximum;
} nkro_local_state_t;

typedef struct {
    bool used;
    uint8_t report_id;
    uint32_t input_bits;
    bool has_modifiers;
    uint32_t modifier_bit_offset;
    bool has_key_bitmap;
    uint32_t key_bitmap_bit_offset;
    uint32_t key_usage_minimum;
    uint32_t key_usage_maximum;
} nkro_candidate_t;

static uint32_t read_little_endian(const uint8_t *bytes, size_t length)
{
    uint32_t value = 0;
    for (size_t index = 0; index < length; ++index) {
        value |= ((uint32_t)bytes[index]) << (index * 8U);
    }
    return value;
}

bool pm_hid_report_descriptor_has_keyboard_led_output(
    const uint8_t *descriptor, size_t descriptor_length)
{
    if (descriptor == NULL || descriptor_length == 0) {
        return false;
    }

    uint32_t usage_page = 0;
    uint32_t usage_page_stack[HID_GLOBAL_STACK_DEPTH] = {0};
    size_t stack_depth = 0;
    size_t offset = 0;
    while (offset < descriptor_length) {
        const uint8_t prefix = descriptor[offset++];
        if (prefix == 0xFE) {
            if (descriptor_length - offset < 2) {
                return false;
            }
            const size_t long_length = descriptor[offset];
            offset += 2;
            if (descriptor_length - offset < long_length) {
                return false;
            }
            offset += long_length;
            continue;
        }

        const uint8_t size_code = prefix & 0x03U;
        const size_t item_length = size_code == 3 ? 4 : size_code;
        if (descriptor_length - offset < item_length) {
            return false;
        }
        const uint8_t type = (prefix >> 2U) & 0x03U;
        const uint8_t tag = (prefix >> 4U) & 0x0FU;
        const uint32_t value = read_little_endian(&descriptor[offset], item_length);

        if (type == HID_ITEM_TYPE_GLOBAL) {
            if (tag == HID_GLOBAL_TAG_USAGE_PAGE) {
                usage_page = value;
            } else if (tag == HID_GLOBAL_TAG_PUSH) {
                if (stack_depth >= HID_GLOBAL_STACK_DEPTH) {
                    return false;
                }
                usage_page_stack[stack_depth++] = usage_page;
            } else if (tag == HID_GLOBAL_TAG_POP) {
                if (stack_depth == 0) {
                    return false;
                }
                usage_page = usage_page_stack[--stack_depth];
            }
        } else if (type == HID_ITEM_TYPE_MAIN && tag == HID_MAIN_TAG_OUTPUT &&
                   usage_page == HID_USAGE_PAGE_LED &&
                   (value & HID_OUTPUT_CONSTANT) == 0) {
            return true;
        }
        offset += item_length;
    }
    return false;
}

static nkro_candidate_t *find_nkro_candidate(
    nkro_candidate_t candidates[HID_NKRO_REPORT_CANDIDATES],
    uint8_t report_id)
{
    size_t index;
    nkro_candidate_t *unused = NULL;

    for (index = 0; index < HID_NKRO_REPORT_CANDIDATES; ++index) {
        if (candidates[index].used &&
            candidates[index].report_id == report_id) {
            return &candidates[index];
        }
        if (!candidates[index].used && unused == NULL) {
            unused = &candidates[index];
        }
    }
    if (unused != NULL) {
        unused->used = true;
        unused->report_id = report_id;
    }
    return unused;
}

static bool add_input_bits(nkro_candidate_t *candidate,
                           uint32_t report_size,
                           uint32_t report_count)
{
    if (candidate == NULL || report_size == 0 || report_count == 0 ||
        report_count > UINT32_MAX / report_size) {
        return false;
    }
    const uint32_t bits = report_size * report_count;
    if (candidate->input_bits > UINT32_MAX - bits) {
        return false;
    }
    candidate->input_bits += bits;
    return true;
}

static bool apply_nkro_input_item(nkro_candidate_t *candidate,
                                  const nkro_global_state_t *global,
                                  const nkro_local_state_t *local,
                                  uint32_t input_flags)
{
    if (candidate == NULL || global == NULL || local == NULL) {
        return false;
    }

    const uint32_t input_offset = candidate->input_bits;
    const bool variable_data =
        (input_flags & (HID_INPUT_CONSTANT | HID_INPUT_VARIABLE)) ==
        HID_INPUT_VARIABLE;
    if (variable_data && global->usage_page == HID_USAGE_PAGE_KEYBOARD &&
        global->report_size == 1 && local->has_minimum &&
        local->has_maximum && local->maximum >= local->minimum &&
        local->maximum - local->minimum + 1U == global->report_count) {
        if (local->minimum == HID_KEYBOARD_MODIFIER_USAGE_MINIMUM &&
            local->maximum == HID_KEYBOARD_MODIFIER_USAGE_MAXIMUM &&
            global->report_count == 8) {
            candidate->has_modifiers = true;
            candidate->modifier_bit_offset = input_offset;
        } else if (local->minimum <= 4 && local->maximum >= 4 &&
                   local->maximum <= UINT8_MAX) {
            candidate->has_key_bitmap = true;
            candidate->key_bitmap_bit_offset = input_offset;
            candidate->key_usage_minimum = local->minimum;
            candidate->key_usage_maximum = local->maximum;
        }
    }
    return add_input_bits(candidate, global->report_size,
                          global->report_count);
}

bool pm_hid_report_descriptor_parse_keyboard_nkro(
    const uint8_t *descriptor, size_t descriptor_length,
    pm_hid_keyboard_nkro_layout_t *layout)
{
    nkro_global_state_t global = {0};
    nkro_global_state_t global_stack[HID_GLOBAL_STACK_DEPTH] = {{0}};
    nkro_local_state_t local = {0};
    nkro_candidate_t candidates[HID_NKRO_REPORT_CANDIDATES] = {{0}};
    size_t stack_depth = 0;
    size_t offset = 0;
    size_t index;

    if (layout == NULL) {
        return false;
    }
    memset(layout, 0, sizeof(*layout));
    if (descriptor == NULL || descriptor_length == 0) {
        return false;
    }

    while (offset < descriptor_length) {
        const uint8_t prefix = descriptor[offset++];
        if (prefix == 0xFE) {
            if (descriptor_length - offset < 2) {
                return false;
            }
            const size_t long_length = descriptor[offset];
            offset += 2;
            if (descriptor_length - offset < long_length) {
                return false;
            }
            offset += long_length;
            continue;
        }

        const uint8_t size_code = prefix & 0x03U;
        const size_t item_length = size_code == 3 ? 4 : size_code;
        if (descriptor_length - offset < item_length) {
            return false;
        }
        const uint8_t type = (prefix >> 2U) & 0x03U;
        const uint8_t tag = (prefix >> 4U) & 0x0FU;
        const uint32_t value =
            read_little_endian(&descriptor[offset], item_length);

        if (type == HID_ITEM_TYPE_GLOBAL) {
            if (tag == HID_GLOBAL_TAG_USAGE_PAGE) {
                global.usage_page = value;
            } else if (tag == HID_GLOBAL_TAG_REPORT_SIZE) {
                global.report_size = value;
            } else if (tag == HID_GLOBAL_TAG_REPORT_ID) {
                if (value == 0 || value > UINT8_MAX) {
                    return false;
                }
                global.report_id = (uint8_t)value;
            } else if (tag == HID_GLOBAL_TAG_REPORT_COUNT) {
                global.report_count = value;
            } else if (tag == HID_GLOBAL_TAG_PUSH) {
                if (stack_depth >= HID_GLOBAL_STACK_DEPTH) {
                    return false;
                }
                global_stack[stack_depth++] = global;
            } else if (tag == HID_GLOBAL_TAG_POP) {
                if (stack_depth == 0) {
                    return false;
                }
                global = global_stack[--stack_depth];
            }
        } else if (type == HID_ITEM_TYPE_LOCAL) {
            if (tag == HID_LOCAL_TAG_USAGE_MINIMUM) {
                local.has_minimum = true;
                local.minimum = value;
            } else if (tag == HID_LOCAL_TAG_USAGE_MAXIMUM) {
                local.has_maximum = true;
                local.maximum = value;
            }
        } else if (type == HID_ITEM_TYPE_MAIN) {
            if (tag == HID_MAIN_TAG_INPUT) {
                nkro_candidate_t *candidate =
                    find_nkro_candidate(candidates, global.report_id);
                if (!apply_nkro_input_item(candidate, &global, &local,
                                           value)) {
                    return false;
                }
            }
            memset(&local, 0, sizeof(local));
        }
        offset += item_length;
    }

    for (index = 0; index < HID_NKRO_REPORT_CANDIDATES; ++index) {
        const nkro_candidate_t *candidate = &candidates[index];
        if (!candidate->used || !candidate->has_modifiers ||
            !candidate->has_key_bitmap ||
            candidate->input_bits > UINT16_MAX ||
            candidate->modifier_bit_offset > UINT16_MAX ||
            candidate->key_bitmap_bit_offset > UINT16_MAX) {
            continue;
        }
        layout->valid = true;
        layout->has_report_id = candidate->report_id != 0;
        layout->report_id = candidate->report_id;
        layout->report_bit_length = (uint16_t)candidate->input_bits;
        layout->modifier_bit_offset =
            (uint16_t)candidate->modifier_bit_offset;
        layout->key_bitmap_bit_offset =
            (uint16_t)candidate->key_bitmap_bit_offset;
        layout->key_usage_minimum =
            (uint16_t)candidate->key_usage_minimum;
        layout->key_usage_maximum =
            (uint16_t)candidate->key_usage_maximum;
        return true;
    }
    return false;
}

static bool report_bit_is_set(const uint8_t *payload, size_t payload_length,
                              uint32_t bit_offset)
{
    const size_t byte_offset = bit_offset / 8U;
    return byte_offset < payload_length &&
           (payload[byte_offset] & (uint8_t)(1U << (bit_offset % 8U))) != 0;
}

bool pm_hid_keyboard_normalize_nkro(
    const pm_hid_keyboard_nkro_layout_t *layout,
    const uint8_t *data, size_t length,
    pm_hid_keyboard_report_t *out)
{
    size_t payload_offset = 0;
    size_t key_count = 0;
    uint32_t usage;

    if (layout == NULL || !layout->valid || data == NULL || out == NULL) {
        return false;
    }
    if (layout->has_report_id) {
        if (length == 0 || data[0] != layout->report_id) {
            return false;
        }
        payload_offset = 1;
    }
    const size_t payload_length =
        ((size_t)layout->report_bit_length + 7U) / 8U;
    if (length != payload_offset + payload_length) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    for (usage = HID_KEYBOARD_MODIFIER_USAGE_MINIMUM;
         usage <= HID_KEYBOARD_MODIFIER_USAGE_MAXIMUM; ++usage) {
        const uint32_t bit_offset = layout->modifier_bit_offset +
                                    usage -
                                    HID_KEYBOARD_MODIFIER_USAGE_MINIMUM;
        if (report_bit_is_set(data + payload_offset, payload_length,
                              bit_offset)) {
            out->bytes[0] |= (uint8_t)(1U <<
                (usage - HID_KEYBOARD_MODIFIER_USAGE_MINIMUM));
        }
    }

    for (usage = layout->key_usage_minimum;
         usage <= layout->key_usage_maximum; ++usage) {
        const uint32_t bit_offset = layout->key_bitmap_bit_offset +
                                    usage - layout->key_usage_minimum;
        if (usage < 4 ||
            (usage >= HID_KEYBOARD_MODIFIER_USAGE_MINIMUM &&
             usage <= HID_KEYBOARD_MODIFIER_USAGE_MAXIMUM) ||
            !report_bit_is_set(data + payload_offset, payload_length,
                               bit_offset)) {
            continue;
        }
        if (key_count < HID_KEYBOARD_BOOT_KEY_SLOTS) {
            out->bytes[2 + key_count] = (uint8_t)usage;
        }
        ++key_count;
    }
    // We truncate to HID_KEYBOARD_BOOT_KEY_SLOTS (6 keys) instead of returning ErrorRollOver
    // so that we don't completely break if the user presses >6 keys or phantom bits exist.
    return true;
}
