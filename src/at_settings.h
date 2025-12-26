/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * Settings API header
 *
 * This header defines the public API for persistent configuration storage
 * and retrieval of ATS (AT Settings) parameters.
 *
 * MIT License
 *
 * Copyright (c) 2025 Erik Lins
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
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

