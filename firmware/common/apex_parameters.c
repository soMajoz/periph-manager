#include "apex_parameters.h"

static const apex_parameter_definition_t DEFINITIONS[] = {
    {6u, "apex_e_action", "1"},
    {7u, "apex_jitter", "0"},
    {8u, "apex_armor", "1"},
    {9u, "apex_sequence", "1"},
    {10u, "apex_superglide", "1"},
    {11u, "apex_quick_rope", "1"},
    {12u, "apex_x1", "Mouse 4"},
    {13u, "apex_x2", "Mouse 5"},
    {14u, "apex_caps", "Caps Lock"},
    {15u, "apex_scroll", "Scroll Lock"},
    {16u, "apex_shift", "Left Shift"},
    {17u, "apex_e", "E"},
    {18u, "apex_space", "Space"},
    {19u, "apex_w", "W"},
    {20u, "apex_wheel", "Wheel Up"},
    {21u, "apex_armor_idle", "20"},
    {22u, "apex_resolution", "1920x1080"},
    {23u, "apex_jitter_stick_amplitude", "8192"},
    {24u, "apex_jitter_direction_ms", "20"},
    {25u, "apex_jitter_radial_size_percent", "100"},
    {26u, "apex_jitter_radial_inner_percent", "50"},
    {27u, "apex_gamepad_jitter_mode", "steam_mouse"},
    {28u, "apex_steam_mouse_amplitude", "10"},
    {29u, "apex_steam_mouse_pulse_ms", "1"},
    {30u, "apex_steam_rate_scale_percent", "100"},
};

size_t apex_parameter_count(void)
{
    return sizeof(DEFINITIONS) / sizeof(DEFINITIONS[0]);
}

const apex_parameter_definition_t *apex_parameter_at(size_t index)
{
    return index < apex_parameter_count() ? &DEFINITIONS[index] : NULL;
}

const apex_parameter_definition_t *apex_parameter_find(uint16_t field_id)
{
    for (size_t index = 0; index < apex_parameter_count(); ++index) {
        if (DEFINITIONS[index].field_id == field_id) return &DEFINITIONS[index];
    }
    return NULL;
}
