/*
 * Copyright (c) 2025 Erik
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AT_UART_H__
#define AT_UART_H__

#include <zephyr/kernel.h>
#include <stddef.h>

/* Callback function type for received command lines */
typedef void (*at_uart_line_callback_t)(const char *line, size_t len);

int at_uart_init(void);
int at_uart_register_callback(at_uart_line_callback_t callback);
int at_uart_send_line(const char *line);

/* Legacy polling API - kept for compatibility if needed */
int at_uart_get_line(char *line, size_t max_len, k_timeout_t timeout);

#endif /* AT_UART_H__ */

