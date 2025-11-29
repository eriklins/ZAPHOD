/*
 * Copyright (c) 2025 Erik Lins
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AT_SETTINGS_H__
#define AT_SETTINGS_H__

#include <stddef.h>
#include <stdint.h>

int at_settings_init(void);
int at_settings_set(const char *name, int32_t value);
int at_settings_get(const char *name, int32_t *value);
int at_settings_get_default(const char *name, int32_t *value);
int at_settings_get_range(const char *name, int32_t *min, int32_t *max, int32_t *default_val);
int at_settings_set_string(const char *name, const char *value);
int at_settings_get_string(const char *name, char *value, size_t value_size);
int at_settings_get_string_allowed_values(const char *name, char *buffer, size_t buffer_size);
int at_settings_restore(void);
int at_settings_list_keys(char *buffer, size_t buffer_size);

#endif /* AT_SETTINGS_H__ */

