#include "apex_parameters.h"

#include <assert.h>
#include <stddef.h>
#include <string.h>

static void test_complete_effective_catalog(void)
{
    assert(apex_parameter_count() == 25u);

    const apex_parameter_definition_t *first = apex_parameter_find(6u);
    const apex_parameter_definition_t *x1 = apex_parameter_find(12u);
    const apex_parameter_definition_t *wheel = apex_parameter_find(20u);
    const apex_parameter_definition_t *resolution = apex_parameter_find(22u);
    const apex_parameter_definition_t *jitter_amplitude = apex_parameter_find(23u);
    const apex_parameter_definition_t *jitter_direction = apex_parameter_find(24u);
    const apex_parameter_definition_t *jitter_radial_size = apex_parameter_find(25u);
    const apex_parameter_definition_t *jitter_radial_inner = apex_parameter_find(26u);
    const apex_parameter_definition_t *jitter_mode = apex_parameter_find(27u);
    const apex_parameter_definition_t *steam_amplitude = apex_parameter_find(28u);
    const apex_parameter_definition_t *steam_pulse = apex_parameter_find(29u);
    const apex_parameter_definition_t *steam_rate = apex_parameter_find(30u);

    assert(first != NULL);
    assert(strcmp(first->storage_key, "apex_e_action") == 0);
    assert(strcmp(first->default_value, "1") == 0);
    assert(x1 != NULL);
    assert(strcmp(x1->storage_key, "apex_x1") == 0);
    assert(strcmp(x1->default_value, "Mouse 4") == 0);
    assert(wheel != NULL);
    assert(strcmp(wheel->storage_key, "apex_wheel") == 0);
    assert(strcmp(wheel->default_value, "Wheel Up") == 0);
    assert(resolution != NULL);
    assert(strcmp(resolution->storage_key, "apex_resolution") == 0);
    assert(strcmp(resolution->default_value, "1920x1080") == 0);
    assert(jitter_amplitude != NULL);
    assert(strcmp(jitter_amplitude->storage_key,
                  "apex_jitter_stick_amplitude") == 0);
    assert(strcmp(jitter_amplitude->default_value, "8192") == 0);
    assert(jitter_direction != NULL);
    assert(strcmp(jitter_direction->storage_key,
                  "apex_jitter_direction_ms") == 0);
    assert(strcmp(jitter_direction->default_value, "20") == 0);
    assert(jitter_radial_size != NULL);
    assert(strcmp(jitter_radial_size->storage_key,
                  "apex_jitter_radial_size_percent") == 0);
    assert(strcmp(jitter_radial_size->default_value, "100") == 0);
    assert(jitter_radial_inner != NULL);
    assert(strcmp(jitter_radial_inner->storage_key,
                  "apex_jitter_radial_inner_percent") == 0);
    assert(strcmp(jitter_radial_inner->default_value, "50") == 0);
    assert(jitter_mode != NULL);
    assert(strcmp(jitter_mode->storage_key, "apex_gamepad_jitter_mode") == 0);
    assert(strcmp(jitter_mode->default_value, "steam_mouse") == 0);
    assert(steam_amplitude != NULL);
    assert(strcmp(steam_amplitude->default_value, "10") == 0);
    assert(steam_pulse != NULL);
    assert(strcmp(steam_pulse->default_value, "1") == 0);
    assert(steam_rate != NULL);
    assert(strcmp(steam_rate->default_value, "100") == 0);
    assert(apex_parameter_find(5u) == NULL);
    assert(apex_parameter_find(31u) == NULL);
}

static void test_catalog_is_unique_and_ascending(void)
{
    uint16_t previous = 0u;
    for (size_t index = 0; index < apex_parameter_count(); ++index) {
        const apex_parameter_definition_t *definition = apex_parameter_at(index);
        assert(definition != NULL);
        assert(definition->field_id > previous);
        assert(definition->storage_key != NULL && definition->storage_key[0] != '\0');
        assert(definition->default_value != NULL);
        previous = definition->field_id;
    }
    assert(apex_parameter_at(apex_parameter_count()) == NULL);
}

int main(void)
{
    test_complete_effective_catalog();
    test_catalog_is_unique_and_ascending();
    return 0;
}
