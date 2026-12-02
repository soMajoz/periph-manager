#include "apex_parameters.h"

static const apex_parameter_definition_t DEFINITIONS[] = {
    {7u, "apex_jitter", "0"},
    {14u, "apex_jitter_bind", "Caps Lock"},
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
