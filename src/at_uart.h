/*
 * Copyright (c) 2025 Erik Lins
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
int at_uart_send_line_blocking(const char *line, uint32_t timeout_ms);
int at_uart_send_bytes(const uint8_t *data, size_t len);
int at_uart_set_baudrate(uint32_t baudrate);
int at_uart_wait_tx_idle(void);
int at_uart_get_baudrate(uint32_t *baudrate);
int at_uart_apply_flow_control_setting(void);

/* Legacy polling API - kept for compatibility if needed */
int at_uart_get_line(char *line, size_t max_len, k_timeout_t timeout);

/* VSP mode support - check if any connection is in VSP mode */
bool at_uart_is_vsp_mode_active(void);
/* Update cached VSP mode state (called from at_ble.c when VSP mode changes) */
void at_uart_update_vsp_mode_cache(bool vsp_mode_active);
/* VSP mode support - get raw bytes from UART ring buffer */
size_t at_uart_get_raw_bytes(uint8_t *buffer, size_t max_len);

/* Check if USB CDC ACM is being used instead of hardware UART */
bool at_uart_is_usb_cdc_acm(void);

/* Get the UART device pointer */
const struct device *at_uart_get_device(void);

#endif /* AT_UART_H__ */

