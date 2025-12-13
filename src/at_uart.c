/*
 * Copyright (c) 2025 Erik
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "at_uart.h"

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>
#include "at_settings.h"

LOG_MODULE_REGISTER(at_uart, CONFIG_LOG_DEFAULT_LEVEL);

#define AT_UART_NODE DT_ALIAS(uart0)

#if !DT_NODE_HAS_STATUS(AT_UART_NODE, okay)
#error "AT command UART alias (uart0) is not enabled in the devicetree"
#endif

#define AT_UART_RX_RING_SIZE CONFIG_ZAPHOD_UART_RX_RING_SIZE
#define AT_UART_TX_RING_SIZE CONFIG_ZAPHOD_UART_TX_RING_SIZE
#define AT_UART_LINE_BUFFER_SIZE CONFIG_ZAPHOD_UART_LINE_BUFFER_SIZE

/* RTS/CTS pins from custom devicetree node (if defined) */
#if DT_NODE_EXISTS(DT_NODELABEL(zaphod_uart0))
#define AT_UART_RTS_CTS_NODE DT_NODELABEL(zaphod_uart0)
#define AT_UART_RTS_PIN DT_PROP(AT_UART_RTS_CTS_NODE, rts_pin)
#define AT_UART_CTS_PIN DT_PROP(AT_UART_RTS_CTS_NODE, cts_pin)
#else
#define AT_UART_RTS_PIN 0xFF
#define AT_UART_CTS_PIN 0xFF
#endif

static const struct device *const at_uart_dev = DEVICE_DT_GET(AT_UART_NODE);
static const struct device *const at_uart_gpio_dev = DEVICE_DT_GET(DT_NODELABEL(gpio0));
RING_BUF_DECLARE(at_uart_rx_ring, AT_UART_RX_RING_SIZE);
RING_BUF_DECLARE(at_uart_tx_ring, AT_UART_TX_RING_SIZE);
K_SEM_DEFINE(at_uart_rx_sem, 0, AT_UART_RX_RING_SIZE);

static at_uart_line_callback_t line_callback;
static struct k_work at_uart_process_work;
static struct k_work at_uart_break_work;
static bool uart_flow_control_enabled = false;
static bool uart_rts_configured = false;

static void at_uart_update_rts(void);

static void at_uart_process_work_handler(struct k_work *work)
{
	static char line_buf[AT_UART_LINE_BUFFER_SIZE];
	static size_t line_idx = 0;

	ARG_UNUSED(work);

	/* Check if VSP mode is active - if so, skip command parsing */
	/* VSP mode will handle UART data via its own work queue handler */
	if (at_uart_is_vsp_mode_active()) {
		return;
	}

	/* Process all available characters in the ring buffer */
	while (true) {
		uint8_t ch;
		uint32_t got = ring_buf_get(&at_uart_rx_ring, &ch, 1);

		if (got == 0U) {
			/* No more data available */
			break;
		}

		if (ch == '\r') {
			/* Found end of line */
			if (line_idx > 0U) {
				/* We have a complete non-empty line */
				line_buf[line_idx] = '\0';
				if (line_callback != NULL) {
					line_callback(line_buf, line_idx);
				}
				line_idx = 0;
			}
			/* Empty line, skip it */
			continue;
		}

		/* Ignore \n characters */
		if (ch == '\n') {
			continue;
		}

		/* Add character to line if we have space */
		if (line_idx < (AT_UART_LINE_BUFFER_SIZE - 1U)) {
			line_buf[line_idx++] = (char)ch;
		} else {
			/* Buffer overflow, reset and ignore this line */
			line_idx = 0;
		}
	}
	
	/* Update RTS after consuming data from ring buffer */
	if (uart_flow_control_enabled) {
		at_uart_update_rts();
	}
}

static void at_uart_break_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Forward declaration - will be implemented in at_ble.c */
	extern int at_ble_disconnect_vsp(void);

	/* Disconnect active VSP connection */
	at_ble_disconnect_vsp();
}

static void at_uart_isr(const struct device *dev, void *user_data)
{
	ARG_UNUSED(user_data);

	/* Check for UART errors (including break condition) */
	int err = uart_err_check(dev);
	if (err != 0) {
		/* Check if break condition is detected */
		if (err & UART_BREAK) {
			/* Only disconnect VSP if there's an active VSP connection */
			if (at_uart_is_vsp_mode_active()) {
				/* Submit work to handle break (disconnect VSP) */
				k_work_submit(&at_uart_break_work);
			}
		}
		/* Other errors are ignored for now */
	}

	while (uart_irq_update(dev) && uart_irq_is_pending(dev)) {
		if (uart_irq_rx_ready(dev)) {
			/* Update RTS based on current buffer state BEFORE reading */
			if (uart_flow_control_enabled) {
				at_uart_update_rts();
			}
			
			uint8_t buf[16];
			int rx = uart_fifo_read(dev, buf, sizeof(buf));

			if (rx > 0) {
				uint32_t written = ring_buf_put(&at_uart_rx_ring, buf, rx);

				if (written < rx) {
					/* Buffer overflow - some data was lost */
					/* In VSP mode, this is critical - data loss occurred */
					LOG_WRN("UART RX buffer overflow, %u bytes lost", rx - written);
					
					/* Trigger GPIO overflow indicator if configured */
					extern void at_ble_trigger_gpio_ovfl(void);
					at_ble_trigger_gpio_ovfl();
				}

				/* Always update RTS and trigger processing if any data was written */
				/* Even if there was overflow, we need to process what we have */
				if (written > 0) {
					k_sem_give(&at_uart_rx_sem);
					
					/* Update RTS signal based on new buffer fill level after writing */
					if (uart_flow_control_enabled) {
						at_uart_update_rts();
					}
					
					/* If VSP mode is active, trigger VSP handler directly for low latency */
					if (at_uart_is_vsp_mode_active()) {
						/* Forward declaration - will be implemented in at_ble.c */
						extern void at_ble_vsp_trigger_uart_forward(void);
						at_ble_vsp_trigger_uart_forward();
					} else {
						/* Normal mode: submit work to process the received data */
					k_work_submit(&at_uart_process_work);
				}
				} else if (uart_flow_control_enabled) {
					/* Even if no data was written (buffer full), update RTS */
					/* This ensures RTS reflects the current buffer state */
					at_uart_update_rts();
					
					/* Still trigger VSP handler if active to try to drain buffer */
					if (at_uart_is_vsp_mode_active()) {
						extern void at_ble_vsp_trigger_uart_forward(void);
						at_ble_vsp_trigger_uart_forward();
					}
				}
			}
		}

		if (uart_irq_tx_ready(dev)) {
			/* TX ready - send data from ring buffer */
			/* Keep sending until FIFO is full or ring buffer is empty */
			while (uart_irq_tx_ready(dev)) {
				uint8_t byte;
				uint32_t got = ring_buf_get(&at_uart_tx_ring, &byte, 1);
				
				if (got == 0) {
					/* No more data to send - disable TX interrupt */
					uart_irq_tx_disable(dev);
					break;
				}
				
				/* Try to send one byte - uart_fifo_fill returns bytes actually written */
				int sent = uart_fifo_fill(dev, &byte, 1);
				if (sent == 0) {
					/* FIFO is full - this byte is lost, but we'll get another interrupt */
					/* In practice, this should rarely happen */
					break;
				}
				/* Byte sent successfully, continue with next byte */
			}
		}
	}
}

int at_uart_init(void)
{
	if (!device_is_ready(at_uart_dev)) {
		return -ENODEV;
	}

	ring_buf_reset(&at_uart_rx_ring);
	ring_buf_reset(&at_uart_tx_ring);
	line_callback = NULL;
	k_work_init(&at_uart_process_work, at_uart_process_work_handler);
	k_work_init(&at_uart_break_work, at_uart_break_handler);
	uart_irq_callback_user_data_set(at_uart_dev, at_uart_isr, NULL);
	uart_irq_rx_enable(at_uart_dev);
	uart_irq_err_enable(at_uart_dev);
	/* TX interrupt will be enabled when data is queued */

	return 0;
}

int at_uart_register_callback(at_uart_line_callback_t callback)
{
	if (callback == NULL) {
		return -EINVAL;
	}

	line_callback = callback;
	return 0;
}

int at_uart_get_line(char *line, size_t max_len, k_timeout_t timeout)
{
	size_t idx = 0;

	if ((line == NULL) || (max_len < 2U)) {
		return -EINVAL;
	}

	/* Keep trying until we get a complete non-empty line */
	while (true) {
		uint8_t ch;
		uint32_t got = ring_buf_get(&at_uart_rx_ring, &ch, 1);

		if (got == 0U) {
			/* No data available, wait for more */
			if (k_sem_take(&at_uart_rx_sem, timeout) != 0) {
				/* Timeout - return error if no characters received */
				if (idx == 0U) {
					return -EAGAIN;
				}
				/* Partial line received, return it */
				break;
			}
			/* Got semaphore, try reading again */
			continue;
		}

		if (ch == '\r') {
			/* Found end of line */
			if (idx > 0U) {
				/* We have a complete non-empty line */
				break;
			}
			/* Empty line, skip it and continue */
			continue;
		}

		/* Ignore \n characters */
		if (ch == '\n') {
			continue;
		}

		/* Add character to line if we have space */
		if (idx < (max_len - 1U)) {
			line[idx++] = (char)ch;
		}
	}

	line[idx] = '\0';
	return (int)idx;
}

int at_uart_send_line(const char *line)
{
	if ((line == NULL) || !device_is_ready(at_uart_dev)) {
		return -EINVAL;
	}

	/* Queue the line data to TX ring buffer */
	size_t len = strlen(line);
	uint32_t written = ring_buf_put(&at_uart_tx_ring, (const uint8_t *)line, len);
	if (written < len) {
		/* Buffer full - could return error, but for compatibility, continue */
	}

	/* Queue carriage return */
	uint8_t cr = '\r';
	written = ring_buf_put(&at_uart_tx_ring, &cr, 1);
	if (written < 1) {
		/* Buffer full */
	}

	/* Enable TX interrupt to start transmission */
	uart_irq_tx_enable(at_uart_dev);

	return 0;
}

int at_uart_send_bytes(const uint8_t *data, size_t len)
{
	if ((data == NULL) || !device_is_ready(at_uart_dev)) {
		return -EINVAL;
	}

	if (len == 0) {
		return 0;
	}

	/* Queue data to TX ring buffer (non-blocking) */
	uint32_t written = ring_buf_put(&at_uart_tx_ring, data, len);
	
	/* Enable TX interrupt to start transmission */
	uart_irq_tx_enable(at_uart_dev);

	/* Return number of bytes queued (may be less than len if buffer is full) */
	return (written == len) ? 0 : -ENOSPC;
}

int at_uart_wait_tx_idle(void)
{
	/* Wait until TX ring is empty and controller reports TX complete */
	for (int i = 0; i < 200; i++) {
		if (ring_buf_is_empty(&at_uart_tx_ring) && uart_irq_tx_complete(at_uart_dev)) {
			return 0;
		}
		k_msleep(1);
	}
	return -EAGAIN;
}

int at_uart_set_baudrate(uint32_t baudrate)
{
	struct uart_config cfg;
	int ret;

	ret = uart_config_get(at_uart_dev, &cfg);
	if (ret != 0) {
		return ret;
	}

	if (cfg.baudrate == baudrate) {
		return 0;
	}

	cfg.baudrate = baudrate;

	/* Ensure any pending TX is flushed before changing baud */
	at_uart_wait_tx_idle();

	/* Disable IRQs during reconfigure */
	uart_irq_rx_disable(at_uart_dev);
	uart_irq_tx_disable(at_uart_dev);
	uart_irq_err_disable(at_uart_dev);

	/* Clear rings to avoid stale bytes at new baud */
	ring_buf_reset(&at_uart_rx_ring);
	ring_buf_reset(&at_uart_tx_ring);

	ret = uart_configure(at_uart_dev, &cfg);

	/* Re-enable RX/ERR regardless, so we don't leave UART inactive */
	uart_irq_rx_enable(at_uart_dev);
	uart_irq_err_enable(at_uart_dev);

	if (ret != 0) {
		return ret;
	}

	/* Verify applied baud */
	ret = uart_config_get(at_uart_dev, &cfg);
	if (ret != 0) {
		return ret;
	}

	return (cfg.baudrate == baudrate) ? 0 : -EIO;
}

int at_uart_get_baudrate(uint32_t *baudrate)
{
	struct uart_config cfg;
	int ret;

	if (baudrate == NULL) {
		return -EINVAL;
	}

	ret = uart_config_get(at_uart_dev, &cfg);
	if (ret != 0) {
		return ret;
	}

	*baudrate = cfg.baudrate;
	return 0;
}

bool at_uart_is_vsp_mode_active(void)
{
	/* Forward declaration - will be implemented in at_ble.c */
	extern bool at_ble_is_vsp_mode_active(void);
	return at_ble_is_vsp_mode_active();
}

size_t at_uart_get_raw_bytes(uint8_t *buffer, size_t max_len)
{
	if (buffer == NULL || max_len == 0) {
		return 0;
	}

	size_t count = 0;
	while (count < max_len) {
		uint8_t ch;
		uint32_t got = ring_buf_get(&at_uart_rx_ring, &ch, 1);
		if (got == 0U) {
			break;
		}
		buffer[count++] = ch;
	}

	/* Update RTS signal after reading data (buffer now has more space) */
	if (count > 0) {
		at_uart_update_rts();
	}

	return count;
}

/* Apply uart_flow setting from ATS configuration */
int at_uart_apply_flow_control_setting(void)
{
	char flow_str[4];
	int ret = at_settings_get_string("uart_flow", flow_str, sizeof(flow_str));
	
	if (ret < 0) {
		/* Setting not found - use default (disabled) */
		uart_flow_control_enabled = false;
	} else {
		/* Check if flow control should be enabled */
		uart_flow_control_enabled = (flow_str[0] == 'y' || flow_str[0] == 'Y');
	}
	
	/* Ensure UART flow control is disabled (we control RTS manually via GPIO) */
	struct uart_config uart_cfg;
	ret = uart_config_get(at_uart_dev, &uart_cfg);
	if (ret != 0) {
		return ret;
	}
	
	uart_cfg.flow_ctrl = UART_CFG_FLOW_CTRL_NONE;
	ret = uart_configure(at_uart_dev, &uart_cfg);
	if (ret != 0) {
		return ret;
	}
	
	/* Configure RTS pin as GPIO output if flow control is enabled */
	if (uart_flow_control_enabled) {
		if (AT_UART_RTS_PIN == 0xFF) {
			/* RTS pin not defined in devicetree - cannot enable flow control */
			LOG_WRN("RTS pin not defined in devicetree, flow control disabled");
			uart_flow_control_enabled = false;
			return -ENOTSUP;
		}
		
		if (!device_is_ready(at_uart_gpio_dev)) {
			LOG_WRN("GPIO device not ready, flow control disabled");
			uart_flow_control_enabled = false;
			return -ENODEV;
		}
		
		/* Configure RTS pin as output, active-low (1 = asserted/ready, 0 = deasserted/not ready) */
		/* Initially set to asserted (ready to receive) */
		ret = gpio_pin_configure(at_uart_gpio_dev, AT_UART_RTS_PIN, 
					   GPIO_OUTPUT_ACTIVE | GPIO_ACTIVE_LOW);
		if (ret != 0) {
			LOG_ERR("Failed to configure RTS pin %d: %d", AT_UART_RTS_PIN, ret);
			uart_flow_control_enabled = false;
			return ret;
		}
		
		uart_rts_configured = true;
		
		/* Set initial RTS state based on buffer fill level */
		at_uart_update_rts();
	} else {
		/* Flow control disabled - deconfigure RTS pin if it was configured */
		if (uart_rts_configured && AT_UART_RTS_PIN != 0xFF) {
			gpio_pin_configure(at_uart_gpio_dev, AT_UART_RTS_PIN, GPIO_DISCONNECTED);
			uart_rts_configured = false;
		}
	}
	
	return 0;
}

/* Update RTS signal based on ring buffer fill level */
static void at_uart_update_rts(void)
{
	if (!uart_flow_control_enabled || !uart_rts_configured) {
		return;
	}
	
	if (AT_UART_RTS_PIN == 0xFF) {
		return;
	}
	
	/* Get ring buffer size and calculate space available */
	size_t size = ring_buf_size_get(&at_uart_rx_ring);
	size_t capacity = AT_UART_RX_RING_SIZE;
	size_t space = capacity - size;
	
	/* Assert RTS (ready to receive) when buffer has >50% space available */
	/* Deassert RTS (not ready) when buffer has <=50% space available */
	/* Use 50% threshold to assert RTS earlier and prevent buffer overflow */
	/* Multiply first to avoid integer division precision issues */
	/* RTS is active-low: GPIO_ACTIVE_LOW means 1 = asserted (ready), 0 = deasserted (not ready) */
	bool rts_assert = (space * 100) > (capacity * 50);
	
	gpio_pin_set(at_uart_gpio_dev, AT_UART_RTS_PIN, rts_assert ? 1 : 0);
}

