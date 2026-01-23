/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * Main application and AT command processor
 *
 * This module implements the main application entry point and AT command
 * parsing/processing. It handles all AT commands including:
 * - Basic commands (AT, ATZ, ATI)
 * - ATS configuration commands
 * - BLE scanning, connection, and GATT commands
 * - Advertising and GATT server commands
 * - Pairing, bonding, and security commands
 * - GPIO runtime configuration commands
 * - NFC commands (if enabled)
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

#include <stdbool.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>
#include <zephyr/version.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/l2cap.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <soc.h>
#include <zephyr/random/random.h>

#include "at_uart.h"
#include "at_ble.h"
#include "at_settings.h"
#include <zephyr/drivers/uart.h>

#define APP_NAME "ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices"

#include "version.h"

#if defined(CONFIG_ZAPHOD_NFC_T2T)
#include "at_nfc.h"
#endif


#define AT_CMD_BUFFER_LEN 1280
#define AT_GPIO_MAX_CFG 16

enum at_gpio_mode {
	AT_GPIO_MODE_NONE = 0,
	AT_GPIO_MODE_DIN,
	AT_GPIO_MODE_DOUT,
	AT_GPIO_MODE_PWM,
	AT_GPIO_MODE_AIN,
};

struct at_gpio_cfg_entry {
	bool in_use;
	uint8_t controller;
	uint8_t pin;
	enum at_gpio_mode mode;
	const struct device *gpio_dev;
	uint32_t pwm_freq_hz;
	uint8_t pwm_duty_percent;
	int last_level;
	bool int_enabled;
	uint32_t int_flags;
	struct gpio_callback int_cb;
	struct k_work int_work;
};

#if DT_NODE_EXISTS(DT_NODELABEL(gpio0))
static const struct device *at_gpio_controllers[10] = {
	[0] = DEVICE_DT_GET(DT_NODELABEL(gpio0)),
#if DT_NODE_EXISTS(DT_NODELABEL(gpio1))
	[1] = DEVICE_DT_GET(DT_NODELABEL(gpio1)),
#else
	[1] = NULL,
#endif
#if DT_NODE_EXISTS(DT_NODELABEL(gpio2))
	[2] = DEVICE_DT_GET(DT_NODELABEL(gpio2)),
#else
	[2] = NULL,
#endif
	[3] = NULL,
	[4] = NULL,
	[5] = NULL,
	[6] = NULL,
	[7] = NULL,
	[8] = NULL,
#if DT_NODE_EXISTS(DT_NODELABEL(gpio9))
	[9] = DEVICE_DT_GET(DT_NODELABEL(gpio9)),
#else
	[9] = NULL,
#endif
};
#elif DT_NODE_EXISTS(DT_NODELABEL(gpio1))
static const struct device *at_gpio_controllers[10] = {
	[0] = NULL,
	[1] = DEVICE_DT_GET(DT_NODELABEL(gpio1)),
#if DT_NODE_EXISTS(DT_NODELABEL(gpio2))
	[2] = DEVICE_DT_GET(DT_NODELABEL(gpio2)),
#else
	[2] = NULL,
#endif
	[3] = NULL,
	[4] = NULL,
	[5] = NULL,
	[6] = NULL,
	[7] = NULL,
	[8] = NULL,
#if DT_NODE_EXISTS(DT_NODELABEL(gpio9))
	[9] = DEVICE_DT_GET(DT_NODELABEL(gpio9)),
#else
	[9] = NULL,
#endif
};
#else
static const struct device *at_gpio_controllers[10] = {
	[0] = NULL, [1] = NULL, [2] = NULL, [3] = NULL, [4] = NULL,
	[5] = NULL, [6] = NULL, [7] = NULL, [8] = NULL, [9] = NULL,
};
#endif

static struct at_gpio_cfg_entry at_gpio_cfg[AT_GPIO_MAX_CFG];

/* Case-insensitive string comparison helper */
static int strncasecmp_local(const char *s1, const char *s2, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned char c1 = (unsigned char)toupper((unsigned char)s1[i]);
		unsigned char c2 = (unsigned char)toupper((unsigned char)s2[i]);
		if (c1 != c2) {
			return (int)c1 - (int)c2;
		}
		if (s1[i] == '\0') {
			return 0;
		}
	}
	return 0;
}

static int parse_ctrl_pin(const char *str, uint8_t *out_ctrl, uint8_t *out_pin)
{
	if (str == NULL || out_ctrl == NULL || out_pin == NULL) {
		return -EINVAL;
	}

	const char *dot = strchr(str, '.');
	if (dot == NULL) {
		return -EINVAL;
	}

	char ctrl_buf[8];
	char pin_buf[8];

	size_t ctrl_len = dot - str;
	if (ctrl_len == 0 || ctrl_len >= sizeof(ctrl_buf)) {
		return -EINVAL;
	}
	memcpy(ctrl_buf, str, ctrl_len);
	ctrl_buf[ctrl_len] = '\0';

	const char *pin_str = dot + 1;
	const char *end = pin_str;
	while (*end != '\0' && *end != '=' && !isspace((unsigned char)*end) && *end != ',') {
		end++;
	}
	size_t pin_len = end - pin_str;
	if (pin_len == 0 || pin_len >= sizeof(pin_buf)) {
		return -EINVAL;
	}
	memcpy(pin_buf, pin_str, pin_len);
	pin_buf[pin_len] = '\0';

	char *eptr;
	unsigned long ctrl = strtoul(ctrl_buf, &eptr, 10);
	if (*eptr != '\0' || ctrl > 9) {
		return -EINVAL;
	}
	unsigned long pin = strtoul(pin_buf, &eptr, 10);
	if (*eptr != '\0' || pin > 255) {
		return -EINVAL;
	}

	*out_ctrl = (uint8_t)ctrl;
	*out_pin = (uint8_t)pin;
	return 0;
}

static void gpio_int_work_handler(struct k_work *work);

static struct at_gpio_cfg_entry *gpio_cfg_find(uint8_t ctrl, uint8_t pin)
{
	for (size_t i = 0; i < AT_GPIO_MAX_CFG; i++) {
		if (at_gpio_cfg[i].in_use &&
		    at_gpio_cfg[i].controller == ctrl &&
		    at_gpio_cfg[i].pin == pin) {
			return &at_gpio_cfg[i];
		}
	}
	return NULL;
}

static struct at_gpio_cfg_entry *gpio_cfg_alloc(uint8_t ctrl, uint8_t pin)
{
	struct at_gpio_cfg_entry *e = gpio_cfg_find(ctrl, pin);
	if (e != NULL) {
		return e;
	}
	for (size_t i = 0; i < AT_GPIO_MAX_CFG; i++) {
		if (!at_gpio_cfg[i].in_use) {
			at_gpio_cfg[i].in_use = true;
			at_gpio_cfg[i].controller = ctrl;
			at_gpio_cfg[i].pin = pin;
			at_gpio_cfg[i].mode = AT_GPIO_MODE_NONE;
			at_gpio_cfg[i].gpio_dev = NULL;
			at_gpio_cfg[i].pwm_freq_hz = 0;
			at_gpio_cfg[i].pwm_duty_percent = 0;
			at_gpio_cfg[i].last_level = 0;
			at_gpio_cfg[i].int_enabled = false;
			at_gpio_cfg[i].int_flags = GPIO_INT_DISABLE;
			memset(&at_gpio_cfg[i].int_cb, 0, sizeof(at_gpio_cfg[i].int_cb));
			k_work_init(&at_gpio_cfg[i].int_work, gpio_int_work_handler);
			return &at_gpio_cfg[i];
		}
	}
	return NULL;
}

static void gpio_cfg_disable_interrupt(struct at_gpio_cfg_entry *cfg)
{
	if (cfg == NULL || !cfg->int_enabled) {
		return;
	}

	gpio_pin_interrupt_configure(cfg->gpio_dev, cfg->pin, GPIO_INT_DISABLE);
	gpio_remove_callback(cfg->gpio_dev, &cfg->int_cb);
	cfg->int_enabled = false;
	cfg->int_flags = GPIO_INT_DISABLE;
}

static void gpio_int_work_handler(struct k_work *work)
{
	struct at_gpio_cfg_entry *cfg = CONTAINER_OF(work, struct at_gpio_cfg_entry, int_work);

	if (!cfg->in_use || cfg->mode != AT_GPIO_MODE_DIN) {
		return;
	}

	int val = gpio_pin_get(cfg->gpio_dev, cfg->pin);
	if (val < 0) {
		return;
	}

	char msg[32];
	snprintf(msg, sizeof(msg), "GPIOINT %u.%u=%s", cfg->controller, cfg->pin, val ? "hi" : "lo");
	at_uart_send_line(msg);
}

static void gpio_int_callback(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(pins);

	struct at_gpio_cfg_entry *cfg = CONTAINER_OF(cb, struct at_gpio_cfg_entry, int_cb);
	(void)k_work_submit(&cfg->int_work);
}

static int gpio_cfg_enable_interrupt(struct at_gpio_cfg_entry *cfg, uint32_t int_flags)
{
	int ret;

	if (cfg == NULL || cfg->gpio_dev == NULL) {
		return -EINVAL;
	}

	/* Ensure callbacks are fresh */
	gpio_cfg_disable_interrupt(cfg);

	gpio_init_callback(&cfg->int_cb, gpio_int_callback, BIT(cfg->pin));
	ret = gpio_add_callback(cfg->gpio_dev, &cfg->int_cb);
	if (ret != 0) {
		return ret;
	}

	ret = gpio_pin_interrupt_configure(cfg->gpio_dev, cfg->pin, int_flags);
	if (ret != 0) {
		gpio_remove_callback(cfg->gpio_dev, &cfg->int_cb);
		return ret;
	}

	cfg->int_enabled = true;
	cfg->int_flags = int_flags;
	return 0;
}

/* Normalize AT command by handling spaces and case */
static void at_normalize_command(char *cmd, size_t cmd_len)
{
	size_t i, j = 0;
	bool in_at = true;
	bool after_at = false;

	/* First pass: convert to uppercase and handle "AT" prefix */
	for (i = 0; i < cmd_len && cmd[i] != '\0'; i++) {
		if (in_at && (cmd[i] == 'A' || cmd[i] == 'a')) {
			if (i + 1 < cmd_len && (cmd[i + 1] == 'T' || cmd[i + 1] == 't')) {
				cmd[j++] = 'A';
				cmd[j++] = 'T';
				i++; /* Skip the 'T' */
				in_at = false;
				after_at = true;
				continue;
			}
		}

		if (after_at && isspace((unsigned char)cmd[i])) {
			/* Skip spaces immediately after "AT" */
			continue;
		}

		if (after_at) {
			after_at = false;
		}

		cmd[j++] = (char)toupper((unsigned char)cmd[i]);
	}

	cmd[j] = '\0';
}

static const char *const at_quotes[] = {
	"ZAPHOD: Making radios do improbable things since 2025.", "If you can read this, your RF path probably works.",
	"Somewhere, a PHY is negotiating in your favor.", "BLE: Because wires are for test jigs.", 
	"Unexpected OK is the best kind of OK.", "Behind every failed connection is a missing parameter.",
	"Every dBm counts. So do your coffee shots.", "PHY says yes, security says no.", 
	"Advertise, connect, disconnect, repeat. It's not a bug, it's discovery.", "Latency is just your packets sightseeing.",
	"Duty cycle low, expectations high.", "If it works over the air, you've already done the hard part."
	
};
#define AT_QUOTE_COUNT (sizeof(at_quotes) / sizeof(at_quotes[0]))

static const char *const at_cfe_mug[] = {
	"                       .", "                        `:.", "                          `:.", "                  .:'     ,::",
	"                 .:'      ;:'", "                 ::      ;:'", "                  :    .:'", "                   `.  :.",
	"          _________________________", "         : _ _ _ _ _ _ _ _ _ _ _ _ :", "     ,---:\".\".\".\".\".\".\".\".\".\".\".\".\":",
	"    : ,'\"`::.:.:.:.:.:.:.:.:.:.:.::'", "    `.`.  `:-===-===-===-===-===-:'", "      `.`-._:                   :",
	"        `-.__`.               ,'", "    ,--------`\"`-------------'--------.", "     `\"--.__                   __.--\"'",
	"            `\"\"-------------\"\"'",
};
#define AT_CFE_MUG_LINES (sizeof(at_cfe_mug) / sizeof(at_cfe_mug[0]))

static void at_process_command(const char *cmd)
{
	char normalized[AT_CMD_BUFFER_LEN];
	const char *original_cmd = cmd; /* Keep original for parameter parsing */
	size_t len = strlen(cmd);

	if (len >= sizeof(normalized)) {
		at_uart_send_line("ERROR");
		return;
	}

	strncpy(normalized, cmd, sizeof(normalized) - 1);
	normalized[sizeof(normalized) - 1] = '\0';
	at_normalize_command(normalized, sizeof(normalized));

	/* Check for basic AT command */
	if (strcmp(normalized, "AT") == 0) {
		at_uart_send_line("OK");
		return;
	}

	/* Check for ATZ (reset) */
	if (strcmp(normalized, "ATZ") == 0) {
		sys_reboot(SYS_REBOOT_COLD);
		return;
	}

#if defined(CONFIG_ZAPHOD_NFC_T2T)
	/* Check for AT+NFCADD: append an NFC record.
	 *
	 * Syntax (case-insensitive):
	 *   AT+NFCADD <text>
	 *   AT+NFCADD "text with spaces"
	 *   AT+NFCADD type=text,<text>
	 *   AT+NFCADD type=uri,<uri>
	 *
	 * The command appends a new record to the internal NFC record table
	 * and returns the 0-based index of the added record:
	 *   OK,id=<n>
	 */
	if (strncmp(normalized, "AT+NFCADD", 9) == 0) {
		const char *param_str = original_cmd;
		enum at_nfc_rec_type rec_type = AT_NFC_REC_TYPE_TEXT;
		bool has_type = false;
		bool has_lang = false;
		char lang_code[2];
		const char *text_start;
		const char *text_end;
		size_t text_len;
		int idx;

		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+NFCADD" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "NFCADD", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+NFCADD" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Optional leading "type=<text|uri>," prefix. If not present,
		 * we fall back to legacy syntax where everything is TEXT.
		 */
		if (strncasecmp_local(param_str, "type=", 5) == 0) {
			param_str += 5;

			if (strncasecmp_local(param_str, "text", 4) == 0) {
				rec_type = AT_NFC_REC_TYPE_TEXT;
				param_str += 4;
				has_type = true;
			} else if (strncasecmp_local(param_str, "uri", 3) == 0) {
				rec_type = AT_NFC_REC_TYPE_URI;
				param_str += 3;
				has_type = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip spaces, then require a comma before the data. */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str != ',') {
				at_uart_send_line("ERROR");
				return;
			}
			param_str++;

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
		}

		/* Optional "lang=\"cc\"," parameter for TEXT records. This can
		 * be used with or without an explicit type=text (default type
		 * is TEXT when no type is given).
		 */
		if (rec_type == AT_NFC_REC_TYPE_TEXT &&
		    strncasecmp_local(param_str, "lang=", 5) == 0) {
			const char *lang_start;
			const char *lang_end;

			param_str += 5;

			/* Parse 2-character language code, quoted or unquoted. */
			if (*param_str == '"') {
				param_str++;
				lang_start = param_str;
				lang_end = strchr(lang_start, '"');
				if (lang_end == NULL || (lang_end - lang_start) != 2) {
					at_uart_send_line("ERROR");
					return;
				}
				lang_code[0] = lang_start[0];
				lang_code[1] = lang_start[1];
				param_str = lang_end + 1;
			} else {
				lang_start = param_str;
				lang_end = lang_start;
				while (*lang_end != '\0' && *lang_end != ',' &&
				       !isspace((unsigned char)*lang_end)) {
					lang_end++;
				}
				if ((lang_end - lang_start) != 2) {
					at_uart_send_line("ERROR");
					return;
				}
				lang_code[0] = lang_start[0];
				lang_code[1] = lang_start[1];
				param_str = lang_end;
			}

			/* Skip spaces, require comma before payload. */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str != ',') {
				at_uart_send_line("ERROR");
				return;
			}
			param_str++;

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			has_lang = true;
		}

		/* Everything to end-of-line is treated as payload, optionally quoted. */
		text_start = param_str;

		if (*text_start == '"') {
			text_start++;
			text_end = strchr(text_start, '"');
			if (text_end == NULL) {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			/* Unquoted: use up to end of string, trimming trailing whitespace. */
			text_end = text_start + strlen(text_start);
			while (text_end > text_start &&
			       (text_end[-1] == ' ' || text_end[-1] == '\t' ||
				text_end[-1] == '\r' || text_end[-1] == '\n')) {
				text_end--;
			}
		}

		if (text_end <= text_start) {
			at_uart_send_line("ERROR");
			return;
		}

		text_len = (size_t)(text_end - text_start);

		/* Legacy behavior: if no explicit type= was given, default to TEXT. */
		if (!has_type) {
			rec_type = AT_NFC_REC_TYPE_TEXT;
		}

		if (at_nfc_add_record(rec_type,
				      text_start,
				      text_len,
				      (has_lang ? lang_code : NULL),
				      (has_lang ? 2U : 0U),
				      &idx) != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		char resp[24];
		snprintf(resp, sizeof(resp), "OK,id=%d", idx);
		at_uart_send_line(resp);
		return;
	}

	/* Check for AT+NFCCLR: clear NFC payload configuration. */
	if (strcmp(normalized, "AT+NFCCLR") == 0) {
		if (at_nfc_clear() != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+NFCREG: encode and register current payload. */
	if (strcmp(normalized, "AT+NFCREG") == 0) {
		if (at_nfc_register_payload() != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+NFCSTART: start NFC tag emulation. */
	if (strcmp(normalized, "AT+NFCSTART") == 0) {
		if (at_nfc_start() != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+NFCSTOP: stop NFC tag emulation. */
	if (strcmp(normalized, "AT+NFCSTOP") == 0) {
		if (at_nfc_stop() != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+NFCCHANGE: modify an existing NFC record by index.
	 *
	 * Syntax (case-insensitive):
	 *   AT+NFCCHANGE idx=<n>,<text>
	 *   AT+NFCCHANGE idx=<n>,"text with spaces"
	 *   AT+NFCCHANGE idx=<n>,type=<text|uri>,<payload>
	 *
	 * If 'type=' is omitted, the existing record type is preserved.
	 * The payload always replaces the current record data.
	 */
	if (strncmp(normalized, "AT+NFCCHANGE", 12) == 0) {
		const char *param_str = original_cmd;
		long idx_val;
		int idx;
		bool has_type = false;
		enum at_nfc_rec_type rec_type = AT_NFC_REC_TYPE_TEXT;
		const char *text_start;
		const char *text_end;
		size_t text_len;

		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+NFCCHANGE" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "NFCCHANGE", 9) == 0) {
				param_str += 9;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+NFCCHANGE" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse id=<n> (preferred) or idx=<n> (backwards compatible)
		 * first (mandatory).
		 */
		if (strncasecmp_local(param_str, "id=", 3) == 0) {
			param_str += 3;
		} else if (strncasecmp_local(param_str, "idx=", 4) == 0) {
			param_str += 4;
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		{
			char *endptr;
			idx_val = strtol(param_str, &endptr, 10);
			if (endptr == param_str || idx_val < 0 || idx_val > INT_MAX) {
				at_uart_send_line("ERROR");
				return;
			}
			idx = (int)idx_val;
			param_str = endptr;
		}

		/* Skip spaces, expect a comma before the payload and optional type. */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		if (*param_str != ',') {
			at_uart_send_line("ERROR");
			return;
		}
		param_str++;

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Optional "type=<text|uri>," before the payload. */
		if (strncasecmp_local(param_str, "type=", 5) == 0) {
			param_str += 5;

			if (strncasecmp_local(param_str, "text", 4) == 0) {
				rec_type = AT_NFC_REC_TYPE_TEXT;
				param_str += 4;
				has_type = true;
			} else if (strncasecmp_local(param_str, "uri", 3) == 0) {
				rec_type = AT_NFC_REC_TYPE_URI;
				param_str += 3;
				has_type = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str != ',') {
				at_uart_send_line("ERROR");
				return;
			}
			param_str++;

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
		}

		/* Everything to end-of-line is treated as payload, optionally quoted. */
		text_start = param_str;

		if (*text_start == '"') {
			text_start++;
			text_end = strchr(text_start, '"');
			if (text_end == NULL) {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			/* Unquoted: use up to end of string, trimming trailing whitespace. */
			text_end = text_start + strlen(text_start);
			while (text_end > text_start &&
			       (text_end[-1] == ' ' || text_end[-1] == '\t' ||
				text_end[-1] == '\r' || text_end[-1] == '\n')) {
				text_end--;
			}
		}

		if (text_end <= text_start) {
			at_uart_send_line("ERROR");
			return;
		}

		text_len = (size_t)(text_end - text_start);

		if (at_nfc_change_record(idx,
					 has_type ? 1 : 0,
					 rec_type,
					 text_start,
					 text_len) != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}
#endif

	/* Check for AT+QUOTE (hidden fortune-cookie easter egg) */
	if (strcmp(normalized, "AT+QUOTE") == 0) {
		if (AT_QUOTE_COUNT > 0U) {
			uint32_t r = sys_rand32_get();
			size_t idx = (size_t)(r % AT_QUOTE_COUNT);

			at_uart_send_line(at_quotes[idx]);
		} else {
			at_uart_send_line("No fortune today.");
		}
		return;
	}

	/* Check for AT+COFFEE (hidden coffee mug easter egg) */
	if (strcmp(normalized, "AT+COFFEE") == 0) {
		/* Use blocking version to ensure complete output at any baud rate */
		/* Coffee mug lines are long (~50-60 bytes each), so use 2000ms timeout per line */
		for (size_t i = 0; i < AT_CFE_MUG_LINES; i++) {
			at_uart_send_line_blocking(at_cfe_mug[i], 2000);
		}
		return;
	}

	/* Check for ATI command with parameter */
	if (strncmp(normalized, "ATI", 3) == 0) {
		const char *param_str = normalized + 3;

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "ATI" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* If "ATI ?" is requested, list available info keys */
		if (*param_str == '?') {
#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
			static const char info_keys[] =
				"name, board, app_ver, zep_ver, ble_mac, phys, "
				"max_conn, max_paired, max_mtu, dle_supported, tx_power";
#else
			static const char info_keys[] =
				"name, board, app_ver, zep_ver, ble_mac, phys, "
				"max_conn, max_paired, max_mtu, dle_supported";
#endif
			at_uart_send_line(info_keys);
			return;
		}

		/* Check if there's a parameter */
		if (*param_str == '\0') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Extract the parameter name (case-insensitive) */
		const char *key_start = param_str;
		const char *key_end = param_str;

		/* Find the end of the key (whitespace or end of string) */
		while (*key_end != '\0' && !isspace((unsigned char)*key_end)) {
			key_end++;
		}

		/* Check if there's any trailing non-whitespace after the key */
		const char *trailing = key_end;
		while (*trailing == ' ' || *trailing == '\t') {
			trailing++;
		}
		if (*trailing != '\0') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Extract key and convert to lowercase for comparison */
		size_t key_len = key_end - key_start;
		if (key_len == 0 || key_len >= 32) {
			at_uart_send_line("ERROR");
			return;
		}

		char key_buf[32];
		memcpy(key_buf, key_start, key_len);
		key_buf[key_len] = '\0';

		/* Convert to lowercase for case-insensitive comparison */
		for (size_t i = 0; i < key_len; i++) {
			key_buf[i] = (char)tolower((unsigned char)key_buf[i]);
		}

		/* Handle different parameter keys (case-insensitive) */
		if (strcmp(key_buf, "name") == 0) {
			at_uart_send_line(APP_NAME);
			return;
		}

		if (strcmp(key_buf, "board") == 0) {
			at_uart_send_line(CONFIG_BOARD);
			return;
		}

		if (strcmp(key_buf, "app_ver") == 0) {
			at_uart_send_line(ZAPHOD_VERSION);
			return;
		}

		if (strcmp(key_buf, "zep_ver") == 0) {
			at_uart_send_line(KERNEL_VERSION_STRING);
			return;
		}

		if (strcmp(key_buf, "ble_mac") == 0) {
			char mac_str[13];
			bt_addr_le_t addrs[1];
			size_t count = 1;

			/* Read static address using Zephyr API (works on all targets, including nRF5340)
			 * bt_id_get() retrieves the identity address(es), which includes the static address
			 */
			bt_id_get(addrs, &count);

			if (count == 0) {
				at_uart_send_line("ERROR");
				return;
			}

			/* Format MAC address as XXXXXXXXXXXX (no colons)
			 * bt_addr_le_t stores address in little-endian format (val[0] is LSB, val[5] is MSB)
			 * Display in standard order (MSB first): val[5] val[4] val[3] val[2] val[1] val[0]
			 */
			snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
				 addrs[0].a.val[5],
				 addrs[0].a.val[4],
				 addrs[0].a.val[3],
				 addrs[0].a.val[2],
				 addrs[0].a.val[1],
				 addrs[0].a.val[0]);
			at_uart_send_line(mac_str);
			return;
		}

		if (strcmp(key_buf, "phys") == 0) {
			char phys_str[32];
			uint8_t phys_mask = at_get_supported_phys();
			size_t len = 0;

			/* Build pipe-separated list of supported PHYs */
			if (phys_mask & BIT(0)) {
				len += snprintf(phys_str + len, sizeof(phys_str) - len, "1mphy");
			}
			if (phys_mask & BIT(1)) {
				if (len > 0) {
					len += snprintf(phys_str + len, sizeof(phys_str) - len, "|");
				}
				len += snprintf(phys_str + len, sizeof(phys_str) - len, "2mphy");
			}
			if (phys_mask & BIT(2)) {
				if (len > 0) {
					len += snprintf(phys_str + len, sizeof(phys_str) - len, "|");
				}
				len += snprintf(phys_str + len, sizeof(phys_str) - len, "lecoded");
			}

			/* If no PHYs are supported (shouldn't happen), return empty string */
			if (len == 0) {
				phys_str[0] = '\0';
			}

			at_uart_send_line(phys_str);
			return;
		}

		if (strcmp(key_buf, "max_conn") == 0) {
			char max_conn_str[4];
			snprintf(max_conn_str, sizeof(max_conn_str), "%d", CONFIG_BT_MAX_CONN);
			at_uart_send_line(max_conn_str);
			return;
		}

		if (strcmp(key_buf, "max_paired") == 0) {
			char max_paired_str[4];
			snprintf(max_paired_str, sizeof(max_paired_str), "%d", CONFIG_BT_MAX_PAIRED);
			at_uart_send_line(max_paired_str);
			return;
		}

		if (strcmp(key_buf, "max_mtu") == 0) {
			char mtu_str[8];
			/* Return the maximum MTU that will be requested during exchange */
			/* This is MIN(BT_L2CAP_RX_MTU, BT_L2CAP_TX_MTU) */
			uint16_t max_mtu = BT_L2CAP_TX_MTU;
			uint16_t rx_mtu = BT_L2CAP_RX_MTU;
			if (rx_mtu < max_mtu) {
				max_mtu = rx_mtu;
			}
			snprintf(mtu_str, sizeof(mtu_str), "%u", max_mtu);
			at_uart_send_line(mtu_str);
			return;
		}

		if (strcmp(key_buf, "dle_supported") == 0) {
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
			at_uart_send_line("1");
#else
			at_uart_send_line("0");
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
			return;
		}

#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
		if (strcmp(key_buf, "tx_power") == 0) {
			int8_t tx_power;
			int err = at_ble_get_tx_power(&tx_power);
			if (err == 0) {
				char tx_power_str[8];
				snprintf(tx_power_str, sizeof(tx_power_str), "%d", tx_power);
				at_uart_send_line(tx_power_str);
			} else {
				/* If getting TX power fails, return stored setting */
				int32_t stored_tx_power;
				if (at_settings_get("tx_power", &stored_tx_power) == 0) {
					char tx_power_str[8];
					snprintf(tx_power_str, sizeof(tx_power_str), "%ld", (long)stored_tx_power);
					at_uart_send_line(tx_power_str);
				} else {
					at_uart_send_line("ERROR");
				}
			}
			return;
		}
#endif

		/* Unknown parameter key */
		at_uart_send_line("ERROR");
		return;
	}

	/* Check for ATS (settings) command */
	if (strncmp(normalized, "ATS", 3) == 0) {
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "S" (case insensitive) */
		if (*param_str == 'S' || *param_str == 's') {
			param_str++;
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "ATS" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Check for "?" command (list all keys) */
		if (*param_str == '?') {
			char keys_list[512];
			int ret = at_settings_list_keys(keys_list, sizeof(keys_list));
			if (ret < 0) {
				at_uart_send_line("ERROR");
				return;
			}
			at_uart_send_line(keys_list);
			return;
		}

		/* Check for "restore" command */
		if (strncmp(param_str, "restore", 7) == 0) {
			/* Check if it's exactly "restore" (followed by end or whitespace) */
			const char *restore_end = param_str + 7;
			if (*restore_end == '\0' || isspace((unsigned char)*restore_end)) {
				/* Restore all settings to defaults */
				int ret = at_settings_restore();
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}
				at_uart_send_line("OK");
				return;
			}
		}

		/* Parse setting name (find '=' or '?') */
		const char *name_start = param_str;
		const char *name_end = param_str;

		while (*name_end != '\0' && *name_end != '=' && *name_end != '?' &&
		       !isspace((unsigned char)*name_end)) {
			name_end++;
		}

		/* Extract setting name */
		size_t name_len = name_end - name_start;
		if (name_len == 0 || name_len >= 32) {
			at_uart_send_line("ERROR");
			return;
		}

		char name_buf[32];
		memcpy(name_buf, name_start, name_len);
		name_buf[name_len] = '\0';

		/* Convert to lowercase */
		for (size_t i = 0; i < name_len; i++) {
			name_buf[i] = (char)tolower((unsigned char)name_buf[i]);
		}

		/* Check if this is a string setting */
		bool is_string_setting = (strcmp(name_buf, "iocap") == 0 ||
					  strcmp(name_buf, "bondable") == 0 ||
					  strcmp(name_buf, "passkey") == 0 ||
					  strcmp(name_buf, "vsp_svc_uuid") == 0 ||
					  strcmp(name_buf, "vsp_tx_uuid") == 0 ||
					  strcmp(name_buf, "vsp_rx_uuid") == 0 ||
					  strcmp(name_buf, "vsp_wr_mode") == 0 ||
					  strcmp(name_buf, "vsp_mode") == 0 ||
					  strcmp(name_buf, "vsp_tx_props") == 0 ||
					  strcmp(name_buf, "vsp_rx_props") == 0 ||
					  strcmp(name_buf, "vsp_autoconnect") == 0 ||
					  strcmp(name_buf, "adv_autostart") == 0 ||
					  strcmp(name_buf, "vsp_discon") == 0 ||
					  strcmp(name_buf, "gattsrd_event") == 0 ||
					  strcmp(name_buf, "gpio_conn") == 0 ||
					  strcmp(name_buf, "gpio_ovfl") == 0 ||
					  strcmp(name_buf, "default_phy") == 0 ||
					  strcmp(name_buf, "uart_flow") == 0 ||
					  strcmp(name_buf, "nfc_event") == 0);

		/* Check if it's a range query (name?) */
		if (*name_end == '?') {
			if (is_string_setting) {
				/* String settings show allowed values */
				char allowed_buf[128];
				int ret = at_settings_get_string_allowed_values(name_buf, allowed_buf,
										sizeof(allowed_buf));
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}
				at_uart_send_line(allowed_buf);
				return;
			}
			/* Query min/default/max values */
			int32_t min_val, max_val, default_val;
			int ret = at_settings_get_range(name_buf, &min_val, &max_val, &default_val);
			if (ret < 0) {
				at_uart_send_line("ERROR");
				return;
			}
			char range_str[64];
			snprintf(range_str, sizeof(range_str), "%ld...%ld...%ld",
				 (long)min_val, (long)default_val, (long)max_val);
			at_uart_send_line(range_str);
			return;
		}

		/* Must have '=' for value query or set */
		if (*name_end != '=') {
			at_uart_send_line("ERROR");
			return;
		}

		param_str = name_end + 1; /* Skip '=' */

		/* Check if it's a query (=?) */
		if (*param_str == '?') {
			if (is_string_setting) {
				/* Query current string value */
				char value_buf[128];
				int ret = at_settings_get_string(name_buf, value_buf, sizeof(value_buf));
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}
				at_uart_send_line(value_buf);
				return;
			} else {
				/* Query current value */
				int32_t value;
				int ret = at_settings_get(name_buf, &value);
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_str[16];
				snprintf(value_str, sizeof(value_str), "%ld", (long)value);
				at_uart_send_line(value_str);
				return;
			}
		} else {
			if (is_string_setting) {
				/* Set string value - find end of value (end of string or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 128) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[128];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				int ret = at_settings_set_string(name_buf, value_buf);
				if (ret != 0) {
					at_uart_send_line("ERROR");
					return;
				}
				/* If iocap was changed, re-register auth callbacks */
				if (strcmp(name_buf, "iocap") == 0) {
					at_ble_reregister_auth_callbacks();
				}
				/* If bondable was changed, apply the new setting */
				if (strcmp(name_buf, "bondable") == 0) {
					at_ble_apply_bondable_setting();
				}
				/* If gattsrd_event was changed, apply the new setting */
				if (strcmp(name_buf, "gattsrd_event") == 0) {
					at_ble_apply_gattsrd_event_setting();
				}
				/* If passkey was changed, apply the new setting */
				if (strcmp(name_buf, "passkey") == 0) {
					at_ble_apply_passkey_setting();
				}
				/* If default_phy was changed, apply the new setting */
				if (strcmp(name_buf, "default_phy") == 0) {
					at_ble_apply_default_phy_setting();
				}
				/* If VSP peripheral settings changed, apply */
				if (strcmp(name_buf, "vsp_mode") == 0 || strcmp(name_buf, "vsp_tx_props") == 0) {
					at_ble_apply_vsp_periph_setting();
				}
				/* If gpio_conn was changed, apply the new setting */
				if (strcmp(name_buf, "gpio_conn") == 0) {
					at_ble_apply_gpio_conn_setting();
				}
				/* If gpio_ovfl was changed, apply the new setting */
				if (strcmp(name_buf, "gpio_ovfl") == 0) {
					extern void at_ble_apply_gpio_ovfl_setting(void);
					at_ble_apply_gpio_ovfl_setting();
				}
				/* If vsp_autoconnect was changed, apply the new setting */
				if (strcmp(name_buf, "vsp_autoconnect") == 0) {
					at_ble_apply_vsp_autoconnect();
				}
				/* If vsp_discon was changed, apply the new setting */
				if (strcmp(name_buf, "vsp_discon") == 0) {
					extern void at_ble_apply_vsp_discon_setting(void);
					at_ble_apply_vsp_discon_setting();
				}
				/* If uart_flow or uart_rts_level was changed, apply the new setting */
				if (strcmp(name_buf, "uart_flow") == 0 || strcmp(name_buf, "uart_rts_level") == 0) {
					at_uart_apply_flow_control_setting();
				}
				/* If nfc_event was changed, apply the new setting (only when NFC is enabled) */
#if defined(CONFIG_ZAPHOD_NFC_T2T)
				if (strcmp(name_buf, "nfc_event") == 0) {
					extern void at_nfc_apply_event_setting(void);
					at_nfc_apply_event_setting();
				}
#endif
				at_uart_send_line("OK");
				return;
			} else {
				/* Set value */
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || (*endptr != '\0' && !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				/* Check range for int32_t */
				if (value < INT32_MIN || value > INT32_MAX) {
					at_uart_send_line("ERROR");
					return;
				}
				if (strcmp(name_buf, "uart_baud") == 0) {
					/* Validate range using metadata */
					int32_t min_val, max_val, default_val;
					if (at_settings_get_range("uart_baud", &min_val, &max_val, &default_val) != 0) {
						at_uart_send_line("ERROR");
						return;
					}
					if ((int32_t)value < min_val || (int32_t)value > max_val) {
						at_uart_send_line("ERROR");
						return;
					}

					/* Get current baud */
					uint32_t old_baud = 0;
					if (at_uart_get_baudrate(&old_baud) != 0) {
						at_uart_send_line("ERROR");
						return;
					}

					/* Respond at old baud */
					at_uart_send_line("OK");
					at_uart_wait_tx_idle();

					/* Try to switch */
					int baud_ret = at_uart_set_baudrate((uint32_t)value);
					if (baud_ret == 0) {
						/* Persist new baud only on success */
						if (at_settings_set(name_buf, (int32_t)value) != 0) {
							printk("Warning: failed to persist uart_baud %ld\n", value);
						}
					} else {
						/* Revert stored setting to old baud */
						(void)at_settings_set("uart_baud", (int32_t)old_baud);
						printk("UART baud reconfigure failed (%d), staying at %u\n", baud_ret, (unsigned int)old_baud);
					}
					return;
				}

				int ret = at_settings_set(name_buf, (int32_t)value);
				if (ret != 0) {
					at_uart_send_line("ERROR");
					return;
				}
#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
				/* If tx_power was changed, apply the new setting immediately */
				if (strcmp(name_buf, "tx_power") == 0) {
					(void)at_ble_apply_tx_power_setting(NULL);
				}
#endif
				at_uart_send_line("OK");
				return;
			}
		}
	}

	/* Check for AT+SCANFILTERX (clear all filters) - must check before AT+SCANFILTER */
	if (strcmp(normalized, "AT+SCANFILTERX") == 0) {
		int ret = at_ble_filter_clear_all();
		if (ret < 0) {
			at_uart_send_line("ERROR");
		} else {
			at_uart_send_line("OK");
		}
		return;
	}

	/* Check for AT+SCANFILTER (set scan filter) */
	if (strncmp(normalized, "AT+SCANFILTER", 13) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+SCANFILTER" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "SCANFILTER", 10) == 0) {
				param_str += 10;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		char *endptr;
		bool has_params = false;

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+SCANFILTER" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse rssi= parameter (case insensitive key) */
			if (strncasecmp_local(param_str, "rssi=", 5) == 0) {
				param_str += 5;
				long rssi_value = strtol(param_str, &endptr, 10);

				/* Check if parsing was successful */
				if (endptr == param_str || (*endptr != '\0' && *endptr != ',' &&
							     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}

				/* Validate RSSI value range (0-127, representing -0 to -127 dBm threshold) */
				if (rssi_value < 0 || rssi_value > 127) {
					at_uart_send_line("ERROR");
					return;
				}

				/* Set RSSI filter threshold (user provides positive value, we negate it) */
				/* e.g., rssi=50 means RSSI >= -50 dBm */
				int ret = at_ble_filter_set_rssi((int8_t)-rssi_value);
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}

				has_params = true;
			param_str = endptr;
			}
			/* Parse mac= parameter (case insensitive key) */
			else if (strncasecmp_local(param_str, "mac=", 4) == 0) {
				param_str += 4;

				/* Parse 12-digit hex MAC address */
				uint8_t mac_bytes[6];
				bool valid = true;

				for (int i = 0; i < 6; i++) {
					if (param_str[0] == '\0' || param_str[1] == '\0') {
						valid = false;
						break;
					}

					char hex_str[3] = {param_str[0], param_str[1], '\0'};
					char *hex_end;
					unsigned long byte_val = strtoul(hex_str, &hex_end, 16);

					if (*hex_end != '\0' || byte_val > 255) {
						valid = false;
						break;
					}

					mac_bytes[5 - i] = (uint8_t)byte_val; /* Reverse order for BLE */
					param_str += 2;
				}

				if (!valid || (*param_str != '\0' && *param_str != ',' &&
					       !isspace((unsigned char)*param_str))) {
					at_uart_send_line("ERROR");
					return;
				}

				int ret = at_ble_filter_set_mac(mac_bytes);
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}

				has_params = true;
			}
			/* Parse name= parameter (case insensitive key, case sensitive value) */
			else if (strncasecmp_local(param_str, "name=", 5) == 0) {
				param_str += 5;

				/* Find the end of the name value (comma or end of string) */
				const char *name_start = param_str;
				const char *name_end = param_str;

				/* Check if name is quoted */
				bool is_quoted = (*name_start == '"');
				if (is_quoted) {
					name_start++; /* Skip opening quote */
					name_end = strchr(name_start, '"');
					if (name_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}
					param_str = name_end + 1; /* Move past closing quote */
				} else {
					/* Find end of unquoted name (comma or whitespace) */
					while (*name_end != '\0' && *name_end != ',' &&
					       !isspace((unsigned char)*name_end)) {
						name_end++;
					}
					param_str = name_end;
				}

				/* Extract name value */
				size_t name_len = name_end - name_start;
				if (name_len == 0 || name_len >= 32) {
					at_uart_send_line("ERROR");
					return;
				}

				char name_buf[32];
				memcpy(name_buf, name_start, name_len);
				name_buf[name_len] = '\0';

				int ret = at_ble_filter_set_name(name_buf);
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}

				has_params = true;
			}
			/* Parse dups= parameter (case insensitive key and value) */
			else if (strncasecmp_local(param_str, "dups=", 5) == 0) {
				param_str += 5;

				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;

				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}

				/* Extract value */
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}

				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';

				/* Convert to lowercase for comparison */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}

				bool show_dups;
				if (strcmp(value_buf, "yes") == 0) {
					show_dups = true;
				} else if (strcmp(value_buf, "no") == 0) {
					show_dups = false;
				} else {
					at_uart_send_line("ERROR");
					return;
				}

				int ret = at_ble_filter_set_dups(show_dups);
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}

				has_params = true;
			param_str = value_end;
			} else {
				/* Unknown parameter */
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip to next parameter (comma or end) */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++; /* Skip comma */
			} else if (*param_str != '\0') {
				/* Unexpected character */
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (has_params) {
			at_uart_send_line("OK");
		} else {
			at_uart_send_line("ERROR");
		}
		return;
	}

	/* Check for AT+SCANX (stop BLE scan) - must check before AT+SCAN */
	if (strcmp(normalized, "AT+SCANX") == 0) {
		int ret = at_ble_scan_stop();
		if (ret < 0) {
			if (ret == -EALREADY) {
				at_uart_send_line("ERROR: Not scanning");
			} else {
				at_uart_send_line("ERROR");
			}
		} else {
			at_uart_send_line("OK");
		}
		return;
	}

	/* Check for AT+GPIOCFG */
	if (strncmp(normalized, "AT+GPIOCFG", 10) == 0) {
		const char *param_str = original_cmd;
		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+GPIOCFG" */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GPIOCFG", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		if (*param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Expect ctrl.pin=mode[,freq=] */
		const char *eq = strchr(param_str, '=');
		if (eq == NULL) {
			at_uart_send_line("ERROR");
			return;
		}
		char ctrlpin_buf[16];
		size_t ctrlpin_len = eq - param_str;
		if (ctrlpin_len == 0 || ctrlpin_len >= sizeof(ctrlpin_buf)) {
			at_uart_send_line("ERROR");
			return;
		}
		memcpy(ctrlpin_buf, param_str, ctrlpin_len);
		ctrlpin_buf[ctrlpin_len] = '\0';
		uint8_t ctrl = 0, pin = 0;
		if (parse_ctrl_pin(ctrlpin_buf, &ctrl, &pin) != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		const struct device *gpio_dev = (ctrl < ARRAY_SIZE(at_gpio_controllers)) ?
						 at_gpio_controllers[ctrl] : NULL;
		if (gpio_dev == NULL || !device_is_ready(gpio_dev)) {
			at_uart_send_line("ERROR");
			return;
		}
		/* Parse mode and optional freq */
		const char *mode_start = eq + 1;
		const char *comma = strchr(mode_start, ',');
		size_t mode_len = (comma != NULL) ? (size_t)(comma - mode_start) : strlen(mode_start);
		char mode_buf[8];
		if (mode_len == 0 || mode_len >= sizeof(mode_buf)) {
			at_uart_send_line("ERROR");
			return;
		}
		memcpy(mode_buf, mode_start, mode_len);
		mode_buf[mode_len] = '\0';
		enum at_gpio_mode mode = AT_GPIO_MODE_NONE;
		if (strcasecmp(mode_buf, "din") == 0) {
			mode = AT_GPIO_MODE_DIN;
		} else if (strcasecmp(mode_buf, "dout") == 0) {
			mode = AT_GPIO_MODE_DOUT;
		} else if (strcasecmp(mode_buf, "pwm") == 0) {
			mode = AT_GPIO_MODE_PWM;
		} else if (strcasecmp(mode_buf, "ain") == 0) {
			mode = AT_GPIO_MODE_AIN;
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		uint32_t freq_hz = 0;
		int pull_cfg = 0;
		uint32_t int_flags = GPIO_INT_DISABLE;
		bool int_set = false;
		/* Parse optional key=value tokens after the mode, separated by commas */
		const char *param_iter = (comma != NULL) ? (comma + 1) : NULL;
		while (param_iter != NULL && *param_iter != '\0') {
			/* Skip commas and spaces */
			while (*param_iter == ',' || *param_iter == ' ' || *param_iter == '\t') {
				param_iter++;
			}
			if (*param_iter == '\0') {
				break;
			}
			const char *tok_end = param_iter;
			while (*tok_end != '\0' && *tok_end != ',' && *tok_end != ' ' && *tok_end != '\t') {
				tok_end++;
			}
			size_t tok_len = tok_end - param_iter;
			if (tok_len >= 6 && strncasecmp_local(param_iter, "freq=", 5) == 0) {
				/* Only valid/needed for PWM (ignored otherwise but validated) */
				char buf[16];
				size_t vlen = tok_len - 5;
				if (vlen == 0 || vlen >= sizeof(buf)) {
					at_uart_send_line("ERROR");
					return;
				}
				memcpy(buf, param_iter + 5, vlen);
				buf[vlen] = '\0';
				char *endptr;
				unsigned long f = strtoul(buf, &endptr, 10);
				if (endptr == buf || *endptr != '\0' || f == 0 || f > UINT32_MAX) {
					at_uart_send_line("ERROR");
					return;
				}
				freq_hz = (uint32_t)f;
			} else if (tok_len >= 6 && strncasecmp_local(param_iter, "pull=", 5) == 0) {
				if (mode != AT_GPIO_MODE_DIN) {
					at_uart_send_line("ERROR");
					return;
				}
				const char *pval = param_iter + 5;
				size_t plen = tok_len - 5;
				if (plen == 2 && strncasecmp_local(pval, "up", 2) == 0) {
					pull_cfg = GPIO_PULL_UP;
				} else if (plen == 4 && strncasecmp_local(pval, "down", 4) == 0) {
					pull_cfg = GPIO_PULL_DOWN;
				} else if (plen == 4 && strncasecmp_local(pval, "none", 4) == 0) {
					pull_cfg = 0;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
			} else if (tok_len >= 5 && strncasecmp_local(param_iter, "int=", 4) == 0) {
				if (mode != AT_GPIO_MODE_DIN) {
					at_uart_send_line("ERROR");
					return;
				}
				const char *ival = param_iter + 4;
				size_t ilen = tok_len - 4;
				if (ilen == 2 && strncasecmp_local(ival, "hi", 2) == 0) {
					int_flags = GPIO_INT_EDGE_RISING;
					int_set = true;
				} else if (ilen == 2 && strncasecmp_local(ival, "lo", 2) == 0) {
					int_flags = GPIO_INT_EDGE_FALLING;
					int_set = true;
				} else if (ilen == 4 && strncasecmp_local(ival, "both", 4) == 0) {
					int_flags = GPIO_INT_EDGE_BOTH;
					int_set = true;
				} else if (ilen == 3 && strncasecmp_local(ival, "off", 3) == 0) {
					int_flags = GPIO_INT_DISABLE;
					int_set = true;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
			param_iter = (*tok_end == '\0') ? NULL : tok_end;
		}
		struct at_gpio_cfg_entry *cfg = gpio_cfg_alloc(ctrl, pin);
		if (cfg == NULL) {
			at_uart_send_line("ERROR");
			return;
		}
		/* Configure */
		int err = 0;
		if (mode == AT_GPIO_MODE_DIN) {
			err = gpio_pin_configure(gpio_dev, pin, GPIO_INPUT | pull_cfg);
			cfg->mode = mode;
			cfg->gpio_dev = gpio_dev;
			if (err == 0 && int_set) {
				if (int_flags != GPIO_INT_DISABLE) {
					err = gpio_cfg_enable_interrupt(cfg, int_flags);
				} else {
					gpio_cfg_disable_interrupt(cfg);
				}
			} else if (err == 0 && !int_set) {
				/* If not specified, leave as-is (default disabled unless previously enabled) */
				gpio_cfg_disable_interrupt(cfg);
			}
		} else if (mode == AT_GPIO_MODE_DOUT) {
			err = gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_LOW);
			cfg->mode = mode;
			cfg->gpio_dev = gpio_dev;
			cfg->last_level = 0;
			gpio_cfg_disable_interrupt(cfg);
		} else if (mode == AT_GPIO_MODE_PWM || mode == AT_GPIO_MODE_AIN) {
			/* Not implemented on this platform */
			at_uart_send_line("ERROR");
			return;
		}
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GPIOGET */
	if (strncmp(normalized, "AT+GPIOGET", 10) == 0) {
		const char *param_str = original_cmd;
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GPIOGET", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		if (*param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		char ctrlpin_buf[16];
		size_t len = 0;
		while (param_str[len] != '\0' && !isspace((unsigned char)param_str[len])) {
			len++;
		}
		if (len == 0 || len >= sizeof(ctrlpin_buf)) {
			at_uart_send_line("ERROR");
			return;
		}
		memcpy(ctrlpin_buf, param_str, len);
		ctrlpin_buf[len] = '\0';
		uint8_t ctrl = 0, pin = 0;
		if (parse_ctrl_pin(ctrlpin_buf, &ctrl, &pin) != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		struct at_gpio_cfg_entry *cfg = gpio_cfg_find(ctrl, pin);
		if (cfg == NULL || cfg->mode == AT_GPIO_MODE_NONE) {
			at_uart_send_line("ERROR");
			return;
		}
		if (cfg->mode == AT_GPIO_MODE_DIN || cfg->mode == AT_GPIO_MODE_DOUT) {
			int val = gpio_pin_get(cfg->gpio_dev, pin);
			if (val < 0) {
				at_uart_send_line("ERROR");
				return;
			}
			char out[4];
			snprintf(out, sizeof(out), "%d", val ? 1 : 0);
			at_uart_send_line(out);
			return;
		}
		/* PWM/ADC not implemented */
		at_uart_send_line("ERROR");
		return;
	}

	/* Check for AT+GPIOSET */
	if (strncmp(normalized, "AT+GPIOSET", 10) == 0) {
		const char *param_str = original_cmd;
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GPIOSET", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		if (*param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		const char *eq = strchr(param_str, '=');
		if (eq == NULL) {
			at_uart_send_line("ERROR");
			return;
		}
		char ctrlpin_buf[16];
		size_t ctrlpin_len = eq - param_str;
		if (ctrlpin_len == 0 || ctrlpin_len >= sizeof(ctrlpin_buf)) {
			at_uart_send_line("ERROR");
			return;
		}
		memcpy(ctrlpin_buf, param_str, ctrlpin_len);
		ctrlpin_buf[ctrlpin_len] = '\0';
		uint8_t ctrl = 0, pin = 0;
		if (parse_ctrl_pin(ctrlpin_buf, &ctrl, &pin) != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		struct at_gpio_cfg_entry *cfg = gpio_cfg_find(ctrl, pin);
		if (cfg == NULL || cfg->mode == AT_GPIO_MODE_NONE) {
			at_uart_send_line("ERROR");
			return;
		}
		const char *val_str = eq + 1;
		if (cfg->mode == AT_GPIO_MODE_DOUT) {
			if (strcmp(val_str, "1") == 0) {
				gpio_pin_set(cfg->gpio_dev, pin, 1);
				cfg->last_level = 1;
				at_uart_send_line("OK");
				return;
			} else if (strcmp(val_str, "0") == 0) {
				gpio_pin_set(cfg->gpio_dev, pin, 0);
				cfg->last_level = 0;
				at_uart_send_line("OK");
				return;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}
		/* PWM/ADC not implemented */
		at_uart_send_line("ERROR");
		return;
	}

	/* Check for AT+SCAN (start BLE scan) */
	if (strncmp(normalized, "AT+SCAN", 7) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+SCAN" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "SCAN", 4) == 0) {
				param_str += 4;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		char *endptr;
		long timeout_sec = 0;
		enum at_ble_output_format output_format = AT_BLE_OUTPUT_FORMAT_COMPACT;
		bool phy_overridden = false;

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+SCAN" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse t= parameter (case insensitive key) */
			if (strncasecmp_local(param_str, "t=", 2) == 0) {
				param_str += 2;
				timeout_sec = strtol(param_str, &endptr, 10);
				if (endptr == param_str || (*endptr != '\0' && *endptr != ',' &&
							     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				if (timeout_sec < 0) {
					at_uart_send_line("ERROR");
					return;
				}
					param_str = endptr;
			}
			/* Parse phy= parameter (case insensitive key and value) */
			else if (strncasecmp_local(param_str, "phy=", 4) == 0) {
				param_str += 4;

				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;

				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}

				/* Extract value */
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 16) {
					at_uart_send_line("ERROR");
					return;
				}

				char value_buf[16];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';

				/* Convert to lowercase for comparison */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}

				uint8_t phy_value;
				if (strcmp(value_buf, "1mphy") == 0) {
					phy_value = BT_GAP_LE_PHY_1M;
				} else if (strcmp(value_buf, "lecoded") == 0) {
					phy_value = BT_GAP_LE_PHY_CODED;
				} else if (strcmp(value_buf, "both") == 0) {
					phy_value = BT_GAP_LE_PHY_1M | BT_GAP_LE_PHY_CODED;
				} else {
					at_uart_send_line("ERROR");
					return;
				}

				int ret = at_ble_scan_set_phy(phy_value);
				if (ret < 0) {
					at_uart_send_line("ERROR");
					return;
				}

				phy_overridden = true;
					param_str = value_end;
			} else if (strncasecmp_local(param_str, "fmt=", 4) == 0) {
				param_str += 4;

				const char *value_start = param_str;
				const char *value_end = param_str;

				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}

				/* Extract value */
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}

				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';

				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}

				if (strcmp(value_buf, "short") == 0) {
					output_format = AT_BLE_OUTPUT_FORMAT_COMPACT;
				} else if (strcmp(value_buf, "ext") == 0) {
					output_format = AT_BLE_OUTPUT_FORMAT_FULL;
				} else {
					at_uart_send_line("ERROR");
					return;
				}

					param_str = value_end;
			} else {
				/* Unknown parameter */
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip to next parameter (comma or end) */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++; /* Skip comma */
			} else if (*param_str != '\0') {
				/* Unexpected character */
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* If no phy= provided, reset to default 1M for this scan */
		if (!phy_overridden) {
			if (at_ble_scan_set_phy(BT_GAP_LE_PHY_1M) < 0) {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (at_ble_set_output_format(output_format) < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_scan_start((uint32_t)timeout_sec);
		if (ret < 0) {
			if (ret == -EALREADY) {
				at_uart_send_line("ERROR: Already scanning");
			} else {
				at_uart_send_line("ERROR");
			}
		} else {
			at_uart_send_line("OK");
		}
		return;
	}

	/* Check for AT+ADVADD (add advertisement/scan response element) */
	if (strncmp(normalized, "AT+ADVADD", 9) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVADD" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVADD", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVADD" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default values */
		bool is_scan_response = false; /* Default: adv */
		uint8_t ad_type = 0;
		bool has_ad = false;
		const char *data_str = NULL;

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse rpt= parameter (case insensitive) */
			if (strncasecmp_local(param_str, "rpt=", 4) == 0) {
				param_str += 4;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				/* Convert to lowercase */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}
				if (strcmp(value_buf, "adv") == 0) {
					is_scan_response = false;
				} else if (strcmp(value_buf, "scn") == 0) {
					is_scan_response = true;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;
			}
			/* Parse ad= parameter (hex byte, e.g., 0x09) */
			else if (strncasecmp_local(param_str, "ad=", 3) == 0) {
				param_str += 3;
				/* Check for 0x prefix */
				if (strncasecmp_local(param_str, "0x", 2) == 0) {
					param_str += 2;
				}
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 16);
				if (endptr == param_str || val > 0xFF ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				ad_type = (uint8_t)val;
				has_ad = true;
				param_str = endptr;
			}
			/* Parse data= parameter */
			else if (strncasecmp_local(param_str, "data=", 5) == 0) {
				param_str += 5;
				/* Find the end of the value - could be quoted string or hex */
				const char *value_start = param_str;
				const char *value_end = param_str;
				if (*value_start == '"') {
					/* Quoted string - find closing quote */
					value_end = strchr(value_start + 1, '"');
					if (value_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}
					value_end++; /* Include closing quote */
				} else {
					/* Hex string - find comma or whitespace */
					while (*value_end != '\0' && *value_end != ',' &&
					       !isspace((unsigned char)*value_end)) {
						value_end++;
					}
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 512) {
					at_uart_send_line("ERROR");
					return;
				}
				/* Allocate buffer for data string */
				static char data_buf[512];
				memcpy(data_buf, value_start, value_len);
				data_buf[value_len] = '\0';
				data_str = data_buf;
				param_str = value_end;
			}
			/* Unknown parameter */
			else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip comma if present */
			if (*param_str == ',') {
				param_str++;
			}
		}

		/* Validate required parameters */
		if (!has_ad || data_str == NULL) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Call BLE function to add element */
		size_t index;
		const char *fmt = (data_str != NULL && data_str[0] == '"') ? "asc" : "hex";
		int err = at_ble_adv_add(is_scan_response, ad_type, fmt, data_str, &index);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Return OK with index */
		char response[32];
		snprintf(response, sizeof(response), "OK,idx=%zu", index);
		at_uart_send_line(response);
		return;
	}

	/* Check for AT+ADVCLR (clear advertisement/scan response data) */
	if (strncmp(normalized, "AT+ADVCLR", 9) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVCLR" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVCLR", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVCLR" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default: clear both if no parameter specified */
		bool clear_both = true;
		bool is_scan_response = false;

		/* Parse optional rpt= parameter */
		if (*param_str != '\0') {
			if (strncasecmp_local(param_str, "rpt=", 4) == 0) {
				param_str += 4;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				/* Convert to lowercase */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}
				if (strcmp(value_buf, "adv") == 0) {
					is_scan_response = false;
					clear_both = false;
				} else if (strcmp(value_buf, "scn") == 0) {
					is_scan_response = true;
					clear_both = false;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;

				/* Check for any remaining parameters */
				while (*param_str == ' ' || *param_str == '\t') {
					param_str++;
				}
				if (*param_str != '\0') {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Call BLE function to clear data */
		int err = at_ble_adv_clear(is_scan_response, clear_both);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* === Extended Advertising Commands === */

	/* Check for AT+EADVCLR (clear extended adv data) */
	if (strncmp(normalized, "AT+EADVCLR", 10) == 0) {
		int ret = at_ble_adv_clear(false, true); /* clear both adv and scan */
		if (ret < 0) {
			at_uart_send_line("ERROR");
		} else {
			at_uart_send_line("OK");
		}
		return;
	}

	/* Check for AT+EADVADD (extended adv add element) */
	if (strncmp(normalized, "AT+EADVADD", 10) == 0) {
		const char *param_str = original_cmd;
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "EADVADD", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		bool has_ad = false;
		uint8_t ad_type = 0;
		const char *data_str = NULL;

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == '\0') {
				break;
			}
			if (strncasecmp_local(param_str, "ad=", 3) == 0) {
				param_str += 3;
				if (strncasecmp_local(param_str, "0x", 2) == 0) {
					param_str += 2;
				}
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 16);
				if (endptr == param_str || val > 0xFF ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				ad_type = (uint8_t)val;
				has_ad = true;
				param_str = endptr;
			} else if (strncasecmp_local(param_str, "data=", 5) == 0) {
				param_str += 5;
				const char *value_start = param_str;
				const char *value_end = param_str;
				if (*value_start == '"') {
					value_end = strchr(value_start + 1, '"');
					if (value_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}
					value_end++;
				} else {
					while (*value_end != '\0' && *value_end != ',' &&
					       !isspace((unsigned char)*value_end)) {
						value_end++;
					}
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 512) {
					at_uart_send_line("ERROR");
					return;
				}
				static char data_buf[512];
				memcpy(data_buf, value_start, value_len);
				data_buf[value_len] = '\0';
				data_str = data_buf;
				param_str = value_end;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_ad || data_str == NULL) {
			at_uart_send_line("ERROR");
			return;
		}

		size_t index;
		int err = at_ble_adv_add(false, ad_type, (data_str[0] == '"') ? "asc" : "hex", data_str, &index);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		char response[32];
		snprintf(response, sizeof(response), "OK,idx=%zu", index);
		at_uart_send_line(response);
		return;
	}

	/* Check for AT+EADVCHANGE */
	if (strncmp(normalized, "AT+EADVCHANGE", 13) == 0) {
		const char *param_str = original_cmd;
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "EADVCHANGE", 10) == 0) {
				param_str += 10;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		size_t index = 0;
		bool has_index = false;
		const char *data_str = NULL;

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == '\0') {
				break;
			}
			if (strncasecmp_local(param_str, "idx=", 4) == 0) {
				param_str += 4;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > SIZE_MAX ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				index = (size_t)val;
				has_index = true;
				param_str = endptr;
			} else if (strncasecmp_local(param_str, "data=", 5) == 0) {
				param_str += 5;
				const char *value_start = param_str;
				const char *value_end = param_str;
				if (*value_start == '"') {
					value_end = strchr(value_start + 1, '"');
					if (value_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}
					value_end++;
				} else {
					while (*value_end != '\0' && *value_end != ',' &&
					       !isspace((unsigned char)*value_end)) {
						value_end++;
					}
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 512) {
					at_uart_send_line("ERROR");
					return;
				}
				static char data_buf[512];
				memcpy(data_buf, value_start, value_len);
				data_buf[value_len] = '\0';
				data_str = data_buf;
				param_str = value_end;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_index || data_str == NULL) {
			at_uart_send_line("ERROR");
			return;
		}

		int err = at_ble_adv_change(false, index, (data_str[0] == '"') ? "asc" : "hex", data_str);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+EADVSTART */
	if (strncmp(normalized, "AT+EADVSTART", 12) == 0) {
		const char *param_str = original_cmd;
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "EADVSTART", 9) == 0) {
				param_str += 9;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		const char *adv_type_str = NULL;
		bool has_type = false;
		uint32_t interval_ms = 0;
		bool has_interval = false;
		uint8_t adv_phy = BT_GAP_LE_PHY_1M;

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == '\0') {
				break;
			}
			if (strncasecmp_local(param_str, "type=", 5) == 0) {
				param_str += 5;
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 32) {
					at_uart_send_line("ERROR");
					return;
				}
				static char type_buf[32];
				memcpy(type_buf, value_start, value_len);
				type_buf[value_len] = '\0';
				for (size_t i = 0; i < value_len; i++) {
					type_buf[i] = (char)toupper((unsigned char)type_buf[i]);
				}
				adv_type_str = type_buf;
				has_type = true;
				param_str = value_end;
			} else if (strncasecmp_local(param_str, "int=", 4) == 0) {
				param_str += 4;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val == 0 || val > UINT32_MAX ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				interval_ms = (uint32_t)val;
				has_interval = true;
				param_str = endptr;
			} else if (strncasecmp_local(param_str, "phy=", 4) == 0) {
				param_str += 4;
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 16) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[16];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}
				if (strcmp(value_buf, "1mphy") == 0) {
					adv_phy = BT_GAP_LE_PHY_1M;
				} else if (strcmp(value_buf, "lecoded") == 0) {
					adv_phy = BT_GAP_LE_PHY_CODED;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_type || !has_interval) {
			at_uart_send_line("ERROR");
			return;
		}

		if (strcmp(adv_type_str, "ADV_DIRECT_IND") == 0) {
			at_uart_send_line("ERROR");
			return;
		}

		int err = at_ble_eadv_start(adv_type_str, interval_ms, adv_phy);
		if (err != 0) {
			char msg[32];
			snprintf(msg, sizeof(msg), "ERROR,err=%d", err);
			at_uart_send_line(msg);
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+EADVSTOP */
	if (strcmp(normalized, "AT+EADVSTOP") == 0) {
		int err = at_ble_eadv_stop();
		if (err != 0) {
			at_uart_send_line("ERROR");
		} else {
			at_uart_send_line("OK");
		}
		return;
	}

	/* Check for AT+ADVSTART (start advertising) */
	if (strncmp(normalized, "AT+ADVSTART", 11) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVSTART" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVSTART", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR1");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVSTART" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default values */
		const char *adv_type_str = NULL;
		bool has_type = false;
		uint32_t interval_ms = 0;
		bool has_interval = false;

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse type= parameter (case insensitive) */
			if (strncasecmp_local(param_str, "type=", 5) == 0) {
				param_str += 5;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 32) {
					at_uart_send_line("ERROR");
					return;
				}
				static char type_buf[32];
				memcpy(type_buf, value_start, value_len);
				type_buf[value_len] = '\0';
				/* Convert to uppercase for comparison */
				for (size_t i = 0; i < value_len; i++) {
					type_buf[i] = (char)toupper((unsigned char)type_buf[i]);
				}
				adv_type_str = type_buf;
				has_type = true;
				param_str = value_end;
			}
			/* Parse int= parameter */
			else if (strncasecmp_local(param_str, "int=", 4) == 0) {
				param_str += 4;
		char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val == 0 || val > UINT32_MAX ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				interval_ms = (uint32_t)val;
				has_interval = true;
				param_str = endptr;
			}
			/* Unknown parameter */
			else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip comma if present */
			if (*param_str == ',') {
				param_str++;
			}
		}

		/* Validate required parameters */
		if (!has_type || !has_interval) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Validate advertising type */
		if (strcmp(adv_type_str, "ADV_IND") != 0 &&
		    strcmp(adv_type_str, "ADV_DIRECT_IND") != 0 &&
		    strcmp(adv_type_str, "ADV_SCAN_IND") != 0 &&
		    strcmp(adv_type_str, "ADV_NONCONN_IND") != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Call BLE function to start advertising */
		int err = at_ble_adv_start(adv_type_str, interval_ms, BT_GAP_LE_PHY_1M);
		if (err != 0) {
			char msg[32];
			snprintf(msg, sizeof(msg), "ERROR,err=%d", err);
			at_uart_send_line(msg);
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+ADVCHANGE (modify advertisement/scan response element by index) */
	if (strncmp(normalized, "AT+ADVCHANGE", 12) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVCHANGE" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVCHANGE", 9) == 0) {
				param_str += 9;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVCHANGE" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default values */
		bool is_scan_response = false; /* Default: adv */
		size_t index = 0;
		bool has_index = false;
		const char *data_str = NULL;

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse rpt= parameter (case insensitive) */
			if (strncasecmp_local(param_str, "rpt=", 4) == 0) {
				param_str += 4;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				/* Convert to lowercase */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}
				if (strcmp(value_buf, "adv") == 0) {
					is_scan_response = false;
				} else if (strcmp(value_buf, "scn") == 0) {
					is_scan_response = true;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;
			}
			/* Parse idx= parameter */
			else if (strncasecmp_local(param_str, "idx=", 4) == 0) {
				param_str += 4;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > SIZE_MAX ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				index = (size_t)val;
				has_index = true;
				param_str = endptr;
			}
			/* Parse data= parameter */
			else if (strncasecmp_local(param_str, "data=", 5) == 0) {
				param_str += 5;
				/* Find the end of the value - could be quoted string or hex */
				const char *value_start = param_str;
				const char *value_end = param_str;
				if (*value_start == '"') {
					/* Quoted string - find closing quote */
					value_end = strchr(value_start + 1, '"');
					if (value_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}
					value_end++; /* Include closing quote */
				} else {
					/* Hex string - find comma or whitespace */
					while (*value_end != '\0' && *value_end != ',' &&
					       !isspace((unsigned char)*value_end)) {
						value_end++;
					}
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 512) {
					at_uart_send_line("ERROR");
					return;
				}
				/* Allocate buffer for data string */
				static char data_buf[512];
				memcpy(data_buf, value_start, value_len);
				data_buf[value_len] = '\0';
				data_str = data_buf;
				param_str = value_end;
			}
			/* Unknown parameter */
			else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip comma if present */
			if (*param_str == ',') {
				param_str++;
			}
		}

		/* Validate required parameters */
		if (!has_index || data_str == NULL) {
					at_uart_send_line("ERROR");
					return;
				}

		/* Call BLE function to change element */
		const char *fmt = (data_str != NULL && data_str[0] == '"') ? "asc" : "hex";
		int err = at_ble_adv_change(is_scan_response, index, fmt, data_str);
		if (err != 0) {
					at_uart_send_line("ERROR");
					return;
				}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+ADVSTOP (stop advertising) */
	if (strcmp(normalized, "AT+ADVSTOP") == 0) {
		int err = at_ble_adv_stop();
		if (err != 0) {
					at_uart_send_line("ERROR");
		} else {
			at_uart_send_line("OK");
		}
					return;
				}

	/* Check for AT+ADVRESTART (stop and restart advertising with previous parameters) */
	if (strcmp(normalized, "AT+ADVRESTART") == 0) {
		int err = at_ble_adv_restart();
		if (err != 0) {
			at_uart_send_line("ERROR");
		} else {
			at_uart_send_line("OK");
		}
		return;
	}

	/* Check for AT+ADVSAVE (save advertisement/scan response data to non-volatile storage) */
	if (strncmp(normalized, "AT+ADVSAVE", 10) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
			}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVSAVE" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVSAVE", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVSAVE" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default values */
		bool is_scan_response = false; /* Default: adv */
		bool save_both = true; /* Default: save both if no rpt specified */

		/* Parse key=value pairs */
		if (*param_str != '\0') {
			/* Parse rpt= parameter (case insensitive) */
			if (strncasecmp_local(param_str, "rpt=", 4) == 0) {
				param_str += 4;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				/* Convert to lowercase */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}
				if (strcmp(value_buf, "adv") == 0) {
					is_scan_response = false;
					save_both = false;
				} else if (strcmp(value_buf, "scn") == 0) {
					is_scan_response = true;
					save_both = false;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;

				/* Check for any remaining parameters */
				while (*param_str == ' ' || *param_str == '\t') {
					param_str++;
				}
				if (*param_str != '\0') {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Call BLE function to save data */
		int err = at_ble_adv_save(is_scan_response, save_both);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
					}

	/* Check for AT+ADVLOAD (load advertisement/scan response data from non-volatile storage) */
	if (strncmp(normalized, "AT+ADVLOAD", 10) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVLOAD" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVLOAD", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Require space before parameters (if parameters are present) */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVLOAD" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default values */
		bool is_scan_response = false; /* Default: adv */
		bool load_both = true; /* Default: load both if no rpt specified */

		/* Parse key=value pairs */
		if (*param_str != '\0') {
			/* Parse rpt= parameter (case insensitive) */
			if (strncasecmp_local(param_str, "rpt=", 4) == 0) {
				param_str += 4;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 8) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[8];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';
				/* Convert to lowercase */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}
				if (strcmp(value_buf, "adv") == 0) {
					is_scan_response = false;
					load_both = false;
				} else if (strcmp(value_buf, "scn") == 0) {
					is_scan_response = true;
					load_both = false;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;

				/* Check for any remaining parameters */
				while (*param_str == ' ' || *param_str == '\t') {
					param_str++;
				}
				if (*param_str != '\0') {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Call BLE function to load data */
		int err = at_ble_adv_load(is_scan_response, load_both);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+ADVDEL (delete saved advertisement/scan response data from non-volatile storage) */
	if (strncmp(normalized, "AT+ADVDEL", 9) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
					param_str += 2;
				}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+ADVDEL" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "ADVDEL", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+ADVDEL" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Default values */
		bool is_scan_response = false; /* Default: adv */
		bool delete_both = true; /* Default: delete both if no rpt specified */

		/* Parse key=value pairs */
		if (*param_str != '\0') {
			/* Parse rpt= parameter (case insensitive) */
			if (strncasecmp_local(param_str, "rpt=", 4) == 0) {
				param_str += 4;
				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 16) {
					at_uart_send_line("ERROR");
					return;
				}
				char value_buf[16];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';

				/* Parse value */
				if (strcmp(value_buf, "adv") == 0) {
					is_scan_response = false;
					delete_both = false;
				} else if (strcmp(value_buf, "scn") == 0) {
					is_scan_response = true;
					delete_both = false;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;

				/* Check for any remaining parameters */
				while (*param_str == ' ' || *param_str == '\t') {
					param_str++;
				}
				if (*param_str != '\0') {
					at_uart_send_line("ERROR");
					return;
			}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Call BLE function to delete data */
		int err = at_ble_adv_delete(is_scan_response, delete_both);
		if (err != 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTSADD (add service/characteristic/descriptor to GATT server composition) */
	if (strncmp(normalized, "AT+GATTSADD", 11) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+GATTSADD" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTSADD", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+GATTSADD" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters */
		enum {
			TYPE_SVC,
			TYPE_CHAR,
			TYPE_DESC
		} type = TYPE_SVC;
		uint16_t svc_index = 0;
		uint16_t char_index = 0;
		bool has_svc = false;
		bool has_char = false;
		char uuid_str[64] = {0};
		uint16_t len = 0;
		bool has_len = false;
		char props_str[32] = {0};
		bool has_props = false;
		char perm_str[16] = {0};
		bool has_perm = false;

		/* Parse key=value pairs */
		while (*param_str != '\0') {
			/* Skip leading spaces and commas */
			while (*param_str == ' ' || *param_str == '\t' || *param_str == ',') {
				param_str++;
			}
			if (*param_str == '\0') {
				break;
			}

			/* Parse type= */
			if (strncasecmp_local(param_str, "type=", 5) == 0) {
				param_str += 5;
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 3 && strncasecmp_local(value_start, "svc", 3) == 0) {
					type = TYPE_SVC;
				} else if (value_len == 4 && strncasecmp_local(value_start, "char", 4) == 0) {
					type = TYPE_CHAR;
				} else if (value_len == 4 && strncasecmp_local(value_start, "desc", 4) == 0) {
					type = TYPE_DESC;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
				param_str = value_end;
			}
			/* Parse svc= */
			else if (strncasecmp_local(param_str, "svc=", 4) == 0) {
				param_str += 4;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > UINT16_MAX) {
					at_uart_send_line("ERROR");
					return;
				}
				svc_index = (uint16_t)val;
				has_svc = true;
				param_str = endptr;
			}
			/* Parse char= */
			else if (strncasecmp_local(param_str, "char=", 5) == 0) {
				param_str += 5;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > UINT16_MAX) {
					at_uart_send_line("ERROR");
					return;
				}
				char_index = (uint16_t)val;
				has_char = true;
				param_str = endptr;
			}
			/* Parse uuid= */
			else if (strncasecmp_local(param_str, "uuid=", 5) == 0) {
				param_str += 5;
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= sizeof(uuid_str)) {
					at_uart_send_line("ERROR");
					return;
				}
				memcpy(uuid_str, value_start, value_len);
				uuid_str[value_len] = '\0';
				param_str = value_end;
			}
			/* Parse len= */
			else if (strncasecmp_local(param_str, "len=", 4) == 0) {
				param_str += 4;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > UINT16_MAX || val == 0) {
					at_uart_send_line("ERROR");
					return;
				}
				len = (uint16_t)val;
				has_len = true;
				param_str = endptr;
			}
			/* Parse props= */
			else if (strncasecmp_local(param_str, "props=", 6) == 0) {
				param_str += 6;
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= sizeof(props_str)) {
					at_uart_send_line("ERROR");
					return;
				}
				memcpy(props_str, value_start, value_len);
				props_str[value_len] = '\0';
				has_props = true;
				param_str = value_end;
			}
			/* Parse perm= */
			else if (strncasecmp_local(param_str, "perm=", 5) == 0) {
				param_str += 5;
				const char *value_start = param_str;
				const char *value_end = param_str;
				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= sizeof(perm_str)) {
					at_uart_send_line("ERROR");
					return;
				}
				memcpy(perm_str, value_start, value_len);
				perm_str[value_len] = '\0';
				has_perm = true;
				param_str = value_end;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Validate parameters based on type */
		if (strlen(uuid_str) == 0) {
			at_uart_send_line("ERROR");
			return;
		}

		int err;
		uint16_t out_index;
		char response[64];

		if (type == TYPE_SVC) {
			/* Service: requires uuid, no other params */
			if (has_svc || has_char || has_len || has_props) {
				at_uart_send_line("ERROR");
				return;
			}
			err = at_ble_gatts_add_service(uuid_str, &out_index);
			if (err != 0) {
				at_uart_send_line("ERROR");
				return;
			}
			snprintf(response, sizeof(response), "OK,svc=%u", out_index);
			at_uart_send_line(response);
		} else if (type == TYPE_CHAR) {
			/* Characteristic: requires svc, uuid, len, props */
			if (!has_svc || !has_len || !has_props) {
				at_uart_send_line("ERROR");
				return;
			}
			uint8_t properties;
			err = at_ble_gatts_parse_properties(props_str, &properties);
			if (err != 0) {
				at_uart_send_line("ERROR");
				return;
			}
			/* Parse permissions (default: none) */
			uint8_t perm_flags = 0;
			if (has_perm) {
				err = at_ble_gatts_parse_permissions(perm_str, &perm_flags);
				if (err != 0) {
					at_uart_send_line("ERROR");
					return;
				}
			}
			err = at_ble_gatts_add_char(svc_index, uuid_str, properties, len, perm_flags, &out_index);
			if (err != 0) {
				at_uart_send_line("ERROR");
				return;
			}
			snprintf(response, sizeof(response), "OK,svc=%u,char=%u", svc_index, out_index);
			at_uart_send_line(response);
		} else if (type == TYPE_DESC) {
			/* Descriptor: requires svc, char, uuid, len, no props */
			if (!has_svc || !has_char || !has_len || has_props) {
				at_uart_send_line("ERROR");
				return;
			}
			err = at_ble_gatts_add_desc(svc_index, char_index, uuid_str, len, &out_index);
			if (err != 0) {
				at_uart_send_line("ERROR");
				return;
			}
			snprintf(response, sizeof(response), "OK,svc=%u,char=%u,desc=%u", svc_index, char_index, out_index);
			at_uart_send_line(response);
		}

		return;
	}

	/* Check for AT+GATTSREG (register composed GATT services) */
	if (strcmp(normalized, "AT+GATTSREG") == 0) {
		int ret = at_ble_gatts_register();
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTSDEVNAME (set BLE device name) */
	if (strncmp(normalized, "AT+GATTSDEVNAME", 14) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+GATTSDEVNAME" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTSDEVNAME", 12) == 0) {
				param_str += 12;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+GATTSDEVNAME" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse name parameter (quoted string = ASCII, unquoted = hex) */
				const char *name_start = param_str;
				const char *name_end = param_str;
		bool fmt_ascii = false;

		if (*name_start == '"') {
			/* Quoted string (ASCII format) */
					name_start++; /* Skip opening quote */
					name_end = strchr(name_start, '"');
					if (name_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}
			fmt_ascii = true;
				} else {
			/* Hex string - find end (whitespace or end of string) */
			while (*name_end != '\0' && !isspace((unsigned char)*name_end)) {
						name_end++;
					}
			fmt_ascii = false;
		}

		/* Check for trailing content */
		const char *trailing = name_end;
		if (*name_end == '"') {
			trailing++; /* Skip closing quote */
		}
		while (*trailing == ' ' || *trailing == '\t') {
			trailing++;
		}
		if (*trailing != '\0') {
			at_uart_send_line("ERROR");
			return;
		}

				size_t name_len = name_end - name_start;
		if (name_len == 0) {
					at_uart_send_line("ERROR");
					return;
				}

		/* Allocate buffer for name string */
		char name_buf[256]; /* Sufficient for device name */
		if (name_len >= sizeof(name_buf)) {
			at_uart_send_line("ERROR");
			return;
		}
				memcpy(name_buf, name_start, name_len);
				name_buf[name_len] = '\0';

		/* Set device name */
		int err = at_ble_set_device_name(name_buf, fmt_ascii);
		if (err != 0) {
					at_uart_send_line("ERROR");
					return;
				}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTSUPD (update GATT server characteristic value) */
	if (strncmp(normalized, "AT+GATTSUPD", 11) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
			}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+GATTSUPD" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTSUPD", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+GATTSUPD" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters: svc=<n>,char=<n>,data=<hex|"ASCII"> */
		bool has_svc = false;
		uint16_t svc_idx = 0;
		bool has_char = false;
		uint16_t char_idx = 0;
		bool fmt_ascii = false;
		bool has_data = false;
		const char *data_str = NULL;

		while (*param_str != '\0') {
			/* Skip spaces and commas */
			while (*param_str == ' ' || *param_str == '\t' || *param_str == ',') {
				param_str++;
			}
			if (*param_str == '\0') {
				break;
			}

			/* Parse parameter */
			if (strncmp(param_str, "svc=", 4) == 0) {
				param_str += 4;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > 65535) {
					at_uart_send_line("ERROR");
					return;
				}
				svc_idx = (uint16_t)val;
				has_svc = true;
				param_str = endptr;
			} else if (strncmp(param_str, "char=", 5) == 0) {
				param_str += 5;
				char *endptr;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > 65535) {
					at_uart_send_line("ERROR");
					return;
				}
				char_idx = (uint16_t)val;
				has_char = true;
				param_str = endptr;
			} else if (strncmp(param_str, "data=", 5) == 0) {
				param_str += 5;
				data_str = param_str;
				has_data = true;
				/* Data extends to end of string */
				break;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Validate required parameters */
		if (!has_svc || !has_char || !has_data || data_str == NULL) {
			at_uart_send_line("ERROR");
			return;
				}

		/* Infer format from leading quote */
		if (data_str[0] == '"') {
			fmt_ascii = true;
		} else {
			fmt_ascii = false;
		}

		/* Update characteristic value */
		int ret = at_ble_gatts_update_char(svc_idx, char_idx, data_str, fmt_ascii);
		if (ret < 0) {
					at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
					return;
				}

	/* Check for AT+CONNECTX (disconnect from current connection) */
	if (strncmp(normalized, "AT+CONNECTX", 11) == 0) {
		const char *param_str = original_cmd;
		uint8_t slot_id = AT_BLE_CONN_INDEX_ANY;
		bool has_params = false;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
				}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "CONNECTX", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
				} else {
					at_uart_send_line("ERROR");
					return;
				}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
					at_uart_send_line("ERROR");
					return;
				}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}

				slot_id = (uint8_t)value;
				param_str = endptr;
				has_params = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++;
			} else if (*param_str != '\0') {
				at_uart_send_line("ERROR");
				return;
			}
		}

		int ret = at_ble_disconnect(slot_id);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

			at_uart_send_line("OK");
		return;
	}

	/* Check for AT+REQDLE (request data length extension) */
	if (strncmp(normalized, "AT+REQDLE", 9) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		uint8_t slot_id = 0;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "REQDLE", 6) == 0) {
				param_str += 6;
		} else {
			at_uart_send_line("ERROR");
				return;
		}
		} else {
			at_uart_send_line("ERROR");
		return;
	}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse id= parameter (mandatory) */
		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				param_str += 3;
				unsigned long val = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || val > 255 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)val;
				has_id = true;
				param_str = endptr;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip comma if present */
			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_id) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_req_dle(slot_id);
		if (ret == 0) {
			at_uart_send_line("OK");
		} else if (ret == -ENOTCONN) {
			at_uart_send_line("ERROR: connection not found");
		} else if (ret == -ENOTSUP) {
			at_uart_send_line("ERROR: data length extension not supported");
		} else {
			at_uart_send_line("ERROR");
		}
		return;
	}

	/* Check for AT+REQMTU (request MTU exchange) */
	if (strncmp(normalized, "AT+REQMTU", 9) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		uint8_t slot_id = 0;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "REQMTU", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse id= parameter (mandatory) */
		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++;
			} else if (*param_str != '\0') {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_req_mtu(slot_id);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+REQPHY (request PHY update) */
	if (strncmp(normalized, "AT+REQPHY", 9) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		bool has_phy = false;
		uint8_t slot_id = 0;
		uint8_t phy_value = 0;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "REQPHY", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters: id=<n>,phy=<1mphy|2mphy|lecoded> */
		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;

				/* Skip spaces after id value */
				while (*param_str == ' ' || *param_str == '\t') {
					param_str++;
				}

				/* Check for comma and parse phy parameter */
				if (*param_str == ',') {
					param_str++;
					/* Skip spaces after comma */
					while (*param_str == ' ' || *param_str == '\t') {
						param_str++;
					}
					/* Parse phy= parameter */
					if (strncasecmp_local(param_str, "phy=", 4) == 0) {
						param_str += 4;

						/* Find the end of the value (comma or whitespace) */
						const char *value_start = param_str;
						const char *value_end = param_str;

						while (*value_end != '\0' && *value_end != ',' &&
						       !isspace((unsigned char)*value_end)) {
							value_end++;
						}

						/* Extract value */
						size_t value_len = value_end - value_start;
						if (value_len == 0 || value_len >= 16) {
							at_uart_send_line("ERROR");
							return;
						}

						char value_buf[16];
						memcpy(value_buf, value_start, value_len);
						value_buf[value_len] = '\0';

						/* Convert to lowercase for comparison */
						for (size_t i = 0; i < value_len; i++) {
							value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
						}

						if (strcmp(value_buf, "1mphy") == 0) {
							phy_value = BT_GAP_LE_PHY_1M;
							has_phy = true;
						} else if (strcmp(value_buf, "2mphy") == 0) {
							phy_value = BT_GAP_LE_PHY_2M;
							has_phy = true;
						} else if (strcmp(value_buf, "lecoded") == 0) {
							phy_value = BT_GAP_LE_PHY_CODED;
							has_phy = true;
						} else {
							at_uart_send_line("ERROR");
							return;
						}

						param_str = value_end;
					} else {
						at_uart_send_line("ERROR");
						return;
					}
					break;
				} else if (*param_str != '\0') {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id || !has_phy) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_req_phy(slot_id, phy_value);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+CONPARM (get connection parameter) */
	if (strncmp(normalized, "AT+CONPARM", 10) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		bool has_param = false;
		uint8_t slot_id = 0;
		char param_name[32] = {0};

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "CONPARM", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters: id=<n>,<param_name> */
		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;

				/* Skip spaces after id value */
				while (*param_str == ' ' || *param_str == '\t') {
					param_str++;
				}

				/* Check for comma and parse parameter name */
				if (*param_str == ',') {
					param_str++;
					/* Skip spaces after comma */
					while (*param_str == ' ' || *param_str == '\t') {
						param_str++;
					}
					/* Parse parameter name */
					size_t name_len = 0;
					while (*param_str != '\0' && *param_str != ',' && 
					       *param_str != ' ' && *param_str != '\t' &&
					       name_len < sizeof(param_name) - 1) {
						param_name[name_len++] = *param_str++;
					}
					param_name[name_len] = '\0';
					if (name_len > 0) {
						has_param = true;
					}
					break;
				} else if (*param_str != '\0') {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id || !has_param) {
			at_uart_send_line("ERROR");
			return;
		}

		char value_str[32];
		int ret = at_ble_get_conn_param(slot_id, param_name, value_str, sizeof(value_str));
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line(value_str);
		return;
	}

	/* Check for AT+PAIRRESP (respond to pairing request) */
	if (strncmp(normalized, "AT+PAIRRESP", 11) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		uint8_t slot_id = 0;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "PAIRRESP", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters */
		const char *action = NULL;
		unsigned int passkey = 0;
		bool has_passkey = false;
		uint8_t oob_local[16] = {0};
		uint8_t oob_remote[16] = {0};
		bool has_oob_local = false;
		bool has_oob_remote = false;

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				has_id = true;
				param_str = endptr;
			} else if (strncasecmp_local(param_str, "passkey=", 8) == 0) {
				char *endptr;
				long value = strtol(param_str + 8, &endptr, 10);
				if (endptr == param_str + 8 || value < 0 || value > 999999) {
					at_uart_send_line("ERROR");
					return;
				}
				passkey = (unsigned int)value;
				has_passkey = true;
				action = "passkey";
				param_str = endptr;
			} else if (*param_str == 'y' || *param_str == 'Y') {
				action = "accept";
				param_str++;
			} else if (*param_str == 'n' || *param_str == 'N') {
				action = "reject";
				param_str++;
			} else {
				/* Check if it's a 32-digit hex string (OOB data) */
				const char *hex_start = param_str;
				int hex_len = 0;
				while ((*param_str >= '0' && *param_str <= '9') ||
				       (*param_str >= 'a' && *param_str <= 'f') ||
				       (*param_str >= 'A' && *param_str <= 'F')) {
					hex_len++;
					param_str++;
				}

				if (hex_len == 32) {
					/* Parse 32 hex characters (16 bytes) for OOB */
					for (int i = 0; i < 16; i++) {
						char hex_str[3] = {hex_start[i * 2], hex_start[i * 2 + 1], '\0'};
						char *endptr;
						long value = strtol(hex_str, &endptr, 16);
						if (endptr != hex_str + 2 || value < 0 || value > 255) {
							at_uart_send_line("ERROR");
							return;
						}
						oob_local[i] = (uint8_t)value;
						oob_remote[i] = (uint8_t)value; /* Use same for both */
					}
					has_oob_local = true;
					has_oob_remote = true;
					action = "oob";
				} else {
					at_uart_send_line("ERROR");
					return;
				}
			}

			/* Skip comma separator */
			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_id) {
			at_uart_send_line("ERROR");
			return;
		}

		if (action == NULL) {
			at_uart_send_line("ERROR");
			return;
		}

		const uint8_t *oob_local_ptr = has_oob_local ? oob_local : NULL;
		const uint8_t *oob_remote_ptr = has_oob_remote ? oob_remote : NULL;
		int ret = at_ble_pairing_respond(slot_id, action, passkey, oob_local_ptr,
						oob_remote_ptr);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+PAIRED (query pairing and security level) */
	if (strncmp(normalized, "AT+PAIRED", 9) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		uint8_t slot_id = 0;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "PAIRED", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters */
		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				has_id = true;
				param_str = endptr;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip comma separator */
			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_id) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Query pairing status and security level */
		bt_security_t level;
		bool bonded;
		int ret = at_ble_pairing_query(slot_id, &level, &bonded);
		if (ret < 0) {
			if (ret == -ENOTCONN) {
				at_uart_send_line("ERROR: Not connected");
			} else {
				at_uart_send_line("ERROR");
			}
			return;
		}

		/* Format response: OK,level=<n>,bonded=<yes|no> */
		char resp[64];
		snprintf(resp, sizeof(resp), "OK,level=%u,bonded=%s", level,
			 bonded ? "yes" : "no");
		at_uart_send_line(resp);
		return;
	}

	/* Check for AT+PAIR (start pairing) */
	if (strncmp(normalized, "AT+PAIR", 7) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		uint8_t slot_id = 0;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "PAIR", 4) == 0) {
				param_str += 4;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse parameters */
		bt_security_t security_level = BT_SECURITY_L2; /* Default: L2 */

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				has_id = true;
				param_str = endptr;
			} else if (strncasecmp_local(param_str, "level=", 6) == 0) {
				char *endptr;
				long value = strtol(param_str + 6, &endptr, 10);
				if (endptr == param_str + 6 || value < 2 || value > 4) {
					at_uart_send_line("ERROR");
					return;
				}
				switch (value) {
				case 2:
					security_level = BT_SECURITY_L2;
					break;
				case 3:
					security_level = BT_SECURITY_L3;
					break;
				case 4:
					security_level = BT_SECURITY_L4;
					break;
				default:
					at_uart_send_line("ERROR");
					return;
				}
				param_str = endptr;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip comma separator */
			if (*param_str == ',') {
				param_str++;
			}
		}

		if (!has_id) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Start pairing */
		int ret = at_ble_pairing_start(slot_id, security_level);
		if (ret < 0) {
			if (ret == -EINVAL) {
				at_uart_send_line("ERROR: Security level not compatible with iocap setting");
			} else {
				at_uart_send_line("ERROR");
			}
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+BONDTEST (test if bond exists) */
	if (strncmp(normalized, "AT+BONDTEST", 11) == 0) {
		const char *param_str = original_cmd;
		bool has_mac = false;
		uint8_t mac_bytes[6] = {0};

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "BONDTEST", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse mac= parameter (mandatory) */
		if (strncasecmp_local(param_str, "mac=", 4) == 0) {
			param_str += 4;

			/* Parse 12-digit hex MAC address */
			bool valid = true;

			for (int i = 0; i < 6; i++) {
				if (param_str[0] == '\0' || param_str[1] == '\0') {
					valid = false;
					break;
				}

				char hex_str[3] = {param_str[0], param_str[1], '\0'};
				unsigned long byte_val = strtoul(hex_str, NULL, 16);

				if (byte_val > 255) {
					valid = false;
					break;
				}

				mac_bytes[i] = (uint8_t)byte_val;
				param_str += 2;
			}

			if (!valid) {
				at_uart_send_line("ERROR");
				return;
			}

			has_mac = true;
		}

		/* Check for any remaining parameters (not allowed) */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str != '\0') {
			at_uart_send_line("ERROR");
			return;
		}

		if (!has_mac) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_bond_test(mac_bytes);
		if (ret == 0) {
			at_uart_send_line("BOND_EXISTS");
		} else if (ret == -ENOENT) {
			at_uart_send_line("BOND_NOT_FOUND");
		} else {
			at_uart_send_line("ERROR");
		}
		return;
	}

	/* Check for AT+BONDDEL (delete bond) */
	if (strncmp(normalized, "AT+BONDDEL", 10) == 0) {
		const char *param_str = original_cmd;
		bool has_mac = false;
		bool has_all = false;
		uint8_t mac_bytes[6] = {0};

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "BONDDEL", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse mac= parameter or all= parameter */
		if (strncasecmp_local(param_str, "mac=", 4) == 0) {
			param_str += 4;

			/* Parse 12-digit hex MAC address */
			bool valid = true;

			for (int i = 0; i < 6; i++) {
				if (param_str[0] == '\0' || param_str[1] == '\0') {
					valid = false;
					break;
				}

				char hex_str[3] = {param_str[0], param_str[1], '\0'};
				unsigned long byte_val = strtoul(hex_str, NULL, 16);

				if (byte_val > 255) {
					valid = false;
					break;
				}

				mac_bytes[i] = (uint8_t)byte_val;
				param_str += 2;
			}

			if (!valid) {
				at_uart_send_line("ERROR");
				return;
			}

			has_mac = true;
		} else if (strncasecmp_local(param_str, "all", 3) == 0) {
			param_str += 3;
			/* Check if it's exactly "all" (followed by end or whitespace) */
			if (*param_str == '\0' || *param_str == ' ' || *param_str == '\t') {
				has_all = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* Check for any remaining parameters (not allowed) */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str != '\0') {
			at_uart_send_line("ERROR");
			return;
		}

		if (!has_mac && !has_all) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Cannot have both mac= and all */
		if (has_mac && has_all) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret;
		if (has_all) {
			ret = at_ble_bond_delete_all();
		} else {
			ret = at_ble_bond_delete(mac_bytes);
		}

		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+BONDLIST (list bonds) */
	if (strncmp(normalized, "AT+BONDLIST", 11) == 0) {
		const char *param_str = original_cmd;

		/* Skip "AT" */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "BONDLIST", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_bond_list();
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+CONNECT (connect to BLE peripheral) */
	if (strncmp(normalized, "AT+CONNECT", 10) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+CONNECT" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "CONNECT", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		uint8_t mac_bytes[6];
		uint8_t phy_value = BT_GAP_LE_PHY_1M; /* Default: 1M PHY */
		uint8_t addr_type_value = BT_ADDR_LE_RANDOM; /* Default: random */
		bool has_mac = false;
		bool has_params = false;

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+CONNECT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse mac= parameter (case insensitive key, mandatory) */
			if (strncasecmp_local(param_str, "mac=", 4) == 0) {
				param_str += 4;

				/* Parse 12-digit hex MAC address */
				bool valid = true;

				for (int i = 0; i < 6; i++) {
					if (param_str[0] == '\0' || param_str[1] == '\0') {
						valid = false;
						break;
					}

					char hex_str[3] = {param_str[0], param_str[1], '\0'};
					unsigned long byte_val = strtoul(hex_str, NULL, 16);

					if (byte_val > 255) {
						valid = false;
						break;
					}

					mac_bytes[5 - i] = (uint8_t)byte_val;
					param_str += 2;
				}

				if (!valid || (*param_str != '\0' && *param_str != ',' &&
					       !isspace((unsigned char)*param_str))) {
					at_uart_send_line("ERROR");
					return;
				}

				has_mac = true;
				has_params = true;
			}
			/* Parse phy= parameter (case insensitive key and value) */
			else if (strncasecmp_local(param_str, "phy=", 4) == 0) {
				param_str += 4;

				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;

				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}

				/* Extract value */
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 16) {
					at_uart_send_line("ERROR");
					return;
				}

				char value_buf[16];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';

				/* Convert to lowercase for comparison */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}

				if (strcmp(value_buf, "1mphy") == 0) {
					phy_value = BT_GAP_LE_PHY_1M;
				} else if (strcmp(value_buf, "lecoded") == 0) {
					phy_value = BT_GAP_LE_PHY_CODED;
				} else {
					at_uart_send_line("ERROR");
					return;
				}

				has_params = true;
				param_str = value_end;
			}
			/* Parse type= parameter */
			else if (strncasecmp_local(param_str, "type=", 5) == 0) {
				param_str += 5;

				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str ||
				    (value != BT_ADDR_LE_PUBLIC && value != BT_ADDR_LE_RANDOM)) {
					at_uart_send_line("ERROR");
					return;
				}

				addr_type_value = (uint8_t)value;
				param_str = endptr;
				has_params = true;
			} else {
				/* Unknown parameter */
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip to next parameter (comma or end) */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++; /* Skip comma */
			} else if (*param_str != '\0') {
				/* Unexpected character */
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* MAC address is mandatory */
		if (!has_mac) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Sanity check: reject AT+CONNECT if vsp_autoconnect is enabled */
		/* This prevents conflicts if VSP autoconnect would trigger a connection as well */
		if (at_ble_is_vsp_autoconnect_enabled()) {
			at_uart_send_line("ERROR: vsp_autoconnect is enabled");
			return;
		}

		/* Attempt connection (asynchronous - callback will send status) */
		at_ble_connect(mac_bytes, phy_value, addr_type_value);
		/* Command properly formatted - return OK immediately */
		/* Connection status (CONNECT or error message) will be sent asynchronously */
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+VSPCON (VSP connect - similar to AT+CONNECT but auto-requests MTU) */
	if (strncmp(normalized, "AT+VSPCON", 9) == 0) {
		/* Find the parameter start in the original command */
		const char *param_str = original_cmd;
		/* Skip "AT" (case insensitive) */
		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}
		/* Skip spaces after "AT" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}
		/* Skip "+VSPCON" (case insensitive) */
		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "VSPCON", 6) == 0) {
				param_str += 6;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		uint8_t mac_bytes[6];
		uint8_t phy_value = BT_GAP_LE_PHY_1M; /* Default: 1M PHY */
		uint8_t addr_type_value = BT_ADDR_LE_RANDOM; /* Default: random */
		bool has_mac = false;
		bool has_params = false;

		/* Require space before parameters */
		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		/* Skip any spaces after "AT+VSPCON" */
		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs separated by commas (same as AT+CONNECT) */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			/* Parse mac= parameter (case insensitive key, mandatory) */
			if (strncasecmp_local(param_str, "mac=", 4) == 0) {
				param_str += 4;

				/* Parse 12-digit hex MAC address */
				bool valid = true;

				for (int i = 0; i < 6; i++) {
					if (param_str[0] == '\0' || param_str[1] == '\0') {
						valid = false;
						break;
					}

					char hex_str[3] = {param_str[0], param_str[1], '\0'};
					unsigned long byte_val = strtoul(hex_str, NULL, 16);

					if (byte_val > 255) {
						valid = false;
						break;
					}

					mac_bytes[5 - i] = (uint8_t)byte_val;
					param_str += 2;
				}

				if (!valid || (*param_str != '\0' && *param_str != ',' &&
					       !isspace((unsigned char)*param_str))) {
					at_uart_send_line("ERROR");
					return;
				}

				has_mac = true;
				has_params = true;
			}
			/* Parse phy= parameter (case insensitive key and value) */
			else if (strncasecmp_local(param_str, "phy=", 4) == 0) {
				param_str += 4;

				/* Find the end of the value (comma or whitespace) */
				const char *value_start = param_str;
				const char *value_end = param_str;

				while (*value_end != '\0' && *value_end != ',' &&
				       !isspace((unsigned char)*value_end)) {
					value_end++;
				}

				/* Extract value */
				size_t value_len = value_end - value_start;
				if (value_len == 0 || value_len >= 16) {
					at_uart_send_line("ERROR");
					return;
				}

				char value_buf[16];
				memcpy(value_buf, value_start, value_len);
				value_buf[value_len] = '\0';

				/* Convert to lowercase for comparison */
				for (size_t i = 0; i < value_len; i++) {
					value_buf[i] = (char)tolower((unsigned char)value_buf[i]);
				}

				if (strcmp(value_buf, "1mphy") == 0) {
					phy_value = BT_GAP_LE_PHY_1M;
				} else if (strcmp(value_buf, "lecoded") == 0) {
					phy_value = BT_GAP_LE_PHY_CODED;
				} else {
					at_uart_send_line("ERROR");
					return;
				}

				has_params = true;
				param_str = value_end;
			}
			/* Parse type= parameter */
			else if (strncasecmp_local(param_str, "type=", 5) == 0) {
				param_str += 5;

				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str ||
				    (value != BT_ADDR_LE_PUBLIC && value != BT_ADDR_LE_RANDOM)) {
					at_uart_send_line("ERROR");
					return;
				}

				addr_type_value = (uint8_t)value;
				param_str = endptr;
				has_params = true;
			} else {
				/* Unknown parameter */
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip to next parameter (comma or end) */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++; /* Skip comma */
			} else if (*param_str != '\0') {
				/* Unexpected character */
				at_uart_send_line("ERROR");
				return;
			}
		}

		/* MAC address is mandatory */
		if (!has_mac) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Sanity check: reject AT+VSPCON if vsp_autoconnect is enabled */
		/* This prevents conflicts if VSP autoconnect would trigger a connection as well */
		if (at_ble_is_vsp_autoconnect_enabled()) {
			at_uart_send_line("ERROR: vsp_autoconnect is enabled");
			return;
		}

		/* Sanity check: reject AT+VSPCON if there are active non-VSP connections */
		/* AT command parsing is disabled in VSP mode, so we can't have both */
		if (at_ble_has_active_non_vsp_connections()) {
			at_uart_send_line("ERROR: active non-VSP connection exists");
			return;
		}

		/* Attempt VSP connection (asynchronous - callback will send status and auto-request MTU) */
		at_ble_connect_vsp(mac_bytes, phy_value, addr_type_value);
		/* Command properly formatted - return OK immediately */
		/* Connection status (CONNECT or error message) will be sent asynchronously */
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTQUERY (GATT query) */
	if (strncmp(normalized, "AT+GATTQUERY", 12) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		uint8_t slot_id = 0;

		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTQUERY", 9) == 0) {
				param_str += 9;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				char *endptr;
				long value = strtol(param_str + 3, &endptr, 10);
				if (endptr == param_str + 3 || value < 0 || value > 255) {
					at_uart_send_line("ERROR");
					return;
				}

				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++;
			} else if (*param_str != '\0') {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_gattquery(slot_id);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTREAD (GATT read) */
	if (strncmp(normalized, "AT+GATTREAD", 11) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		bool has_svc = false;
		bool has_char = false;
		bool has_desc = false;
		uint8_t slot_id = 0;
		uint16_t svc_idx = 0;
		uint16_t char_idx = 0;
		uint16_t desc_idx = 0;
		bool fmt_ascii = false; /* inferred later */

		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTREAD", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				param_str += 3;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 255 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;
			} else if (strncasecmp_local(param_str, "svc=", 4) == 0) {
				param_str += 4;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				svc_idx = (uint16_t)value;
				param_str = endptr;
				has_svc = true;
			} else if (strncasecmp_local(param_str, "char=", 5) == 0) {
				param_str += 5;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				char_idx = (uint16_t)value;
				param_str = endptr;
				has_char = true;
			} else if (strncasecmp_local(param_str, "desc=", 5) == 0) {
				param_str += 5;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				desc_idx = (uint16_t)value;
				param_str = endptr;
				has_desc = true;
			} else if (strncasecmp_local(param_str, "fmt=", 4) == 0) {
				param_str += 4;
				if (strncasecmp_local(param_str, "hex", 3) == 0) {
					fmt_ascii = false;
					param_str += 3;
				} else if (strncasecmp_local(param_str, "asc", 3) == 0) {
					fmt_ascii = true;
					param_str += 3;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				/* Unknown parameter */
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip to next parameter (comma or end) */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++; /* Skip comma */
			} else if (*param_str != '\0') {
				/* Unexpected character */
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id || !has_svc || !has_char) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_gattread(slot_id, svc_idx, char_idx, desc_idx, has_desc,
					   fmt_ascii);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Command properly formatted - return OK immediately */
		/* Read result will be sent asynchronously */
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTWRITE (GATT write) */
	if (strncmp(normalized, "AT+GATTWRITE", 12) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		bool has_svc = false;
		bool has_char = false;
		bool has_desc = false;
		bool has_data = false;
		bool wr_specified = false;
		uint8_t slot_id = 0;
		uint16_t svc_idx = 0;
		uint16_t char_idx = 0;
		uint16_t desc_idx = 0;
		enum at_gatt_write_mode write_mode = AT_GATT_WRITE_MODE_AUTO;
		uint8_t write_data[512];
		size_t write_data_len = 0;
		bool fmt_ascii = false; /* inferred from data */

		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTWRITE", 9) == 0) {
				param_str += 9;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs separated by commas */
		while (*param_str != '\0') {
			/* Skip leading spaces */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				param_str += 3;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 255 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;
			} else if (strncasecmp_local(param_str, "svc=", 4) == 0) {
				param_str += 4;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				svc_idx = (uint16_t)value;
				param_str = endptr;
				has_svc = true;
			} else if (strncasecmp_local(param_str, "char=", 5) == 0) {
				param_str += 5;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				char_idx = (uint16_t)value;
				param_str = endptr;
				has_char = true;
			} else if (strncasecmp_local(param_str, "desc=", 5) == 0) {
				param_str += 5;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				desc_idx = (uint16_t)value;
				param_str = endptr;
				has_desc = true;
			} else if (strncasecmp_local(param_str, "wr=", 3) == 0) {
				param_str += 3;
				if (wr_specified) {
					at_uart_send_line("ERROR");
					return;
				}

				if (*param_str == 'r' || *param_str == 'R') {
					write_mode = AT_GATT_WRITE_MODE_REQUEST;
					param_str++;
				} else if (*param_str == 'c' || *param_str == 'C') {
					write_mode = AT_GATT_WRITE_MODE_COMMAND;
					param_str++;
				} else {
					at_uart_send_line("ERROR");
					return;
				}

				wr_specified = true;
			} else if (strncasecmp_local(param_str, "data=", 5) == 0) {
				param_str += 5;

				/* Infer format from leading quote */
				if (*param_str == '"') {
					fmt_ascii = true;
				} else {
					fmt_ascii = false;
				}

				if (fmt_ascii) {
					/* ASCII format: data="..." */
					const char *data_start = param_str;

					if (*data_start != '"') {
						at_uart_send_line("ERROR");
						return;
					}

					data_start++; /* Skip opening quote */
					const char *data_end = strchr(data_start, '"');
					if (data_end == NULL) {
						at_uart_send_line("ERROR");
						return;
					}

					size_t ascii_len = data_end - data_start;
					if (ascii_len > sizeof(write_data)) {
						at_uart_send_line("ERROR");
						return;
					}

					memcpy(write_data, data_start, ascii_len);
					write_data_len = ascii_len;
					param_str = data_end + 1; /* Move past closing quote */
				} else {
					/* Hex format: data=<hex> */
					const char *hex_start = param_str;
					const char *hex_end = param_str;

					while (*hex_end != '\0' && *hex_end != ',' &&
					       !isspace((unsigned char)*hex_end)) {
						hex_end++;
					}

					size_t hex_len = hex_end - hex_start;
					if (hex_len == 0 || hex_len > (sizeof(write_data) * 2)) {
						at_uart_send_line("ERROR");
						return;
					}

					char hex_buf[1025]; /* Max 512 bytes * 2 chars + null */
					if (hex_len >= sizeof(hex_buf)) {
						at_uart_send_line("ERROR");
						return;
					}
					memcpy(hex_buf, hex_start, hex_len);
					hex_buf[hex_len] = '\0';

					if (hex_len % 2 != 0) {
						at_uart_send_line("ERROR");
						return;
					}

					for (size_t i = 0; i < hex_len / 2; i++) {
						char hex_byte[3] = {hex_buf[i * 2], hex_buf[i * 2 + 1], '\0'};
						char *endptr;
						unsigned long byte_val = strtoul(hex_byte, &endptr, 16);

						if (*endptr != '\0' || byte_val > 255) {
							at_uart_send_line("ERROR");
							return;
						}

						write_data[i] = (uint8_t)byte_val;
					}

					write_data_len = hex_len / 2;
					param_str = hex_end;
				}

				has_data = true;
			} else {
				/* Unknown parameter */
				at_uart_send_line("ERROR");
				return;
			}

			/* Skip to next parameter (comma or end) */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++; /* Skip comma */
			} else if (*param_str != '\0') {
				/* Unexpected character */
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id || !has_svc || !has_char || !has_data) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_gattwrite(slot_id, svc_idx, char_idx, desc_idx, has_desc,
					    write_data, write_data_len, write_mode);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		/* Command properly formatted - return OK immediately */
		/* Write result will be sent asynchronously */
		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTSUBX (GATT unsubscribe) */
	if (strncmp(normalized, "AT+GATTSUBX", 11) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		bool has_svc = false;
		bool has_char = false;
		uint8_t slot_id = 0;
		uint16_t svc_idx = 0;
		uint16_t char_idx = 0;

		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTSUBX", 8) == 0) {
				param_str += 8;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				param_str += 3;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 255 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;
			} else if (strncasecmp_local(param_str, "svc=", 4) == 0) {
				param_str += 4;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				svc_idx = (uint16_t)value;
				param_str = endptr;
				has_svc = true;
			} else if (strncasecmp_local(param_str, "char=", 5) == 0) {
				param_str += 5;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				char_idx = (uint16_t)value;
				param_str = endptr;
				has_char = true;
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++;
			} else if (*param_str != '\0') {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id || !has_svc || !has_char) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_gattunsubscribe(slot_id, svc_idx, char_idx);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+GATTSUB (GATT subscribe) */
	if (strncmp(normalized, "AT+GATTSUB", 10) == 0) {
		const char *param_str = original_cmd;
		bool has_id = false;
		bool has_svc = false;
		bool has_char = false;
		uint8_t slot_id = 0;
		uint16_t svc_idx = 0;
		uint16_t char_idx = 0;
		enum at_gatt_subscribe_type sub_type = AT_GATT_SUBSCRIBE_TYPE_NOTIFY;
		bool fmt_ascii = false;

		if ((param_str[0] == 'A' || param_str[0] == 'a') &&
		    (param_str[1] == 'T' || param_str[1] == 't')) {
			param_str += 2;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		if (*param_str == '+') {
			param_str++;
			if (strncasecmp_local(param_str, "GATTSUB", 7) == 0) {
				param_str += 7;
			} else {
				at_uart_send_line("ERROR");
				return;
			}
		} else {
			at_uart_send_line("ERROR");
			return;
		}

		if (*param_str != '\0' && *param_str != ' ' && *param_str != '\t') {
			at_uart_send_line("ERROR");
			return;
		}

		while (*param_str == ' ' || *param_str == '\t') {
			param_str++;
		}

		/* Parse key=value pairs */
		while (*param_str != '\0') {
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}

			if (*param_str == '\0') {
				break;
			}

			if (strncasecmp_local(param_str, "id=", 3) == 0) {
				param_str += 3;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 255 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				slot_id = (uint8_t)value;
				param_str = endptr;
				has_id = true;
			} else if (strncasecmp_local(param_str, "svc=", 4) == 0) {
				param_str += 4;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				svc_idx = (uint16_t)value;
				param_str = endptr;
				has_svc = true;
			} else if (strncasecmp_local(param_str, "char=", 5) == 0) {
				param_str += 5;
				char *endptr;
				long value = strtol(param_str, &endptr, 10);
				if (endptr == param_str || value < 0 || value > 65535 ||
				    (*endptr != '\0' && *endptr != ',' &&
				     !isspace((unsigned char)*endptr))) {
					at_uart_send_line("ERROR");
					return;
				}
				char_idx = (uint16_t)value;
				param_str = endptr;
				has_char = true;
			} else if (strncasecmp_local(param_str, "type=", 5) == 0) {
				param_str += 5;
				if (strncasecmp_local(param_str, "not", 3) == 0) {
					sub_type = AT_GATT_SUBSCRIBE_TYPE_NOTIFY;
					param_str += 3;
				} else if (strncasecmp_local(param_str, "ind", 3) == 0) {
					sub_type = AT_GATT_SUBSCRIBE_TYPE_INDICATE;
					param_str += 3;
				} else if (strncasecmp_local(param_str, "both", 4) == 0) {
					sub_type = AT_GATT_SUBSCRIBE_TYPE_BOTH;
					param_str += 4;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
			} else if (strncasecmp_local(param_str, "fmt=", 4) == 0) {
				param_str += 4;
				if (strncasecmp_local(param_str, "hex", 3) == 0) {
					fmt_ascii = false;
					param_str += 3;
				} else if (strncasecmp_local(param_str, "asc", 3) == 0) {
					fmt_ascii = true;
					param_str += 3;
				} else {
					at_uart_send_line("ERROR");
					return;
				}
			} else {
				at_uart_send_line("ERROR");
				return;
			}

			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++;
			} else if (*param_str != '\0') {
				at_uart_send_line("ERROR");
				return;
			}
		}

		if (!has_id || !has_svc || !has_char) {
			at_uart_send_line("ERROR");
			return;
		}

		int ret = at_ble_gattsubscribe(slot_id, svc_idx, char_idx, sub_type, fmt_ascii);
		if (ret < 0) {
			at_uart_send_line("ERROR");
			return;
		}

		at_uart_send_line("OK");
		return;
	}

	/* Check for AT+HELP */
	if (strcmp(normalized, "AT+HELP") == 0) {
		/* Use blocking version to ensure complete output at any baud rate */
		/* Timeout of 2000ms per line should be sufficient even at 1200 baud */
		/* (longest line ~100 bytes at 1200 baud = ~833ms, 2000ms provides safety margin) */
		at_uart_send_line_blocking("OK", 2000);
		at_uart_send_line_blocking("Supported commands:", 2000);
		at_uart_send_line_blocking("  AT", 2000);
		at_uart_send_line_blocking("  AT Z", 2000);
		at_uart_send_line_blocking("  AT I <name>", 2000);
		at_uart_send_line_blocking("  AT S <name>=<value>", 2000);
		at_uart_send_line_blocking("  AT S <name>=?", 2000);
		at_uart_send_line_blocking("  AT S ?", 2000);
		at_uart_send_line_blocking("  AT+SCAN [t=<n>][,phy=1mphy|lecoded|both][,fmt=short|ext]", 2000);
		at_uart_send_line_blocking("  AT+SCANX", 2000);
		at_uart_send_line_blocking("  AT+SCANFILTER [rssi=<n>][,mac=<addr>][,name=<name>][,dups=yes|no]", 2000);
		at_uart_send_line_blocking("  AT+SCANFILTERX", 2000);
		at_uart_send_line_blocking("  AT+CONNECT mac=<addr>[,phy=1mphy|lecoded][,type=0|1]", 2000);
		at_uart_send_line_blocking("  AT+CONNECTX [id=<n>]", 2000);
		at_uart_send_line_blocking("  AT+VSPCON mac=<addr>[,phy=1mphy|lecoded][,type=0|1]", 2000);
		at_uart_send_line_blocking("  AT+ADVADD [rpt=<adv|scn>][,ad=0x<hex>],data=<hex>|\"<ascii>\"", 2000);
		at_uart_send_line_blocking("  AT+ADVCHANGE rpt=<adv|scn>,idx=<n>,data=<hex>|\"<ascii>\"", 2000);
		at_uart_send_line_blocking("  AT+ADVCLR [rpt=<adv|scn>]", 2000);
		at_uart_send_line_blocking("  AT+ADVSTART type=<ADV_IND|ADV_DIRECT_IND|ADV_SCAN_IND|ADV_NONCONN_IND>,int=<n>", 2000);
		at_uart_send_line_blocking("  AT+ADVSTOP", 2000);
		at_uart_send_line_blocking("  AT+ADVRESTART", 2000);
		at_uart_send_line_blocking("  AT+ADVSAVE [rpt=<adv|scn>]", 2000);
		at_uart_send_line_blocking("  AT+ADVLOAD [rpt=<adv|scn>]", 2000);
		at_uart_send_line_blocking("  AT+ADVDEL [rpt=<adv|scn>]", 2000);
		at_uart_send_line_blocking("  AT+EADVCLR", 2000);
		at_uart_send_line_blocking("  AT+EADVADD ad=0x<hex>,data=<hex|\"ascii\">", 2000);
		at_uart_send_line_blocking("  AT+EADVCHANGE idx=<n>,data=<hex|\"ascii\">", 2000);
		at_uart_send_line_blocking("  AT+EADVSTART type=<ADV_IND|ADV_SCAN_IND|ADV_NONCONN_IND>,int=<n>[,phy=1mphy|lecoded]", 2000);
		at_uart_send_line_blocking("  AT+EADVSTOP", 2000);
		at_uart_send_line_blocking("  AT+GATTSADD type=<svc|char|desc>,[svc=<n>,[char=<m>]],uuid=<uuid>,len=<n>[,props=<rd|wrc|wrr|not|ind>][,perm=<none|enc|auth>]", 2000);
		at_uart_send_line_blocking("  AT+GATTSREG", 2000);
		at_uart_send_line_blocking("  AT+GATTSUPD svc=<n>,char=<n>,data=<hex|\"ASCII\">", 2000);
		at_uart_send_line_blocking("  AT+GATTSDEVNAME <name>|\"<name>\"", 2000);
		at_uart_send_line_blocking("  AT+REQMTU id=<n>", 2000);
		at_uart_send_line_blocking("  AT+REQDLE id=<n>", 2000);
		at_uart_send_line_blocking("  AT+REQPHY id=<n>,phy=<1mphy|2mphy|lecoded>", 2000);
		at_uart_send_line_blocking("  AT+CONPARM id=<n>,<param>", 2000);
		at_uart_send_line_blocking("  AT+PAIR id=<n>[,level=2|3|4]", 2000);
		at_uart_send_line_blocking("  AT+PAIRED id=<n>", 2000);
		at_uart_send_line_blocking("  AT+PAIRRESP id=<n>,passkey=<n>|y|Y|n|N|<32hex>", 2000);
		at_uart_send_line_blocking("  AT+BONDTEST mac=<addr>", 2000);
		at_uart_send_line_blocking("  AT+BONDDEL mac=<addr>|all", 2000);
		at_uart_send_line_blocking("  AT+BONDLIST", 2000);
		at_uart_send_line_blocking("  AT+GATTQUERY id=<n>", 2000);
		at_uart_send_line_blocking("  AT+GATTREAD id=<n>,svc=<n>,char=<n>[,desc=<n>][,fmt=hex|asc]", 2000);
		at_uart_send_line_blocking("  AT+GATTWRITE id=<n>,svc=<n>,char=<n>[,desc=<n>][,wr=r|c],data=<hex>|\"<ascii>\"", 2000);
		at_uart_send_line_blocking("  AT+GATTSUB id=<n>,svc=<n>,char=<n>[,type=not|ind|both][,fmt=hex|asc]", 2000);
		at_uart_send_line_blocking("  AT+GATTSUBX id=<n>,svc=<n>,char=<n>", 2000);
#if defined(CONFIG_ZAPHOD_NFC_T2T)
		at_uart_send_line_blocking("  AT+NFCADD [type=<text|uri>][,lang=\"<cc>\"],<payload>", 2000);
		at_uart_send_line_blocking("  AT+NFCCHANGE id=<n>[,type=<text|uri>],<payload>", 2000);
		at_uart_send_line_blocking("  AT+NFCCLR", 2000);
		at_uart_send_line_blocking("  AT+NFCREG", 2000);
		at_uart_send_line_blocking("  AT+NFCSTART", 2000);
		at_uart_send_line_blocking("  AT+NFCSTOP", 2000);
#endif
		at_uart_send_line_blocking("  AT+GPIOCFG <ctrl>.<pin>=din|dout|ain|pwm[,pull=up|down|none][,int=hi|lo|both|off][,freq=<hz>]", 2000);
		at_uart_send_line_blocking("  AT+GPIOGET <ctrl>.<pin>", 2000);
		at_uart_send_line_blocking("  AT+GPIOSET <ctrl>.<pin>=0|1", 2000);
		at_uart_send_line_blocking("  AT+HELP", 2000);
		at_uart_send_line_blocking("Asynchronous events:", 2000);
		at_uart_send_line_blocking("  CONNECTED id=<n>,mac=<addr>", 2000);
		at_uart_send_line_blocking("  DISCONNECTED id=<n>,reason=0x<rr>", 2000);
		at_uart_send_line_blocking("  MTU_CHANGED id=<n>,mtu=<size>", 2000);
		at_uart_send_line_blocking("  PHY_CHANGED id=<n>,tx_phy=<phy>,rx_phy=<phy>", 2000);
		at_uart_send_line_blocking("  Could not initiate connection to <addr> (id=<slot> err=<code>)", 2000);
		at_uart_send_line_blocking("  Could not connect to <addr> (id=<slot> err=<code>)", 2000);
		at_uart_send_line_blocking("  GATT id=<n>,status=OK/ERROR,...", 2000);
		at_uart_send_line_blocking("  ENDGATT", 2000);
		at_uart_send_line_blocking("  GATTRD id=<n>,status=OK/ERROR,data=<hex>|\"<ascii>\"", 2000);
		at_uart_send_line_blocking("  GATTWR id=<n>,status=OK/ERROR", 2000);
		at_uart_send_line_blocking("  GATTSUB id=<n>,svc=<n>,char=<n>,status=SUB/ERROR,type=<mode>", 2000);
		at_uart_send_line_blocking("  GATTN id=<n>,svc=<n>,char=<n>,type=<mode>,data=<hex|\"ascii\">", 2000);
		at_uart_send_line_blocking("  GATTN id=<n>,svc=<n>,char=<n>,status=UNSUB", 2000);
		at_uart_send_line_blocking("  GATTSWR id=<n>,svc=<n>,char=<n>[,desc=<n>],wr=<wrc|wrr>,data=<hex>", 2000);
		at_uart_send_line_blocking("  GATTSRD id=<n>,svc=<n>,char=<n>[,desc=<n>],data=<hex>", 2000);
		at_uart_send_line_blocking("  GATTSN id=<n>,svc=<n>,char=<n>,action=<sub|unsub>,type=<none|not|ind>", 2000);
		at_uart_send_line_blocking("  PAIRING_SECURITY_CHANGED id=<n>,mac=<addr>,level=<n>[,err=<n>]", 2000);
		at_uart_send_line_blocking("  PAIRING_COMPLETE id=<n>,mac=<addr>,bonded=<yes|no>", 2000);
		at_uart_send_line_blocking("  PAIRING_FAILED id=<n>,mac=<addr>,reason=<n>", 2000);
		at_uart_send_line_blocking("  PAIRING_CANCELLED id=<n>,mac=<addr>", 2000);
		at_uart_send_line_blocking("  PAIRING_CONFIRM id=<n>,mac=<addr>", 2000);
		at_uart_send_line_blocking("  PAIRING_PASSKEY_DISPLAY id=<n>,mac=<addr>,passkey=<n>", 2000);
		at_uart_send_line_blocking("  PAIRING_PASSKEY_ENTRY id=<n>,mac=<addr>", 2000);
		at_uart_send_line_blocking("  PAIRING_PASSKEY_CONFIRM id=<n>,mac=<addr>,passkey=<n>", 2000);
		at_uart_send_line_blocking("  PAIRING_OOB_REQUEST id=<n>,mac=<addr>[,oob_type=local|remote|both]", 2000);
		at_uart_send_line_blocking("  BONDLIST count=<n>", 2000);
		at_uart_send_line_blocking("  BOND mac=<addr>,type=<n>", 2000);
		at_uart_send_line_blocking("  BOND_EXISTS", 2000);
		at_uart_send_line_blocking("  BOND_NOT_FOUND", 2000);
		at_uart_send_line_blocking("  VSP_MODE_ACTIVE id=<n>", 2000);
		at_uart_send_line_blocking("  VSP_MODE_INACTIVE id=<n>,reason=<reason>", 2000);
		at_uart_send_line_blocking("  VSP_SVC_NOT_FOUND id=<n>,expected_uuid=<uuid>", 2000);
		at_uart_send_line_blocking("  VSP_TX_NOT_FOUND id=<n>,expected_uuid=<uuid>", 2000);
		at_uart_send_line_blocking("  VSP_RX_NOT_FOUND id=<n>,expected_uuid=<uuid>", 2000);
		at_uart_send_line_blocking("  VSP_MODE_ERROR id=<n>,err=<error>", 2000);
		at_uart_send_line_blocking("  VSP_AUTOCONNECT_FOUND", 2000);
		at_uart_send_line_blocking("  VSP_AUTOCONNECT_TIMEOUT", 2000);
		at_uart_send_line_blocking("  GPIOINT <ctrl>.<pin>=hi|lo", 2000);
#if defined(CONFIG_ZAPHOD_NFC_T2T)
		at_uart_send_line_blocking("  NFC FIELD_ON", 2000);
		at_uart_send_line_blocking("  NFC DATA_READ", 2000);
		at_uart_send_line_blocking("  NFC FIELD_OFF", 2000);
		at_uart_send_line_blocking("  NFC STOPPED", 2000);
#endif
		return;
	}

	at_uart_send_line("ERROR");
}

/* Callback function called from work queue when a complete line is received */
static void at_command_callback(const char *line, size_t len)
{
	ARG_UNUSED(len);

	/* Process the command */
	at_process_command(line);
}

int main(void)
{
	int ret = at_uart_init();

	if (ret < 0) {
		printk("Failed to initialize AT UART (%d)\n", ret);
		return ret;
	}

	/* Initialize settings subsystem */
	ret = at_settings_init();
	if (ret < 0) {
		printk("Failed to initialize settings (%d)\n", ret);
		return ret;
	}

	/* Apply persisted UART baud (if stored) before registering callbacks */
	int32_t stored_baud = 0;
	if (at_settings_get("uart_baud", &stored_baud) == 0) {
		if (at_uart_set_baudrate((uint32_t)stored_baud) != 0) {
			printk("Warning: failed to apply stored UART baud %d\n", (int)stored_baud);
		}
	}

	/* Apply persisted UART flow control setting (if stored) */
	at_uart_apply_flow_control_setting();

	/* Register callback for received command lines */
	ret = at_uart_register_callback(at_command_callback);
		if (ret < 0) {
		printk("Failed to register AT UART callback (%d)\n", ret);
		return ret;
	}

	/* Initialize BLE */
	ret = at_ble_init();
	if (ret < 0) {
		printk("Failed to initialize BLE (%d)\n", ret);
		return ret;
	}

#if defined(CONFIG_ZAPHOD_NFC_T2T)
	/* Initialize NFC (if enabled for this board). Errors are logged but
	 * not treated as fatal for the whole application.
	 */
	ret = at_nfc_init();
	if (ret < 0) {
		printk("Failed to initialize NFC (%d)\n", ret);
	}
#endif

	at_uart_send_line("OK");

#if defined(CONFIG_USBD_CDC_ACM_CLASS)
	/* USB CDC ACM: AT command processing is now active */
	/* The "OK" message above confirms initialization */
#endif

	/* Main loop - commands are now processed asynchronously via callback */
	while (true) {
		k_sleep(K_FOREVER);
	}

	return 0;
}
