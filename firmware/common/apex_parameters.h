#ifndef PERIPH_MANAGER_APEX_PARAMETERS_H
#define PERIPH_MANAGER_APEX_PARAMETERS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t field_id;
    const char *storage_key;
    const char *default_value;
} apex_parameter_definition_t;

size_t apex_parameter_count(void);
const apex_parameter_definition_t *apex_parameter_at(size_t index);
const apex_parameter_definition_t *apex_parameter_find(uint16_t field_id);

#ifdef __cplusplus
}
#endif

#endif
