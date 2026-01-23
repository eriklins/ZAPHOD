/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * Settings storage implementation
 *
 * This module implements persistent configuration storage using Zephyr's
 * settings subsystem with NVS (Non-Volatile Storage) backend. It manages
 * all ATS (AT Settings) parameters including BLE connection parameters,
 * advertising settings, VSP configuration, GPIO settings, and more.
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

#include "at_settings.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zephyr/settings/settings.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/sys/util.h>

/* Default values (Zephyr defaults) */
#define AT_SETTINGS_DEFAULT_SCAN_INTERVAL BT_GAP_SCAN_FAST_INTERVAL
#define AT_SETTINGS_DEFAULT_SCAN_WINDOW   BT_GAP_SCAN_FAST_WINDOW
#define AT_SETTINGS_DEFAULT_SCAN_INTERVAL_CODED BT_GAP_SCAN_FAST_INTERVAL
#define AT_SETTINGS_DEFAULT_SCAN_WINDOW_CODED   BT_GAP_SCAN_FAST_WINDOW
/* TX power: Default 0 dBm (board-specific min/max from Kconfig) */
#define AT_SETTINGS_DEFAULT_TX_POWER 0  /* 0 dBm */
/* Slave latency: BLE connection latency (0 to 499 per Bluetooth spec) */
#define AT_SETTINGS_DEFAULT_SLAVE_LATENCY 0  /* 0 (no latency) */
/* Connection timeout: BLE connection creation timeout in seconds */
/* Default matches CONFIG_BT_CREATE_CONN_TIMEOUT (30 seconds in prj.conf) */
#define AT_SETTINGS_DEFAULT_CONN_TIMEOUT 30  /* 30 seconds */
/* Supervision timeout: BLE connection supervision timeout (in units of 10ms) */
/* Default matches BT_LE_CONN_PARAM_DEFAULT (4000ms = 400 in units of 10ms) */
#define AT_SETTINGS_DEFAULT_SUP_TIMEOUT 400  /* 4000ms = 400 in units of 10ms */
/* Connection interval: BLE connection interval (in units of 1.25ms) */
/* Defaults match BT_GAP_INIT_CONN_INT_MIN and BT_GAP_INIT_CONN_INT_MAX */
#define AT_SETTINGS_DEFAULT_CONN_INT_MIN BT_GAP_INIT_CONN_INT_MIN  /* 30ms = 24 in units of 1.25ms */
#define AT_SETTINGS_DEFAULT_CONN_INT_MAX BT_GAP_INIT_CONN_INT_MAX  /* 50ms = 40 in units of 1.25ms */
/* I/O capability default */
#define AT_SETTINGS_DEFAULT_IOCAP "justworks"
#define AT_SETTINGS_MAX_IOCAP_LEN 128
/* Fixed passkey default: "random" means use random passkeys */
#define AT_SETTINGS_DEFAULT_PASSKEY "random"
#define AT_SETTINGS_MAX_PASSKEY_LEN 16
/* VSP UUID defaults (128-bit UUID as 32 hex characters) */
#define AT_SETTINGS_DEFAULT_VSP_SVC_UUID "569a1101b87f490c92cb11ba5ea5167c"
#define AT_SETTINGS_DEFAULT_VSP_TX_UUID "569a2000b87f490c92cb11ba5ea5167c"
#define AT_SETTINGS_DEFAULT_VSP_RX_UUID "569a2001b87f490c92cb11ba5ea5167c"
#define AT_SETTINGS_DEFAULT_VSP_WR_MODE "command"
#define AT_SETTINGS_MAX_VSP_UUID_LEN 33  /* 32 hex chars + null terminator */
/* VSP RX props default */
#define AT_SETTINGS_DEFAULT_VSP_RX_PROPS "wrr"
/* VSP autoconnect default */
#define AT_SETTINGS_DEFAULT_VSP_AUTOCONNECT "n"
#define AT_SETTINGS_MAX_VSP_AUTOCONNECT_LEN 64  /* e.g., "001122334455,timeout=30,type=1" */
/* Advertisement autostart default */
#define AT_SETTINGS_DEFAULT_ADV_AUTOSTART "n"
#define AT_SETTINGS_MAX_ADV_AUTOSTART_LEN 32  /* e.g., "ADV_NONCONN_IND|10240" */
/* VSP disconnect GPIO default */
#define AT_SETTINGS_DEFAULT_VSP_DISCON "none"
#define AT_SETTINGS_MAX_VSP_DISCON_LEN 32  /* e.g., "1.13|hi,pull=up" or "9.0|lo,pull=down" */

/* Valid I/O capability values */
static const char *const iocap_valid_values[] = {
	"justworks",
	"passkey_entry",
	"passkey_display",
	"passkey_compare",
	"out-of-band",
};
#define IOCAP_VALID_VALUES_COUNT ARRAY_SIZE(iocap_valid_values)

/* Min/max values for settings */
/* BLE scan parameters are in units of 0.625ms */
/* Minimum: 0x0004 (2.5ms), Maximum: 0x4000 (10.24s) per Bluetooth spec */
#define AT_SETTINGS_MIN_SCAN_INTERVAL 0x0004  /* 2.5ms */
#define AT_SETTINGS_MAX_SCAN_INTERVAL 0x4000  /* 10.24s */
#define AT_SETTINGS_MIN_SCAN_WINDOW   0x0004  /* 2.5ms */
#define AT_SETTINGS_MAX_SCAN_WINDOW   0x4000  /* 10.24s (but should be <= interval) */
#define AT_SETTINGS_MIN_SCAN_INTERVAL_CODED 0x0004  /* 2.5ms */
#define AT_SETTINGS_MAX_SCAN_INTERVAL_CODED 0x4000  /* 10.24s */
#define AT_SETTINGS_MIN_SCAN_WINDOW_CODED   0x0004  /* 2.5ms */
#define AT_SETTINGS_MAX_SCAN_WINDOW_CODED   0x4000  /* 10.24s (but should be <= interval) */
/* TX power: Board-specific limits from Kconfig */
/* Defaults: -20 to +8 dBm, but can be overridden per board */
#define AT_SETTINGS_MIN_TX_POWER CONFIG_ZAPHOD_TX_POWER_MIN
#define AT_SETTINGS_MAX_TX_POWER CONFIG_ZAPHOD_TX_POWER_MAX
/* Slave latency: BLE connection latency range (0 to 499 per Bluetooth spec) */
/* Source: BT_HCI_LE_PERIPHERAL_LATENCY_MAX = 0x01F3 = 499 */
#define AT_SETTINGS_MIN_SLAVE_LATENCY 0    /* 0 (no latency) */
#define AT_SETTINGS_MAX_SLAVE_LATENCY BT_HCI_LE_PERIPHERAL_LATENCY_MAX  /* 499 (max per Bluetooth spec) */
/* Connection timeout: BLE connection creation timeout range (1 to 655 seconds per Zephyr Kconfig) */
/* Source: CONFIG_BT_CREATE_CONN_TIMEOUT range 1-655 seconds */
#define AT_SETTINGS_MIN_CONN_TIMEOUT 1     /* 1 second */
#define AT_SETTINGS_MAX_CONN_TIMEOUT 655   /* 655 seconds (max per Zephyr Kconfig) */
/* Supervision timeout: BLE connection supervision timeout range (100ms to 32000ms per Bluetooth spec) */
/* Source: Bluetooth Core Specification, range 0x000A (100ms) to 0x0C80 (32000ms) in units of 10ms */
#define AT_SETTINGS_MIN_SUP_TIMEOUT 10     /* 100ms = 10 in units of 10ms */
#define AT_SETTINGS_MAX_SUP_TIMEOUT 3200   /* 32000ms = 3200 in units of 10ms */
/* Connection interval: BLE connection interval range (7.5ms to 4000ms per Bluetooth spec) */
/* Source: Bluetooth Core Specification, range 0x0006 (7.5ms) to 0x0C80 (4000ms) in units of 1.25ms */
#define AT_SETTINGS_MIN_CONN_INT 0x0006    /* 7.5ms = 6 in units of 1.25ms */
#define AT_SETTINGS_MAX_CONN_INT 0x0C80    /* 4000ms = 3200 in units of 1.25ms */
/* UART baud rate (bps) */
#define AT_SETTINGS_DEFAULT_UART_BAUD 115200
#define AT_SETTINGS_MIN_UART_BAUD 1200
#define AT_SETTINGS_MAX_UART_BAUD 2000000
/* UART RTS threshold (buffer fill percentage at which RTS deasserts) */
#define AT_SETTINGS_DEFAULT_UART_RTS_THRESHOLD 10  /* 10% buffer fill */
#define AT_SETTINGS_MIN_UART_RTS_THRESHOLD 1       /* 1% minimum */
#define AT_SETTINGS_MAX_UART_RTS_THRESHOLD 100     /* 100% maximum */

/* Setting metadata structure */
struct setting_metadata {
	const char *name;
	int32_t min_value;
	int32_t max_value;
	int32_t default_value;
};

/* Settings metadata table */
static const struct setting_metadata settings_metadata[] = {
	{
		.name = "scan_interval",
		.min_value = AT_SETTINGS_MIN_SCAN_INTERVAL,
		.max_value = AT_SETTINGS_MAX_SCAN_INTERVAL,
		.default_value = AT_SETTINGS_DEFAULT_SCAN_INTERVAL,
	},
	{
		.name = "scan_window",
		.min_value = AT_SETTINGS_MIN_SCAN_WINDOW,
		.max_value = AT_SETTINGS_MAX_SCAN_WINDOW,
		.default_value = AT_SETTINGS_DEFAULT_SCAN_WINDOW,
	},
	{
		.name = "scan_interval_coded",
		.min_value = AT_SETTINGS_MIN_SCAN_INTERVAL_CODED,
		.max_value = AT_SETTINGS_MAX_SCAN_INTERVAL_CODED,
		.default_value = AT_SETTINGS_DEFAULT_SCAN_INTERVAL_CODED,
	},
	{
		.name = "scan_window_coded",
		.min_value = AT_SETTINGS_MIN_SCAN_WINDOW_CODED,
		.max_value = AT_SETTINGS_MAX_SCAN_WINDOW_CODED,
		.default_value = AT_SETTINGS_DEFAULT_SCAN_WINDOW_CODED,
	},
#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
	{
		.name = "tx_power",
		.min_value = AT_SETTINGS_MIN_TX_POWER,
		.max_value = AT_SETTINGS_MAX_TX_POWER,
		.default_value = AT_SETTINGS_DEFAULT_TX_POWER,
	},
#endif
	{
		.name = "slave_latency",
		.min_value = AT_SETTINGS_MIN_SLAVE_LATENCY,
		.max_value = AT_SETTINGS_MAX_SLAVE_LATENCY,
		.default_value = AT_SETTINGS_DEFAULT_SLAVE_LATENCY,
	},
	{
		.name = "conn_timeout",
		.min_value = AT_SETTINGS_MIN_CONN_TIMEOUT,
		.max_value = AT_SETTINGS_MAX_CONN_TIMEOUT,
		.default_value = AT_SETTINGS_DEFAULT_CONN_TIMEOUT,
	},
	{
		.name = "sup_timeout",
		.min_value = AT_SETTINGS_MIN_SUP_TIMEOUT,
		.max_value = AT_SETTINGS_MAX_SUP_TIMEOUT,
		.default_value = AT_SETTINGS_DEFAULT_SUP_TIMEOUT,
	},
	{
		.name = "conn_int_min",
		.min_value = AT_SETTINGS_MIN_CONN_INT,
		.max_value = AT_SETTINGS_MAX_CONN_INT,
		.default_value = AT_SETTINGS_DEFAULT_CONN_INT_MIN,
	},
	{
		.name = "conn_int_max",
		.min_value = AT_SETTINGS_MIN_CONN_INT,
		.max_value = AT_SETTINGS_MAX_CONN_INT,
		.default_value = AT_SETTINGS_DEFAULT_CONN_INT_MAX,
	},
	{
		.name = "uart_baud",
		.min_value = AT_SETTINGS_MIN_UART_BAUD,
		.max_value = AT_SETTINGS_MAX_UART_BAUD,
		.default_value = AT_SETTINGS_DEFAULT_UART_BAUD,
	},
	{
		.name = "uart_rts_level",
		.min_value = AT_SETTINGS_MIN_UART_RTS_THRESHOLD,
		.max_value = AT_SETTINGS_MAX_UART_RTS_THRESHOLD,
		.default_value = AT_SETTINGS_DEFAULT_UART_RTS_THRESHOLD,
	},
};

/* String settings metadata */
struct string_setting_metadata {
	const char *name;
	const char *default_value;
	size_t max_len;
};

static const struct string_setting_metadata string_settings_metadata[] = {
	{
		.name = "iocap",
		.default_value = AT_SETTINGS_DEFAULT_IOCAP,
		.max_len = AT_SETTINGS_MAX_IOCAP_LEN,
	},
	{
		.name = "bondable",
		.default_value = "n",
		.max_len = 4, /* "yes" or "no" */
	},
	{
		.name = "vsp_svc_uuid",
		.default_value = AT_SETTINGS_DEFAULT_VSP_SVC_UUID,
		.max_len = AT_SETTINGS_MAX_VSP_UUID_LEN,
	},
	{
		.name = "vsp_tx_uuid",
		.default_value = AT_SETTINGS_DEFAULT_VSP_TX_UUID,
		.max_len = AT_SETTINGS_MAX_VSP_UUID_LEN,
	},
	{
		.name = "vsp_rx_uuid",
		.default_value = AT_SETTINGS_DEFAULT_VSP_RX_UUID,
		.max_len = AT_SETTINGS_MAX_VSP_UUID_LEN,
	},
	{
		.name = "vsp_wr_mode",
		.default_value = AT_SETTINGS_DEFAULT_VSP_WR_MODE,
		.max_len = 9, /* "response" + null terminator */
	},
	{
		.name = "vsp_rx_props",
		.default_value = AT_SETTINGS_DEFAULT_VSP_RX_PROPS,
		.max_len = 8, /* "wrc|wrr" */
	},
	{
		.name = "vsp_mode",
		.default_value = "n",
		.max_len = 2, /* "y" or "n" + null terminator */
	},
	{
		.name = "vsp_tx_props",
		.default_value = "not",
		.max_len = 16, /* "rd|not|ind" + null terminator */
	},
	{
		.name = "adv_autostart",
		.default_value = AT_SETTINGS_DEFAULT_ADV_AUTOSTART,
		.max_len = AT_SETTINGS_MAX_ADV_AUTOSTART_LEN,
	},
	{
		.name = "default_phy",
		.default_value = "1mphy|2mphy|lecoded",
		.max_len = 32,
	},
	{
		.name = "gattsrd_event",
		.default_value = "n",
		.max_len = 2, /* "y" or "n" + null terminator */
	},
	{
		.name = "vsp_autoconnect",
		.default_value = AT_SETTINGS_DEFAULT_VSP_AUTOCONNECT,
		.max_len = AT_SETTINGS_MAX_VSP_AUTOCONNECT_LEN,
	},
	{
		.name = "gpio_conn",
		.default_value = "none",
		.max_len = 16, /* e.g., "9.0|hi" or "1.14|lo" */
	},
	{
		.name = "gpio_ovfl",
		.default_value = "none",
		.max_len = 16, /* e.g., "9.0|hi" or "1.14|lo" */
	},
	{
		.name = "vsp_discon",
		.default_value = AT_SETTINGS_DEFAULT_VSP_DISCON,
		.max_len = AT_SETTINGS_MAX_VSP_DISCON_LEN,
	},
	{
		.name = "nfc_event",
		.default_value = "n",
		.max_len = 2, /* "y" or "n" + null terminator */
	},
	{
		.name = "uart_flow",
		.default_value = "n",
		.max_len = 2, /* "y" or "n" + null terminator */
	},
	{
		.name = "passkey",
		.default_value = AT_SETTINGS_DEFAULT_PASSKEY,
		.max_len = AT_SETTINGS_MAX_PASSKEY_LEN,
	},
};

/* Helper function to find string setting metadata */
static const struct string_setting_metadata *find_string_setting_metadata(const char *name)
{
	for (size_t i = 0; i < ARRAY_SIZE(string_settings_metadata); i++) {
		if (strcmp(string_settings_metadata[i].name, name) == 0) {
			return &string_settings_metadata[i];
		}
	}
	return NULL;
}

/* Helper function to find setting metadata */
static const struct setting_metadata *find_setting_metadata(const char *name)
{
	for (size_t i = 0; i < ARRAY_SIZE(settings_metadata); i++) {
		if (strcmp(settings_metadata[i].name, name) == 0) {
			return &settings_metadata[i];
		}
	}
	return NULL;
}

/* Minimal settings handler - needed for settings_save_one to work */
static int settings_handler_set(const char *name, size_t len,
				settings_read_cb read_cb, void *cb_arg)
{
	/* We don't use this for loading (we use settings_load_one directly),
	 * but we need to register a handler for the subtree */
	ARG_UNUSED(name);
	ARG_UNUSED(len);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(cb_arg);
	return -ENOENT;
}

SETTINGS_STATIC_HANDLER_DEFINE(at_settings, "at", NULL,
			       settings_handler_set, NULL, NULL);

int at_settings_init(void)
{
	int err;

	err = settings_subsys_init();
	if (err) {
		return err;
	}

	return 0;
}

int at_settings_set(const char *name, int32_t value)
{
	int err;
	char full_name[32];
	const struct setting_metadata *meta;

	if (name == NULL) {
		return -EINVAL;
	}

	/* Find setting metadata */
	meta = find_setting_metadata(name);
	if (meta == NULL) {
		return -EINVAL;
	}

	/* Validate value against min/max */
	if (value < meta->min_value || value > meta->max_value) {
		return -ERANGE;
	}

	/* Additional validation: maintain relationship between scan_interval and scan_window */
	if (strcmp(name, "scan_window") == 0) {
		/* scan_window must not exceed scan_interval */
		int32_t scan_interval;
		if (at_settings_get("scan_interval", &scan_interval) == 0) {
			if (value > scan_interval) {
				return -ERANGE;
			}
		}
	} else if (strcmp(name, "scan_interval") == 0) {
		/* scan_interval must not be less than scan_window */
		int32_t scan_window;
		if (at_settings_get("scan_window", &scan_window) == 0) {
			if (value < scan_window) {
				return -ERANGE;
			}
		}
	} else if (strcmp(name, "scan_window_coded") == 0) {
		/* scan_window_coded must not exceed scan_interval_coded */
		int32_t scan_interval_coded;
		if (at_settings_get("scan_interval_coded", &scan_interval_coded) == 0) {
			if (value > scan_interval_coded) {
				return -ERANGE;
			}
		}
	} else if (strcmp(name, "scan_interval_coded") == 0) {
		/* scan_interval_coded must not be less than scan_window_coded */
		int32_t scan_window_coded;
		if (at_settings_get("scan_window_coded", &scan_window_coded) == 0) {
			if (value < scan_window_coded) {
				return -ERANGE;
			}
		}
	} else if (strcmp(name, "conn_int_max") == 0) {
		/* conn_int_max must not be less than conn_int_min */
		int32_t conn_int_min;
		if (at_settings_get("conn_int_min", &conn_int_min) == 0) {
			if (value < conn_int_min) {
				return -ERANGE;
			}
		}
	} else if (strcmp(name, "conn_int_min") == 0) {
		/* conn_int_min must not be greater than conn_int_max */
		int32_t conn_int_max;
		if (at_settings_get("conn_int_max", &conn_int_max) == 0) {
			if (value > conn_int_max) {
				return -ERANGE;
			}
		}
	}

	/* Build full name and save */
	snprintf(full_name, sizeof(full_name), "at/%s", name);
	err = settings_save_one(full_name, &value, sizeof(value));

	/* settings_save_one returns:
	 * - negative value on error (e.g., -ENOENT if no backend registered)
	 * - 0 or positive value on success (positive = bytes written)
	 */
	if (err < 0) {
		return err;
	}

	/* Success (0 or positive) */
	return 0;
}

int at_settings_get(const char *name, int32_t *value)
{
	ssize_t len;
	char full_name[32];
	const struct setting_metadata *meta;

	if (name == NULL || value == NULL) {
		return -EINVAL;
	}

	/* Find setting metadata */
	meta = find_setting_metadata(name);
	if (meta == NULL) {
		return -EINVAL;
	}

	/* Build full name and load from storage */
	snprintf(full_name, sizeof(full_name), "at/%s", name);
	len = settings_load_one(full_name, value, sizeof(*value));

	if (len <= 0) {
		/* Setting not found (len == 0) or error (len < 0), return default */
		return at_settings_get_default(name, value);
	}

	if (len != sizeof(*value)) {
		return -EINVAL;
	}

	return 0;
}

int at_settings_get_default(const char *name, int32_t *value)
{
	const struct setting_metadata *meta;

	if (name == NULL || value == NULL) {
		return -EINVAL;
	}

	/* Find setting metadata */
	meta = find_setting_metadata(name);
	if (meta == NULL) {
		return -EINVAL;
	}

	*value = meta->default_value;
	return 0;
}

int at_settings_get_range(const char *name, int32_t *min, int32_t *max, int32_t *default_val)
{
	const struct setting_metadata *meta;

	if (name == NULL || min == NULL || max == NULL || default_val == NULL) {
		return -EINVAL;
	}

	/* Find setting metadata */
	meta = find_setting_metadata(name);
	if (meta == NULL) {
		return -EINVAL;
	}

	*min = meta->min_value;
	*max = meta->max_value;
	*default_val = meta->default_value;
	return 0;
}

int at_settings_restore(void)
{
	int err;

	/* Restore all integer settings to their default values and save them */
	for (size_t i = 0; i < ARRAY_SIZE(settings_metadata); i++) {
		err = at_settings_set(settings_metadata[i].name,
				      settings_metadata[i].default_value);
		if (err < 0) {
			return err;
		}
	}

	/* Restore all string settings to their default values and save them */
	for (size_t i = 0; i < ARRAY_SIZE(string_settings_metadata); i++) {
		err = at_settings_set_string(string_settings_metadata[i].name,
					     string_settings_metadata[i].default_value);
		if (err < 0) {
			return err;
		}
	}

	return 0;
}

int at_settings_list_keys(char *buffer, size_t buffer_size)
{
	size_t pos = 0;
	size_t int_count = ARRAY_SIZE(settings_metadata);
	size_t string_count = ARRAY_SIZE(string_settings_metadata);

	if (buffer == NULL || buffer_size == 0) {
		return -EINVAL;
	}

	/* Start with empty buffer */
	buffer[0] = '\0';

	/* Add integer settings */
	for (size_t i = 0; i < int_count; i++) {
		const char *name = settings_metadata[i].name;
		size_t name_len = strlen(name);

		/* Check if we have space for this name plus comma/space (or just the name if last) */
		size_t needed = name_len;
		if (i < int_count - 1 || string_count > 0) {
			needed += 2; /* ", " */
		}

		if (pos + needed >= buffer_size) {
			/* Not enough space - truncate */
			return -ENOSPC;
		}

		/* Add comma and space before each item except the first */
		if (i > 0) {
			buffer[pos++] = ',';
			buffer[pos++] = ' ';
		}

		/* Copy the name */
		memcpy(buffer + pos, name, name_len);
		pos += name_len;
	}

	/* Add string settings */
	for (size_t i = 0; i < string_count; i++) {
		const char *name = string_settings_metadata[i].name;
		size_t name_len = strlen(name);

		/* Check if we have space for this name plus comma/space (or just the name if last) */
		size_t needed = name_len;
		if (i < string_count - 1) {
			needed += 2; /* ", " */
		}

		if (pos + needed >= buffer_size) {
			/* Not enough space - truncate */
			return -ENOSPC;
		}

		/* Add comma and space before each item */
		if (int_count > 0 || i > 0) {
			buffer[pos++] = ',';
			buffer[pos++] = ' ';
		}

		/* Copy the name */
		memcpy(buffer + pos, name, name_len);
		pos += name_len;
	}

	buffer[pos] = '\0';
	return 0;
}

/* Validate bondable value - accepts y|Y|n|N */
static int validate_bondable_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Case-insensitive check for valid values */
	if (strcasecmp(value, "y") == 0 || strcasecmp(value, "n") == 0) {
		return 0;
	}

	return -EINVAL;
}

/* Validate UUID value - must be exactly 32 hex characters (128-bit UUID) */
static int validate_uuid_value(const char *value)
{
	if (value == NULL) {
		return -EINVAL;
	}

	size_t len = strlen(value);

	/* UUID must be exactly 32 hex characters */
	if (len != 32) {
		return -EINVAL;
	}

	/* Check that all characters are hex digits */
	for (size_t i = 0; i < len; i++) {
		char c = value[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
		      (c >= 'A' && c <= 'F'))) {
			return -EINVAL;
		}
	}

	return 0;
}

/* Validate vsp_discon value - format: none|n or <controller>.<pin>|hi|lo[,pull=up|down|none] */
static int validate_vsp_discon_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Check if disabled */
	if (strcasecmp(value, "none") == 0 || strcasecmp(value, "n") == 0) {
		return 0;
	}

	/* Must be in format <controller>.<pin>|hi|lo[,pull=up|down|none] */
	/* Find the pipe separator */
	const char *pipe_pos = strchr(value, '|');
	if (pipe_pos == NULL) {
		return -EINVAL;
	}

	/* Extract controller.pin (before pipe) */
	const char *dot_pos = strchr(value, '.');
	if (dot_pos == NULL || dot_pos >= pipe_pos) {
		return -EINVAL;
	}

	/* Extract controller number */
	size_t controller_len = (size_t)(dot_pos - value);
	if (controller_len == 0 || controller_len >= 8) {
		return -EINVAL;
	}
	char controller_str[8];
	memcpy(controller_str, value, controller_len);
	controller_str[controller_len] = '\0';

	/* Extract pin number */
	size_t pin_len = (size_t)(pipe_pos - dot_pos - 1);
	if (pin_len == 0 || pin_len >= 8) {
		return -EINVAL;
	}
	char pin_str[8];
	memcpy(pin_str, dot_pos + 1, pin_len);
	pin_str[pin_len] = '\0';

	/* Validate controller is a number */
	char *endptr;
	unsigned long controller = strtoul(controller_str, &endptr, 10);
	if (*endptr != '\0' || controller > 255) {
		return -EINVAL;
	}

	/* Validate pin is a number */
	unsigned long pin = strtoul(pin_str, &endptr, 10);
	if (*endptr != '\0' || pin > 255) {
		return -EINVAL;
	}

	/* Extract polarity and optional pull parameter (after pipe) */
	const char *polarity_start = pipe_pos + 1;
	if (*polarity_start == '\0') {
		return -EINVAL;
	}

	/* Find comma (if pull parameter is present) */
	const char *comma_pos = strchr(polarity_start, ',');
	const char *polarity_end = comma_pos != NULL ? comma_pos : (polarity_start + strlen(polarity_start));
	
	/* Extract polarity */
	size_t polarity_len = (size_t)(polarity_end - polarity_start);
	if (polarity_len == 0 || polarity_len >= 4) {
		return -EINVAL;
	}
	char polarity_str[4];
	memcpy(polarity_str, polarity_start, polarity_len);
	polarity_str[polarity_len] = '\0';

	/* Validate polarity is hi or lo (case-insensitive) */
	if (strcasecmp(polarity_str, "hi") != 0 && strcasecmp(polarity_str, "lo") != 0) {
		return -EINVAL;
	}

	/* If comma is present, validate pull parameter */
	if (comma_pos != NULL) {
		const char *pull_start = comma_pos + 1;
		if (strncmp(pull_start, "pull=", 5) != 0) {
			return -EINVAL;
		}
		pull_start += 5;
		if (*pull_start == '\0') {
			return -EINVAL;
		}
		
		/* Validate pull is up, down, or none (case-insensitive) */
		if (strcasecmp(pull_start, "up") != 0 &&
		    strcasecmp(pull_start, "down") != 0 &&
		    strcasecmp(pull_start, "none") != 0) {
			return -EINVAL;
		}
	}

	return 0;
}

/* Validate adv_autostart value */
static int validate_adv_autostart_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Check if disabled ("n" or "N") */
	if (strcasecmp(value, "n") == 0) {
		return 0;
	}

	/* Must be in format <adv_type>|<adv_int> */
	const char *pipe_pos = strchr(value, '|');
	if (pipe_pos == NULL) {
		return -EINVAL;
	}

	/* Extract adv_type (before pipe) */
	size_t adv_type_len = pipe_pos - value;
	if (adv_type_len == 0 || adv_type_len >= 32) {
		return -EINVAL;
	}

	char adv_type[32];
	memcpy(adv_type, value, adv_type_len);
	adv_type[adv_type_len] = '\0';

	/* Validate adv_type (case-insensitive) */
	if (strcasecmp(adv_type, "ADV_IND") != 0 &&
	    strcasecmp(adv_type, "ADV_DIRECT_IND") != 0 &&
	    strcasecmp(adv_type, "ADV_SCAN_IND") != 0 &&
	    strcasecmp(adv_type, "ADV_NONCONN_IND") != 0) {
		return -EINVAL;
	}

	/* Extract adv_int (after pipe) */
	const char *adv_int_str = pipe_pos + 1;
	if (*adv_int_str == '\0') {
		return -EINVAL;
	}

	/* Validate adv_int is a positive integer */
	char *endptr;
	unsigned long interval = strtoul(adv_int_str, &endptr, 10);
	if (*endptr != '\0' || interval == 0 || interval > UINT32_MAX) {
		return -EINVAL;
	}

	return 0;
}

/* Validate vsp_mode value - accepts y|Y|n|N */
static int validate_vsp_mode_value(const char *value)
{
	return validate_bondable_value(value);
}

/* Validate vsp_autoconnect value - accepts "n" or "<mac>[,timeout=<sec>][,type=<0|1>]" */
static int validate_vsp_autoconnect_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Check if disabled ("n" or "N") */
	if (strcasecmp(value, "n") == 0) {
		return 0;
	}

	/* Must start with 12-digit hex MAC address */
	if (strlen(value) < 12) {
		return -EINVAL;
	}

	/* Validate MAC address (first 12 characters must be hex) */
	for (int i = 0; i < 12; i++) {
		char c = value[i];
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) {
			return -EINVAL;
		}
	}

	/* If there are more characters, parse optional parameters */
	if (value[12] != '\0') {
		if (value[12] != ',') {
			return -EINVAL;
		}

		const char *param_str = value + 13; /* Skip comma */
		while (*param_str != '\0') {
			/* Skip spaces and commas */
			while (*param_str == ',' || *param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == '\0') {
				break;
			}

			/* Parse timeout= parameter */
			if (strncasecmp(param_str, "timeout=", 8) == 0) {
				param_str += 8;
				char *endptr;
				unsigned long timeout = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || timeout > 655) {
					return -EINVAL;
				}
				/* timeout=0 is allowed for infinite scanning */
				/* *endptr can be '\0', ',', or whitespace - all are valid */
				param_str = endptr;
			}
			/* Parse type= parameter */
			else if (strncasecmp(param_str, "type=", 5) == 0) {
				param_str += 5;
				char *endptr;
				unsigned long type = strtoul(param_str, &endptr, 10);
				if (endptr == param_str ||
				    (type != BT_ADDR_LE_PUBLIC && type != BT_ADDR_LE_RANDOM)) {
					return -EINVAL;
				}
				/* *endptr can be '\0', ',', or whitespace - all are valid */
				param_str = endptr;
			} else {
				return -EINVAL;
			}

			/* Skip to next parameter */
			while (*param_str == ' ' || *param_str == '\t') {
				param_str++;
			}
			if (*param_str == ',') {
				param_str++;
			} else if (*param_str != '\0') {
				return -EINVAL;
			}
		}
	}

	return 0;
}

/* Validate vsp_tx_props value - accepts rd, not, ind (any order, no dupes) */
static int validate_vsp_tx_props_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	bool has_rd = false;
	bool has_not = false;
	bool has_ind = false;

	const char *pos = value;
	while (*pos != '\0') {
		while (*pos == '|' || *pos == ' ') {
			pos++;
		}
		const char *start = pos;
		while (*pos != '\0' && *pos != '|' && *pos != ' ') {
			pos++;
		}
		size_t len = pos - start;
		if (len == 0) {
			continue;
		}

		if (len == 2 && strncasecmp(start, "rd", 2) == 0) {
			if (has_rd) {
				return -EINVAL; /* duplicate */
			}
			has_rd = true;
		} else if (len == 3 && strncasecmp(start, "not", 3) == 0) {
			if (has_not) {
				return -EINVAL; /* duplicate */
			}
			has_not = true;
		} else if (len == 3 && strncasecmp(start, "ind", 3) == 0) {
			if (has_ind) {
				return -EINVAL; /* duplicate */
			}
			has_ind = true;
		} else {
			return -EINVAL; /* unknown token */
		}
	}

	/* At least one must be present */
	/* Require at least notify or indicate; rd is optional */
	if (!has_not && !has_ind) {
		return -EINVAL;
	}

	return 0;
}

/* Validate passkey value - must be "random" or a 6-digit number (000000-999999) */
static int validate_passkey_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Check if random (use random passkeys) */
	if (strcasecmp(value, "random") == 0) {
		return 0;
	}

	/* Must be exactly 6 digits */
	size_t len = strlen(value);
	if (len != 6) {
		return -EINVAL;
	}

	/* Check all characters are digits */
	for (size_t i = 0; i < len; i++) {
		if (value[i] < '0' || value[i] > '9') {
			return -EINVAL;
		}
	}

	/* Valid 6-digit passkey */
	return 0;
}

/* Validate iocap value - checks each pipe-separated token */
static int validate_iocap_value(const char *value)
{
	const char *pos = value;
	const char *token_start;
	size_t token_len;
	bool found_valid = false;

	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Parse pipe-separated values */
	while (*pos != '\0') {
		/* Skip leading spaces */
		while (*pos == ' ' || *pos == '\t') {
			pos++;
		}
		if (*pos == '\0') {
			break;
		}

		token_start = pos;

		/* Find end of token (pipe, space, or end of string) */
		while (*pos != '\0' && *pos != '|' && *pos != ' ' && *pos != '\t') {
			pos++;
		}

		token_len = pos - token_start;
		if (token_len == 0) {
			/* Empty token */
			return -EINVAL;
		}

		/* Check if this token matches any valid value */
		found_valid = false;
		for (size_t i = 0; i < IOCAP_VALID_VALUES_COUNT; i++) {
			if (strncmp(token_start, iocap_valid_values[i], token_len) == 0 &&
			    strlen(iocap_valid_values[i]) == token_len) {
				found_valid = true;
				break;
			}
		}

		if (!found_valid) {
			/* Invalid token found */
			return -EINVAL;
		}

		/* Skip pipe separator if present */
		if (*pos == '|') {
			pos++;
		}
	}

	return 0;
}

/* Validate gpio_conn value - format: none or <controller>.<pin>|hi|lo */
static int validate_gpio_conn_value(const char *value)
{
	if (value == NULL || strlen(value) == 0) {
		return -EINVAL;
	}

	/* Check if disabled */
	if (strcasecmp(value, "none") == 0) {
		return 0;
	}

	/* Must be in format <controller>.<pin>|hi|lo */
	/* Find the pipe separator */
	const char *pipe_pos = strchr(value, '|');
	if (pipe_pos == NULL) {
		return -EINVAL;
	}

	/* Extract controller.pin (before pipe) */
	const char *dot_pos = strchr(value, '.');
	if (dot_pos == NULL || dot_pos >= pipe_pos) {
		return -EINVAL;
	}

	/* Extract controller number */
	size_t controller_len = (size_t)(dot_pos - value);
	if (controller_len == 0 || controller_len >= 8) {
		return -EINVAL;
	}
	char controller_str[8];
	memcpy(controller_str, value, controller_len);
	controller_str[controller_len] = '\0';

	/* Extract pin number */
	size_t pin_len = (size_t)(pipe_pos - dot_pos - 1);
	if (pin_len == 0 || pin_len >= 8) {
		return -EINVAL;
	}
	char pin_str[8];
	memcpy(pin_str, dot_pos + 1, pin_len);
	pin_str[pin_len] = '\0';

	/* Validate controller is a number */
	char *endptr;
	unsigned long controller = strtoul(controller_str, &endptr, 10);
	if (*endptr != '\0' || controller > 255) {
		return -EINVAL;
	}

	/* Validate pin is a number */
	unsigned long pin = strtoul(pin_str, &endptr, 10);
	if (*endptr != '\0' || pin > 255) {
		return -EINVAL;
	}

	/* Extract polarity (after pipe) */
	const char *polarity_str = pipe_pos + 1;
	if (*polarity_str == '\0') {
		return -EINVAL;
	}

	/* Validate polarity is hi or lo (case-insensitive) */
	if (strcasecmp(polarity_str, "hi") != 0 && strcasecmp(polarity_str, "lo") != 0) {
		return -EINVAL;
	}

	return 0;
}

int at_settings_set_string(const char *name, const char *value)
{
	char full_name[64];
	int err;
	const struct string_setting_metadata *meta;

	if (name == NULL || value == NULL) {
		return -EINVAL;
	}

	/* Find string setting metadata */
	meta = find_string_setting_metadata(name);
	if (meta == NULL) {
		return -EINVAL;
	}

	/* Validate length */
	if (strlen(value) >= meta->max_len) {
		return -ERANGE;
	}

	/* Validate value based on setting name */
	if (strcmp(name, "iocap") == 0) {
		err = validate_iocap_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "bondable") == 0) {
		err = validate_bondable_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "passkey") == 0) {
		err = validate_passkey_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "vsp_tx_uuid") == 0 || strcmp(name, "vsp_rx_uuid") == 0 ||
		   strcmp(name, "vsp_svc_uuid") == 0) {
		/* Allow empty string (unset) or valid 32-char hex UUID */
		if (strlen(value) > 0) {
			err = validate_uuid_value(value);
			if (err < 0) {
				return err;
			}
		}
	} else if (strcmp(name, "vsp_wr_mode") == 0) {
		/* Validate vsp_wr_mode: must be "command" or "response" */
		if (strcmp(value, "command") != 0 && strcmp(value, "response") != 0) {
			return -EINVAL;
		}
	} else if (strcmp(name, "vsp_mode") == 0) {
		err = validate_vsp_mode_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "vsp_tx_props") == 0) {
		err = validate_vsp_tx_props_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "vsp_rx_props") == 0) {
		/* Validate vsp_rx_props: must be "wrc", "wrr", or "wrc|wrr" */
		if (strcmp(value, "wrc") != 0 && strcmp(value, "wrr") != 0 &&
		    strcmp(value, "wrc|wrr") != 0) {
			return -EINVAL;
		}
	} else if (strcmp(name, "adv_autostart") == 0) {
		err = validate_adv_autostart_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "vsp_autoconnect") == 0) {
		err = validate_vsp_autoconnect_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "default_phy") == 0) {
		if (value == NULL || strlen(value) == 0 || strlen(value) >= 32) {
			return -EINVAL;
		}
		char buf[32];
		strncpy(buf, value, sizeof(buf) - 1);
		buf[sizeof(buf) - 1] = '\0';
		char *token = strtok(buf, "|");
		bool any = false;
		while (token != NULL) {
			if (strcasecmp(token, "1mphy") != 0 &&
			    strcasecmp(token, "2mphy") != 0 &&
			    strcasecmp(token, "lecoded") != 0) {
				return -EINVAL;
			}
			any = true;
			token = strtok(NULL, "|");
		}
		if (!any) {
			return -EINVAL;
		}
	} else if (strcmp(name, "gattsrd_event") == 0) {
		err = validate_bondable_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "gpio_conn") == 0) {
		err = validate_gpio_conn_value(value);
	} else if (strcmp(name, "gpio_ovfl") == 0) {
		/* gpio_ovfl uses the same validation as gpio_conn */
		err = validate_gpio_conn_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "vsp_discon") == 0) {
		err = validate_vsp_discon_value(value);
		if (err < 0) {
			return err;
		}
	} else if (strcmp(name, "uart_flow") == 0) {
		err = validate_bondable_value(value);
		if (err < 0) {
			return err;
		}
	}

	/* Build full name and save */
	snprintf(full_name, sizeof(full_name), "at/%s", name);
	err = settings_save_one(full_name, value, strlen(value) + 1);

	/* settings_save_one returns:
	 * - negative value on error (e.g., -ENOENT if no backend registered)
	 * - 0 or positive value on success (positive = bytes written)
	 */
	if (err < 0) {
		return err;
	}

	/* Success (0 or positive) */
	return 0;
}

int at_settings_get_string(const char *name, char *value, size_t value_size)
{
	char full_name[64];
	ssize_t len;
	const struct string_setting_metadata *meta;

	if (name == NULL || value == NULL || value_size == 0) {
		return -EINVAL;
	}

	/* Find string setting metadata */
	meta = find_string_setting_metadata(name);
	if (meta == NULL) {
		return -EINVAL;
	}

	/* Build full name and load from storage */
	snprintf(full_name, sizeof(full_name), "at/%s", name);
	len = settings_load_one(full_name, value, value_size - 1);

	if (len <= 0) {
		/* Setting not found (len == 0) or error (len < 0), return default */
		if (strlen(meta->default_value) >= value_size) {
			return -ERANGE;
		}
		strncpy(value, meta->default_value, value_size - 1);
		value[value_size - 1] = '\0';
		return 0;
	}

	/* Ensure null termination */
	/* len is the number of bytes read, which may or may not include null terminator */
	if (len >= (ssize_t)value_size) {
		len = value_size - 1;
	}
	
	/* Strip any trailing null terminators, newlines, or carriage returns that might have been read */
	/* before setting the final null terminator */
	while (len > 0 && (value[len - 1] == '\0' || value[len - 1] == '\n' || value[len - 1] == '\r')) {
		len--;
	}
	
	/* Now set the null terminator at the correct position */
	value[len] = '\0';
	
	return 0;
}

int at_settings_get_string_allowed_values(const char *name, char *buffer, size_t buffer_size)
{
	if (name == NULL || buffer == NULL || buffer_size == 0) {
		return -EINVAL;
	}

	/* Handle bondable allowed values */
	if (strcmp(name, "bondable") == 0) {
		/* Return allowed values for bondable */
		if (buffer_size < 8) { /* "y|Y|n|N" */
			return -ERANGE;
		}
		strncpy(buffer, "y|Y|n|N", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	/* Handle VSP UUID settings - return format description */
	if (strcmp(name, "vsp_svc_uuid") == 0 || strcmp(name, "vsp_tx_uuid") == 0 ||
	    strcmp(name, "vsp_rx_uuid") == 0) {
		/* Return format description */
		if (buffer_size < 32) {
			return -ERANGE;
		}
		strncpy(buffer, "32 hex chars (128-bit UUID)", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "adv_autostart") == 0) {
		/* Return allowed values for adv_autostart */
		if (buffer_size < 64) {
			return -ERANGE;
		}
		strncpy(buffer, "n|N|<adv_type>|<adv_int> (e.g., ADV_IND|250)", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "vsp_wr_mode") == 0) {
		/* Return allowed values */
		if (buffer_size < 20) {
			return -ERANGE;
		}
		strncpy(buffer, "command|response", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "vsp_rx_props") == 0) {
		if (buffer_size < 12) {
			return -ERANGE;
		}
		strncpy(buffer, "wrc|wrr", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "vsp_autoconnect") == 0) {
		if (buffer_size < 80) {
			return -ERANGE;
		}
		strncpy(buffer, "n|N|<mac>[,timeout=<0-655>][,type=<0|1>] (e.g., 001122334455,timeout=30,type=1 or 001122334455,timeout=0)", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "default_phy") == 0) {
		if (buffer_size < 32) {
			return -ERANGE;
		}
		strncpy(buffer, "1mphy|2mphy|lecoded", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "vsp_mode") == 0) {
		if (buffer_size < 8) { /* "y|Y|n|N" */
			return -ERANGE;
		}
		strncpy(buffer, "y|Y|n|N", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	if (strcmp(name, "vsp_tx_props") == 0) {
		if (buffer_size < 16) { /* "rd|not|ind" */
			return -ERANGE;
		}
		strncpy(buffer, "rd|not|ind", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	/* Handle iocap allowed values */
	if (strcmp(name, "iocap") == 0) {
		size_t pos = 0;
		for (size_t i = 0; i < IOCAP_VALID_VALUES_COUNT; i++) {
			size_t val_len = strlen(iocap_valid_values[i]);
			size_t needed = val_len;
			if (i < IOCAP_VALID_VALUES_COUNT - 1) {
				needed += 1; /* "|" separator */
			}

			if (pos + needed >= buffer_size) {
				return -ENOSPC;
			}

			if (i > 0) {
				buffer[pos++] = '|';
			}

			memcpy(buffer + pos, iocap_valid_values[i], val_len);
			pos += val_len;
		}
		buffer[pos] = '\0';
		return 0;
	}

	/* Handle gpio_conn and gpio_ovfl allowed values */
	if (strcmp(name, "gpio_conn") == 0 || strcmp(name, "gpio_ovfl") == 0) {
		/* Return format description */
		if (buffer_size < 32) {
			return -ERANGE;
		}
		strncpy(buffer, "none|<controller>.<pin>|hi|lo", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	/* Handle vsp_discon allowed values */
	if (strcmp(name, "vsp_discon") == 0) {
		/* Return format description */
		if (buffer_size < 48) {
			return -ERANGE;
		}
		strncpy(buffer, "none|n|<controller>.<pin>|hi|lo[,pull=up|down|none]", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	/* Handle uart_flow allowed values */
	if (strcmp(name, "uart_flow") == 0) {
		if (buffer_size < 8) { /* "y|Y|n|N" */
			return -ERANGE;
		}
		strncpy(buffer, "y|Y|n|N", buffer_size - 1);
		buffer[buffer_size - 1] = '\0';
		return 0;
	}

	/* Unknown string setting */
	return -EINVAL;
}

