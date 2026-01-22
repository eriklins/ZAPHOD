/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * UART/USB CDC ACM driver with interrupt handling
 *
 * This module implements the UART and USB CDC ACM interface for AT commands.
 * It provides interrupt-driven reception with ring buffers, hardware flow
 * control (RTS/CTS) support, and work queue-based line processing to keep
 * the interface responsive during BLE operations.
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

/* USB includes - needed for conditional compilation checks */
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/usbd_msg.h>
#include <zephyr/usb/usb_ch9.h>

LOG_MODULE_REGISTER(at_uart, CONFIG_LOG_DEFAULT_LEVEL);

/* Detect USB CDC ACM vs hardware UART */
/* Check for CDC ACM UART chosen node first (like sample uses DEVICE_DT_GET_ONE) */
#if DT_NODE_EXISTS(DT_CHOSEN(zephyr_cdc_acm_uart))
/* USB CDC ACM: use chosen node */
#define AT_UART_NODE DT_CHOSEN(zephyr_cdc_acm_uart)
#define AT_UART_IS_USB_CDC_ACM 1
#elif DT_NODE_EXISTS(DT_NODELABEL(cdc_acm_uart0))
/* USB CDC ACM: use device node from overlay (fallback) */
#define AT_UART_NODE DT_NODELABEL(cdc_acm_uart0)
#define AT_UART_IS_USB_CDC_ACM 1
#else
/* Hardware UART: use uart0 alias */
#define AT_UART_NODE DT_ALIAS(uart0)
#define AT_UART_IS_USB_CDC_ACM 0
#if !DT_NODE_HAS_STATUS(AT_UART_NODE, okay)
#error "AT command UART alias (uart0) is not enabled in the devicetree"
#endif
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

#if AT_UART_IS_USB_CDC_ACM
/* USB CDC ACM: use DEVICE_DT_GET_ONE like the sample */
static const struct device *const at_uart_dev = DEVICE_DT_GET_ONE(zephyr_cdc_acm_uart);
#else
/* Hardware UART: use DEVICE_DT_GET */
static const struct device *const at_uart_dev = DEVICE_DT_GET(AT_UART_NODE);
#endif
#if !AT_UART_IS_USB_CDC_ACM
/* GPIO device for RTS/CTS pins - support both Nordic (gpio0) and Silicon Labs (gpioa) */
#if DT_NODE_EXISTS(DT_NODELABEL(gpioa))
/* Silicon Labs boards use gpioa, gpiob, etc. */
static const struct device *const at_uart_gpio_dev = DEVICE_DT_GET(DT_NODELABEL(gpioa));
#elif DT_NODE_EXISTS(DT_NODELABEL(gpio0))
/* Nordic boards use gpio0, gpio1, etc. */
static const struct device *const at_uart_gpio_dev = DEVICE_DT_GET(DT_NODELABEL(gpio0));
#else
#error "No GPIO controller found for RTS/CTS pins"
#endif
#endif
RING_BUF_DECLARE(at_uart_rx_ring, AT_UART_RX_RING_SIZE);
RING_BUF_DECLARE(at_uart_tx_ring, AT_UART_TX_RING_SIZE);
K_SEM_DEFINE(at_uart_rx_sem, 0, AT_UART_RX_RING_SIZE);

#if AT_UART_IS_USB_CDC_ACM
/* Semaphore to wait for DTR signal from host */
K_SEM_DEFINE(at_usb_dtr_sem, 0, 1);

#ifndef CONFIG_USB_DEVICE_VID
#define CONFIG_USB_DEVICE_VID 0x2fe3
#endif
#ifndef CONFIG_USB_DEVICE_PID
#define CONFIG_USB_DEVICE_PID 0x0100
#endif
#ifndef CONFIG_USB_DEVICE_MANUFACTURER
#define CONFIG_USB_DEVICE_MANUFACTURER "Ezurio"
#endif
#ifndef CONFIG_USB_DEVICE_PRODUCT
#define CONFIG_USB_DEVICE_PRODUCT "ZAPHOD USB CDC ACM"
#endif

/* USB device context - must be defined at file scope */
USBD_DEVICE_DEFINE(at_usbd_ctx, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
		   CONFIG_USB_DEVICE_VID, CONFIG_USB_DEVICE_PID);

/* USB string descriptors */
USBD_DESC_LANG_DEFINE(at_usbd_lang);
USBD_DESC_MANUFACTURER_DEFINE(at_usbd_mfr, CONFIG_USB_DEVICE_MANUFACTURER);
USBD_DESC_PRODUCT_DEFINE(at_usbd_product, CONFIG_USB_DEVICE_PRODUCT);

/* USB configuration descriptor */
USBD_DESC_CONFIG_DEFINE(at_usbd_fs_cfg_desc, "FS Configuration");

/* USB configuration */
USBD_CONFIGURATION_DEFINE(at_usbd_fs_config, USB_SCD_SELF_POWERED, 200,
			  &at_usbd_fs_cfg_desc);

/* USB message callback to handle DTR signal and VBUS */
static void at_usb_msg_cb(struct usbd_context *const ctx, const struct usbd_msg *msg)
{
	if (usbd_can_detect_vbus(ctx)) {
		if (msg->type == USBD_MSG_VBUS_READY) {
			if (usbd_enable(ctx)) {
				LOG_ERR("Failed to enable device support");
			}
		}

		if (msg->type == USBD_MSG_VBUS_REMOVED) {
			if (usbd_disable(ctx)) {
				LOG_ERR("Failed to disable device support");
			}
		}
	}

	if (msg->type == USBD_MSG_CDC_ACM_CONTROL_LINE_STATE) {
		uint32_t dtr = 0;

		if (uart_line_ctrl_get(msg->dev, UART_LINE_CTRL_DTR, &dtr) == 0) {
			if (dtr != 0) {
				/* DTR is set - give semaphore */
				k_sem_give(&at_usb_dtr_sem);
			}
		}
	}

	if (msg->type == USBD_MSG_CDC_ACM_LINE_CODING) {
		/* Line coding changed - can be used for baudrate if needed */
	}
}

/* USB device initialization */
static int at_usb_init_device(void)
{
	int err;

	/* Register message callback first (before any other operations) */
	err = usbd_msg_register_cb(&at_usbd_ctx, at_usb_msg_cb);
	if (err) {
		LOG_ERR("Failed to register message callback");
		return err;
	}

	/* Add string descriptors */
	err = usbd_add_descriptor(&at_usbd_ctx, &at_usbd_lang);
	if (err) {
		LOG_ERR("Failed to add language descriptor");
		return err;
	}

	err = usbd_add_descriptor(&at_usbd_ctx, &at_usbd_mfr);
	if (err) {
		LOG_ERR("Failed to add manufacturer descriptor");
		return err;
	}

	err = usbd_add_descriptor(&at_usbd_ctx, &at_usbd_product);
	if (err) {
		LOG_ERR("Failed to add product descriptor");
		return err;
	}

	/* Add configuration */
	err = usbd_add_configuration(&at_usbd_ctx, USBD_SPEED_FS, &at_usbd_fs_config);
	if (err) {
		LOG_ERR("Failed to add configuration");
		return err;
	}

	/* Register CDC ACM class */
	err = usbd_register_all_classes(&at_usbd_ctx, USBD_SPEED_FS, 1, NULL);
	if (err) {
		LOG_ERR("Failed to register classes");
		return err;
	}

	/* Set device code triple for CDC ACM (0xEF = Miscellaneous, 0x02 = CDC Control, 0x01 = AT Command V.25ter) */
	usbd_device_set_code_triple(&at_usbd_ctx, USBD_SPEED_FS,
				    0xEF, 0x02, 0x01);

	/* Initialize USB device */
	err = usbd_init(&at_usbd_ctx);
	if (err) {
		LOG_ERR("Failed to initialize USB device");
		return err;
	}

	/* Enable USB device */
	if (!usbd_can_detect_vbus(&at_usbd_ctx)) {
		err = usbd_enable(&at_usbd_ctx);
		if (err) {
			LOG_ERR("Failed to enable USB device");
			return err;
		}
	}

	return 0;
}
#endif

static at_uart_line_callback_t line_callback;
static struct k_work at_uart_process_work;
/* Variables used by both USB CDC ACM and hardware UART */
static bool uart_vsp_mode_cached = false; /* Cached VSP mode state to avoid function calls in ISR */
static bool uart_work_pending = false; /* Flag to track if work needs to be scheduled */
static bool uart_sem_pending = false; /* Flag to track if semaphore needs to be given */
#if !AT_UART_IS_USB_CDC_ACM
static struct k_work at_uart_break_work;
static bool uart_flow_control_enabled = false;
static bool uart_rts_configured = false;
static bool uart_rts_last_state = true; /* Track last RTS state (true = asserted/ready) */
static bool uart_vsp_work_pending = false; /* Flag to track if VSP work needs to be scheduled */
static bool uart_rts_update_pending = false; /* Flag to track if RTS needs to be updated */
static uint8_t uart_rts_level = 10; /* RTS level: buffer fill percentage at which RTS deasserts (default 10%) */

static void at_uart_update_rts(void);
#endif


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
	
	/* Update RTS after consuming data from ring buffer (hardware UART only) */
#if !AT_UART_IS_USB_CDC_ACM
	if (uart_flow_control_enabled) {
		at_uart_update_rts();
	}
#endif
}

#if !AT_UART_IS_USB_CDC_ACM
static void at_uart_break_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Forward declaration - will be implemented in at_ble.c */
	extern int at_ble_disconnect_vsp(void);

	/* Disconnect active VSP connection */
	at_ble_disconnect_vsp();
}
#endif

static void at_uart_isr(const struct device *dev, void *user_data)
{
#if !AT_UART_IS_USB_CDC_ACM
	ARG_UNUSED(user_data);
#else
	/* USB CDC ACM: callback doesn't provide user_data */
	ARG_UNUSED(user_data);
#endif

#if !AT_UART_IS_USB_CDC_ACM
	/* Check for UART errors (including break condition) - hardware UART only */
	int err = uart_err_check(dev);
	if (err != 0) {
		/* Check if break condition is detected */
		if (err & UART_BREAK) {
			/* Only disconnect VSP if there's an active VSP connection */
			/* Use cached value to avoid function call overhead in ISR */
			if (uart_vsp_mode_cached) {
				/* Submit work to handle break (disconnect VSP) */
				k_work_submit(&at_uart_break_work);
			}
		}
		/* Other errors are ignored for now */
	}
#endif

	while (uart_irq_update(dev) && uart_irq_is_pending(dev)) {
		if (uart_irq_rx_ready(dev)) {
			uint8_t buf[16];
			int rx = uart_fifo_read(dev, buf, sizeof(buf));

			if (rx > 0) {
				uint32_t written = ring_buf_put(&at_uart_rx_ring, buf, rx);

				if (written < rx) {
					/* Buffer overflow - some data was lost */
					/* In VSP mode, this is critical - data loss occurred */
#if defined(CONFIG_LOG) && (CONFIG_LOG_DEFAULT_LEVEL >= LOG_LEVEL_WRN)
					LOG_WRN("UART RX buffer overflow, %u bytes lost", rx - written);
#endif
					
#if !AT_UART_IS_USB_CDC_ACM
					/* Trigger GPIO overflow indicator if configured */
					extern void at_ble_trigger_gpio_ovfl(void);
					at_ble_trigger_gpio_ovfl();
#endif
				}

				/* Mark that semaphore and work need to be handled if any data was written */
				if (written > 0) {
					/* Defer k_sem_give() to end of ISR to avoid multiple calls */
					uart_sem_pending = true;
					
#if !AT_UART_IS_USB_CDC_ACM
					/* Mark RTS update as pending (defer to end of ISR) */
					if (uart_flow_control_enabled) {
						uart_rts_update_pending = true;
					}
					
					/* Set flags to schedule work at end of ISR (avoid multiple schedules) */
					if (uart_vsp_mode_cached) {
						uart_vsp_work_pending = true;
					} else {
						uart_work_pending = true;
					}
#else
					/* USB CDC ACM: mark work as pending */
					uart_work_pending = true;
#endif
				}
#if !AT_UART_IS_USB_CDC_ACM
				else if (uart_flow_control_enabled) {
					/* Even if no data was written (buffer full), mark RTS update as pending */
					/* This ensures RTS reflects the current buffer state */
					uart_rts_update_pending = true;
					
					/* Still trigger VSP handler if active to try to drain buffer */
					/* Use cached value to avoid function call overhead in ISR */
					if (uart_vsp_mode_cached) {
						uart_vsp_work_pending = true;
					}
				}
#endif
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
	
	/* Defer all non-critical operations to end of ISR to minimize ISR overhead */
	
	/* Give semaphore once if any data was written (deferred from loop) */
	if (uart_sem_pending) {
		uart_sem_pending = false;
		k_sem_give(&at_uart_rx_sem);
	}
	
#if !AT_UART_IS_USB_CDC_ACM
	/* Update RTS signal once at end of ISR (deferred from loop) */
	/* Updating at end is more accurate - reflects buffer state after all data is processed */
	/* The slight delay (few microseconds) is acceptable since we process data quickly */
	if (uart_rts_update_pending) {
		uart_rts_update_pending = false;
		if (uart_flow_control_enabled) {
			at_uart_update_rts();
		}
	}
	
	/* Schedule work only once at the end of ISR to minimize work queue overhead */
	if (uart_vsp_work_pending) {
		uart_vsp_work_pending = false;
		/* Forward declaration - will be implemented in at_ble.c */
		extern void at_ble_vsp_trigger_uart_forward(void);
		at_ble_vsp_trigger_uart_forward();
	} else if (uart_work_pending) {
		uart_work_pending = false;
		k_work_submit(&at_uart_process_work);
	}
#else
	/* Schedule work only once at the end of ISR to minimize work queue overhead */
	if (uart_work_pending) {
		uart_work_pending = false;
		k_work_submit(&at_uart_process_work);
	}
#endif
}

int at_uart_init(void)
{
#if AT_UART_IS_USB_CDC_ACM
	int ret;

	/* Initialize USB device manually (like sample) */
	ret = at_usb_init_device();
	if (ret != 0) {
		LOG_ERR("Failed to initialize USB device");
		return ret;
	}

	/* Wait for CDC ACM device to be ready */
	int wait_count = 0;
	const int max_wait = 200; /* Wait up to 2 seconds (200 * 10ms) */
	while (!device_is_ready(at_uart_dev) && wait_count < max_wait) {
		k_msleep(10);
		wait_count++;
	}

	if (!device_is_ready(at_uart_dev)) {
		LOG_ERR("USB CDC ACM device not ready after %d ms", wait_count * 10);
		return -ENODEV;
	}

	/* Check if DTR is already set */
	uint32_t dtr = 0;
	if (uart_line_ctrl_get(at_uart_dev, UART_LINE_CTRL_DTR, &dtr) == 0 && dtr != 0) {
		LOG_INF("USB CDC ACM DTR already set");
		k_sem_give(&at_usb_dtr_sem);
	}

	/* Wait for DTR signal from host (via USB message callback) */
	LOG_INF("Waiting for USB CDC ACM DTR signal...");
	ret = k_sem_take(&at_usb_dtr_sem, K_SECONDS(5));
	if (ret != 0) {
		LOG_WRN("USB CDC ACM: DTR not set after 5 seconds, continuing anyway");
	} else {
		LOG_INF("USB CDC ACM DTR signal received");
	}

	/* Set DCD and DSR (as per sample) - they are optional but help terminal programs recognize connection */
	ret = uart_line_ctrl_set(at_uart_dev, UART_LINE_CTRL_DCD, 1);
	if (ret != 0) {
		LOG_WRN("Failed to set DCD, ret code %d", ret);
	}

	ret = uart_line_ctrl_set(at_uart_dev, UART_LINE_CTRL_DSR, 1);
	if (ret != 0) {
		LOG_WRN("Failed to set DSR, ret code %d", ret);
	}

	/* Wait 100ms for the host to do all settings (as per sample) */
	k_msleep(100);
#else
	/* Hardware UART: Check if device is ready */
	if (!device_is_ready(at_uart_dev)) {
		return -ENODEV;
	}
#endif

	ring_buf_reset(&at_uart_rx_ring);
	ring_buf_reset(&at_uart_tx_ring);
	line_callback = NULL;
	k_work_init(&at_uart_process_work, at_uart_process_work_handler);
#if !AT_UART_IS_USB_CDC_ACM
	k_work_init(&at_uart_break_work, at_uart_break_handler);
#endif
#if AT_UART_IS_USB_CDC_ACM
	/* USB CDC ACM: use uart_irq_callback_set (no user_data) like sample */
	uart_irq_callback_set(at_uart_dev, at_uart_isr);
#else
	/* Hardware UART: use uart_irq_callback_user_data_set */
	uart_irq_callback_user_data_set(at_uart_dev, at_uart_isr, NULL);
	uart_irq_err_enable(at_uart_dev);
#endif
	uart_irq_rx_enable(at_uart_dev);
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
		/* Buffer full - TX overflow detected */
		LOG_WRN("UART TX buffer overflow, %u bytes lost", len - written);
#if !AT_UART_IS_USB_CDC_ACM
		/* Trigger GPIO overflow indicator if configured */
		extern void at_ble_trigger_gpio_ovfl(void);
		at_ble_trigger_gpio_ovfl();
#endif
	}

	/* Queue carriage return */
	uint8_t cr = '\r';
	written = ring_buf_put(&at_uart_tx_ring, &cr, 1);
	if (written < 1) {
		/* Buffer full - TX overflow detected */
		LOG_WRN("UART TX buffer overflow, CR byte lost");
#if !AT_UART_IS_USB_CDC_ACM
		/* Trigger GPIO overflow indicator if configured */
		extern void at_ble_trigger_gpio_ovfl(void);
		at_ble_trigger_gpio_ovfl();
#endif
	}

	/* Enable TX interrupt to start transmission */
	uart_irq_tx_enable(at_uart_dev);

	return 0;
}

int at_uart_send_line_blocking(const char *line, uint32_t timeout_ms)
{
	if ((line == NULL) || !device_is_ready(at_uart_dev)) {
		return -EINVAL;
	}

	/* Calculate required space: line length + 1 byte for CR */
	size_t required = strlen(line) + 1;
	
	/* Get buffer capacity (use constant) and current size */
	uint32_t capacity = AT_UART_TX_RING_SIZE;
	uint32_t used = ring_buf_size_get(&at_uart_tx_ring);
	uint32_t available = capacity - used;

	/* Wait for sufficient space with timeout */
	uint32_t wait_count = 0;
	while (available < required && wait_count < timeout_ms) {
		k_msleep(1);
		wait_count++;
		used = ring_buf_size_get(&at_uart_tx_ring);
		available = capacity - used;
	}

	if (available < required) {
		/* Timeout - buffer still doesn't have enough space */
		return -ETIMEDOUT;
	}

	/* Queue the line data to TX ring buffer */
	size_t len = strlen(line);
	uint32_t written = ring_buf_put(&at_uart_tx_ring, (const uint8_t *)line, len);
	if (written < len) {
		/* This shouldn't happen after waiting, but handle it */
		LOG_WRN("UART TX buffer overflow after wait, %u bytes lost", len - written);
#if !AT_UART_IS_USB_CDC_ACM
		/* Trigger GPIO overflow indicator if configured */
		extern void at_ble_trigger_gpio_ovfl(void);
		at_ble_trigger_gpio_ovfl();
#endif
		return -ENOSPC;
	}

	/* Queue carriage return */
	uint8_t cr = '\r';
	written = ring_buf_put(&at_uart_tx_ring, &cr, 1);
	if (written < 1) {
		/* This shouldn't happen after waiting, but handle it */
		LOG_WRN("UART TX buffer overflow after wait, CR byte lost");
#if !AT_UART_IS_USB_CDC_ACM
		/* Trigger GPIO overflow indicator if configured */
		extern void at_ble_trigger_gpio_ovfl(void);
		at_ble_trigger_gpio_ovfl();
#endif
		return -ENOSPC;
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
	
	if (written < len) {
		/* Buffer full - TX overflow detected */
		LOG_WRN("UART TX buffer overflow, %u bytes lost", len - written);
#if !AT_UART_IS_USB_CDC_ACM
		/* Trigger GPIO overflow indicator if configured */
		extern void at_ble_trigger_gpio_ovfl(void);
		at_ble_trigger_gpio_ovfl();
#endif
	}
	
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
	/* Return cached value - updated by at_uart_update_vsp_mode_cache() */
	return uart_vsp_mode_cached;
}

/* Update cached VSP mode state (called from at_ble.c when VSP mode changes) */
void at_uart_update_vsp_mode_cache(bool vsp_mode_active)
{
	uart_vsp_mode_cached = vsp_mode_active;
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

	/* Update RTS signal after reading data (buffer now has more space) - hardware UART only */
#if !AT_UART_IS_USB_CDC_ACM
	if (count > 0) {
		at_uart_update_rts();
	}
#endif

	return count;
}

/* Apply uart_flow setting from ATS configuration */
int at_uart_apply_flow_control_setting(void)
{
#if AT_UART_IS_USB_CDC_ACM
	/* USB CDC ACM: Flow control is handled automatically by USB stack */
	return 0;
#else
	char flow_str[4];
	int ret = at_settings_get_string("uart_flow", flow_str, sizeof(flow_str));
	
	if (ret < 0) {
		/* Setting not found - use default (disabled) */
		uart_flow_control_enabled = false;
	} else {
		/* Check if flow control should be enabled */
		uart_flow_control_enabled = (flow_str[0] == 'y' || flow_str[0] == 'Y');
	}
	
	/* Read RTS level setting (buffer fill percentage at which RTS deasserts) */
	int32_t threshold_val;
	ret = at_settings_get("uart_rts_level", &threshold_val);
	if (ret == 0) {
		/* Valid range is 1-100, but at_settings_get already validates */
		uart_rts_level = (uint8_t)threshold_val;
	} else {
		/* Use default if not set */
		uart_rts_level = 10;
	}
	
	/* Ensure UART flow control is disabled (we control RTS manually via GPIO) */
	struct uart_config uart_cfg;
	ret = uart_config_get(at_uart_dev, &uart_cfg);
	if (ret != 0) {
		return ret;
	}
	
	uart_cfg.flow_ctrl = UART_CFG_FLOW_CTRL_NONE;
	
	/* Disable IRQs during reconfigure (like at_uart_set_baudrate does) */
	uart_irq_rx_disable(at_uart_dev);
	uart_irq_tx_disable(at_uart_dev);
	uart_irq_err_disable(at_uart_dev);
	
	ret = uart_configure(at_uart_dev, &uart_cfg);
	
	/* Re-enable RX/ERR interrupts after reconfigure (like at_uart_set_baudrate does) */
	uart_irq_rx_enable(at_uart_dev);
	uart_irq_err_enable(at_uart_dev);
	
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
		
		/* Initialize last RTS state based on current buffer fill level */
		size_t size = ring_buf_size_get(&at_uart_rx_ring);
		size_t capacity = AT_UART_RX_RING_SIZE;
		/* RTS asserts when buffer fill level is below threshold */
		/* Threshold is buffer fill percentage (e.g., 25 = RTS deasserts at 25% full) */
		uart_rts_last_state = (size * 100) < (capacity * uart_rts_level);
		
		/* Set initial RTS state based on buffer fill level */
		gpio_pin_set(at_uart_gpio_dev, AT_UART_RTS_PIN, uart_rts_last_state ? 1 : 0);
	} else {
		/* Flow control disabled - deconfigure RTS pin if it was configured */
		if (uart_rts_configured && AT_UART_RTS_PIN != 0xFF) {
			gpio_pin_configure(at_uart_gpio_dev, AT_UART_RTS_PIN, GPIO_DISCONNECTED);
			uart_rts_configured = false;
		}
	}
	
	return 0;
#endif
}

/* Update RTS signal based on ring buffer fill level (hardware UART only) */
/* Only updates GPIO if the state has changed to minimize ISR overhead */
#if !AT_UART_IS_USB_CDC_ACM
static void at_uart_update_rts(void)
{
	if (!uart_flow_control_enabled || !uart_rts_configured) {
		return;
	}
	
	if (AT_UART_RTS_PIN == 0xFF) {
		return;
	}
	
	/* Get ring buffer size and calculate buffer fill level */
	size_t size = ring_buf_size_get(&at_uart_rx_ring);
	size_t capacity = AT_UART_RX_RING_SIZE;
	
	/* Assert RTS (ready to receive) when buffer fill level is below threshold */
	/* Deassert RTS (not ready) when buffer fill level reaches or exceeds threshold */
	/* Threshold is buffer fill percentage (e.g., 25 = RTS deasserts at 25% full) */
	/* Multiply first to avoid integer division precision issues */
	/* RTS is active-low: GPIO_ACTIVE_LOW means 1 = asserted (ready), 0 = deasserted (not ready) */
	bool rts_assert = (size * 100) < (capacity * uart_rts_level);
	
	/* Only update GPIO if state has changed to minimize ISR overhead */
	if (rts_assert != uart_rts_last_state) {
		gpio_pin_set(at_uart_gpio_dev, AT_UART_RTS_PIN, rts_assert ? 1 : 0);
		uart_rts_last_state = rts_assert;
	}
}
#endif

bool at_uart_is_usb_cdc_acm(void)
{
	return AT_UART_IS_USB_CDC_ACM != 0;
}

const struct device *at_uart_get_device(void)
{
	return at_uart_dev;
}

