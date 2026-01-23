/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * BLE implementation module
 *
 * This module implements the core BLE functionality including:
 * - BLE scanning and device discovery
 * - Connection management (central and peripheral roles)
 * - GATT client operations (discovery, read, write, subscribe)
 * - GATT server operations (dynamic services/characteristics)
 * - Virtual Serial Port (VSP) mode for transparent UART-over-BLE
 * - Pairing, bonding, and security management
 * - PHY and MTU negotiation
 * - Data Length Extension (DLE) support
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

#include "at_ble.h"
#include "at_uart.h"
#include "at_settings.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zephyr/settings/settings.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/bluetooth/hci_vs.h>
#include <zephyr/net_buf.h>
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
/* Forward declaration for data length extension function */
int bt_le_set_data_len(struct bt_conn *conn, uint16_t tx_max_len, uint16_t tx_max_time);
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
#include <zephyr/sys/util.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/kernel.h>

#define AT_BLE_SCAN_TIMEOUT_MS_PER_SEC 1000

/* Static UUID constants for GATT attribute types (must persist for lifetime of program) */
/* These are needed because BT_UUID_GATT_* macros create compound literals (temporary stack objects) */
/* which become invalid after the function returns, causing hangs when BLE stack accesses them later */
static const struct bt_uuid_16 gatt_primary_uuid = BT_UUID_INIT_16(BT_UUID_GATT_PRIMARY_VAL);
static const struct bt_uuid_16 gatt_chrc_uuid = BT_UUID_INIT_16(BT_UUID_GATT_CHRC_VAL);
static const struct bt_uuid_16 gatt_ccc_uuid = BT_UUID_INIT_16(BT_UUID_GATT_CCC_VAL);

/* GATT cache limits - configurable via Kconfig */
#define AT_BLE_MAX_GATT_SERVICES CONFIG_ZAPHOD_MAX_GATT_SERVICES
#define AT_BLE_MAX_GATT_CHARACTERISTICS CONFIG_ZAPHOD_MAX_GATT_CHARACTERISTICS
#define AT_BLE_MAX_GATT_DESCRIPTORS CONFIG_ZAPHOD_MAX_GATT_DESCRIPTORS
#define AT_BLE_MAX_SUBSCRIPTIONS CONFIG_ZAPHOD_MAX_GATT_SUBSCRIPTIONS

#define AT_BLE_MAX_NOTIFY_LEN 512
#define AT_BLE_NOTIFY_QUEUE_LEN 4

#define AT_BLE_INVALID_HANDLE 0xFFFF

enum at_ble_uuid_type {
	AT_BLE_UUID_TYPE_NONE = 0,
	AT_BLE_UUID_TYPE_16 = 16,
	AT_BLE_UUID_TYPE_128 = 128,
};

struct at_ble_uuid {
	enum at_ble_uuid_type type;
	union {
		uint16_t u16;
		uint8_t u128[16];
	};
};

struct at_ble_gatt_service {
	uint16_t start_handle;
	uint16_t end_handle;
	struct at_ble_uuid uuid;
};

struct at_ble_gatt_char {
	uint16_t decl_handle;
	uint16_t value_handle;
	uint8_t properties;
	uint16_t service_index;
	struct at_ble_uuid uuid;
};

struct at_ble_gatt_desc {
	uint16_t handle;
	uint16_t service_index;
	uint16_t char_index;
	struct at_ble_uuid uuid;
};

/* GATT Server composition structures (before registration) */
struct gatt_server_char {
	struct gatt_server_char *next;  /* Linked list of characteristics */
	uint16_t char_index;            /* Index within service (0-based) */
	uint8_t properties;              /* Characteristic properties (BT_GATT_CHRC_*) */
	uint16_t value_len;              /* Value length */
	uint8_t *value_data;             /* Value storage (dynamically allocated) */
	struct at_ble_uuid uuid;        /* Characteristic UUID */
	uint8_t perm_flags;              /* Permission flags (BT_GATT_PERM_*) */
	struct gatt_server_desc *descriptors; /* Linked list of descriptors */
	uint16_t desc_count;            /* Number of descriptors */
};

struct gatt_server_desc {
	struct gatt_server_desc *next;  /* Linked list of descriptors */
	uint16_t desc_index;            /* Index within characteristic (0-based) */
	uint16_t value_len;             /* Value length */
	uint8_t *value_data;            /* Value storage (dynamically allocated) */
	struct at_ble_uuid uuid;        /* Descriptor UUID */
};

struct gatt_server_service {
	struct gatt_server_service *next; /* Linked list of services */
	uint16_t svc_index;              /* Global service index (0-based) */
	struct at_ble_uuid uuid;         /* Service UUID */
	struct gatt_server_char *characteristics; /* Linked list of characteristics */
	uint16_t char_count;             /* Number of characteristics */
	bool registered;                 /* Is this service registered? */
	struct bt_gatt_service *bt_service; /* Zephyr service structure (after registration) */
	/* UUID storage for registration (dynamically allocated) */
	union {
		struct bt_uuid_16 *uuid_16;
		struct bt_uuid_128 *uuid_128;
	} bt_uuid_storage;
	struct gatt_server_uuid_storage *char_uuid_storage; /* UUID storage for chars/descs */
};

struct at_gatt_subscription {
	bool in_use;
	uint16_t svc_idx;
	uint16_t char_idx;
	enum at_gatt_subscribe_type type;
	bool fmt_ascii;
	uint16_t value_handle;
	uint16_t ccc_handle;
	struct bt_gatt_subscribe_params params;
};

enum at_ble_gatt_stage {
	AT_BLE_GATT_STAGE_IDLE = 0,
	AT_BLE_GATT_STAGE_SERVICES,
	AT_BLE_GATT_STAGE_CHARACTERISTICS,
	AT_BLE_GATT_STAGE_DESCRIPTORS,
};

static bool scanning_active = false;
static struct k_work_delayable scan_timeout_work;
static struct bt_le_scan_param scan_param = {
	.type = BT_LE_SCAN_TYPE_ACTIVE,
	.options = 0, /* No duplicate filtering - show all advertisements */
	.interval = BT_GAP_SCAN_FAST_INTERVAL,
	.window = BT_GAP_SCAN_FAST_WINDOW,
};

/* Scan PHY setting */
static uint8_t scan_phy = BT_GAP_LE_PHY_1M; /* Default: 1M PHY */

/* Scan filters */
static int8_t rssi_filter_threshold = INT8_MIN; /* No filter by default */
static bool mac_filter_enabled = false;
static bt_addr_t mac_filter_addr; /* MAC address to filter (if enabled) */
static bool name_filter_enabled = false;
static char name_filter[32]; /* Device name to filter (if enabled) */
static bool show_duplicates = true; /* Default: show duplicates (yes) */
static enum at_ble_output_format current_format = AT_BLE_OUTPUT_FORMAT_COMPACT;

/* GATT Server composition (before registration) */
static struct gatt_server_service *gatt_server_services = NULL;
static uint16_t gatt_server_svc_count = 0;
static struct k_work_delayable vsp_adv_restart_work;
static uint8_t vsp_adv_restart_attempts = 0;
static struct k_work_delayable adv_autostart_restart_work;

/* Work queue item for processing scan results */
#define AT_BLE_MAX_ADV_DATA_LEN 255

struct scan_result_data {
	bt_addr_le_t addr;
	int8_t rssi;
	int8_t tx_power;
	uint8_t adv_type;
	uint8_t adv_props;
	uint8_t primary_phy;
	uint8_t secondary_phy;
	uint8_t sid;
	uint16_t interval;
	uint8_t data[AT_BLE_MAX_ADV_DATA_LEN];
	uint8_t data_len;
};

static struct k_work scan_result_work;
static struct scan_result_data scan_result;

/* GATT read result work queue item */
struct gatt_read_result_data {
	uint8_t slot_id;
	uint8_t err;
	bool is_complete;
	uint8_t data[512];
	uint16_t data_len;
	bool fmt_ascii; /* true for ASCII format, false for hex format */
};

static struct k_work gatt_read_result_work;
static struct gatt_read_result_data gatt_read_result;

/* GATT write result work queue item */
struct gatt_write_result_data {
	uint8_t slot_id;
	uint8_t err;
};

static struct k_work gatt_write_result_work;
static struct gatt_write_result_data gatt_write_result;

struct gatt_notify_msg {
	uint8_t slot_id;
	uint16_t svc_idx;
	uint16_t char_idx;
	enum at_gatt_subscribe_type type;
	bool fmt_ascii;
	bool removed;
	uint16_t data_len;
	uint8_t data[AT_BLE_MAX_NOTIFY_LEN];
};

K_MSGQ_DEFINE(gatt_notify_msgq, sizeof(struct gatt_notify_msg), AT_BLE_NOTIFY_QUEUE_LEN, 4);
static struct k_work gatt_notify_work;

/* GATT server write event work queue item */
struct gatt_server_write_msg {
	uint8_t slot_id;
	uint16_t svc_idx;
	uint16_t char_idx;
	uint16_t desc_idx;
	bool has_desc;
	bool is_write_without_response; /* true for write command, false for write request */
	struct at_ble_uuid uuid;
	uint16_t data_len;
	uint8_t data[512]; /* Max data size */
};

K_MSGQ_DEFINE(gatt_server_write_msgq, sizeof(struct gatt_server_write_msg), 4, 4);
static struct k_work gatt_server_write_work;

/* VSP peripheral RX write message (BLE -> UART) */
struct vsp_periph_rx_write_msg {
	uint16_t data_len;
	uint8_t data[512]; /* Max data size - matches GATT write max */
};

K_MSGQ_DEFINE(vsp_periph_rx_write_msgq, sizeof(struct vsp_periph_rx_write_msg), 4, 4);
static struct k_work vsp_periph_rx_write_work;

/* GATT server read event work queue item */
struct gatt_server_read_msg {
	uint8_t slot_id;
	uint16_t svc_idx;
	uint16_t char_idx;
	uint16_t desc_idx;
	bool has_desc;
	uint16_t data_len;
	uint8_t data[512]; /* Max data size */
};

K_MSGQ_DEFINE(gatt_server_read_msgq, sizeof(struct gatt_server_read_msg), 4, 4);
static struct k_work gatt_server_read_work;

/* Cached gattsrd_event setting value (to avoid calling at_settings_get_string in callbacks) */
static bool gattsrd_event_enabled = false;

/* GATT server subscription notification event work queue item */
struct gatt_server_sub_msg {
	uint8_t slot_id;
	uint16_t svc_idx;
	uint16_t char_idx;
	bool subscribed; /* true for subscribe, false for unsubscribe */
	uint8_t type; /* 0 = disabled, 1 = notifications, 2 = indications */
};

K_MSGQ_DEFINE(gatt_server_sub_msgq, sizeof(struct gatt_server_sub_msg), 8, 4);
static struct k_work gatt_server_sub_work;

/* Bond list data structure for work queue */
struct bond_list_data {
	uint8_t count;
	char bonds[16][32]; /* Up to 16 bonds, each with "mac=<addr>,type=<n>" format */
};

static struct k_work bond_list_work;

/* VSP auto-GATT query delayed work */
static struct k_work_delayable vsp_gatt_query_work;
static uint8_t vsp_gatt_query_slot_id;

/* VSP auto-DLE request delayed work */
static struct k_work_delayable vsp_dle_request_work;
static uint8_t vsp_dle_request_slot_id;

/* VSP service and characteristic check work */
static struct k_work vsp_svc_check_work;
static uint8_t vsp_svc_check_slot_id;

/* VSP UART → RX characteristic forwarding work */
static struct k_work_delayable vsp_uart_forward_work;

/* VSP peripheral (self-hosted service) context */
#define VSP_PERIPH_MAX_LEN 512
struct vsp_peripheral_ctx {
	bool setting_enabled;           /* vsp_mode=y */
	bool registered;                /* service registered with Zephyr */
	bool active;                    /* UART↔BLE bridge active (subscription present) */
	bool tx_read_supported;
	bool tx_notify_supported;
	bool tx_indicate_supported;
	bool tx_notify_enabled;
	bool tx_indicate_enabled;
	bool indication_in_flight;
	bool notification_in_flight;     /* Track if notification is being sent (for notify_cb) */
	struct bt_conn *conn;           /* connection owning the subscription */
	struct bt_gatt_indicate_params ind_params;
	struct bt_gatt_notify_params notify_params;  /* Params for notify_cb */
	uint8_t ind_buf[VSP_PERIPH_MAX_LEN];
	struct gatt_server_service *svc;
	struct gatt_server_char *tx_ch;
	struct gatt_server_char *rx_ch;
	struct at_ble_uuid svc_uuid_parsed;
	struct at_ble_uuid tx_uuid_parsed;
	struct at_ble_uuid rx_uuid_parsed;
	const struct bt_gatt_attr *tx_attr; /* value attribute for TX characteristic */
	struct bt_gatt_attr *attrs;
	size_t attr_count;
	struct bt_gatt_service *bt_svc;
	struct bt_gatt_ccc_managed_user_data *ccc_data;
	struct bt_uuid_128 *svc_uuid_storage;
	struct bt_uuid_128 *tx_uuid_storage;
	struct bt_uuid_128 *rx_uuid_storage;
	struct bt_gatt_chrc *tx_chrc_storage;
	struct bt_gatt_chrc *rx_chrc_storage;
	uint8_t pending_buf[512];
	size_t pending_len;
	size_t pending_offset;
	struct k_work_delayable uart_work;
};

static struct vsp_peripheral_ctx vsp_periph;

/* VSP autoconnect state */
struct vsp_autoconnect_state {
	bool active;              /* Is autoconnect active? */
	uint8_t target_mac[6];   /* Target MAC address */
	uint8_t addr_type;        /* Address type (BT_ADDR_LE_PUBLIC or BT_ADDR_LE_RANDOM) */
	uint32_t timeout_sec;     /* Timeout in seconds */
	struct k_work_delayable timeout_work;  /* Timeout handler */
	bool scanning;            /* Are we currently scanning? */
};

static struct vsp_autoconnect_state vsp_autoconnect = {
	.active = false,
	.scanning = false,
	.addr_type = BT_ADDR_LE_RANDOM,
	.timeout_sec = 30,
};

/* Work item to defer autoconnect scan start until after initialization */
static struct k_work_delayable vsp_autoconnect_start_work;

/* GPIO connection indicator configuration */
/* Declare all possible GPIO controllers at compile time */
#if DT_NODE_EXISTS(DT_NODELABEL(gpio0))
static const struct device *gpio_controllers[10] = {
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
static const struct device *gpio_controllers[10] = {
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
static const struct device *gpio_controllers[10] = {
	[0] = NULL, [1] = NULL, [2] = NULL, [3] = NULL, [4] = NULL,
	[5] = NULL, [6] = NULL, [7] = NULL, [8] = NULL, [9] = NULL,
};
#endif

struct gpio_conn_config {
	bool enabled;
	const struct device *gpio_dev;
	uint8_t pin;
	bool active_high; /* true for hi, false for lo */
};

static struct gpio_conn_config gpio_conn_cfg = {
	.enabled = false,
	.gpio_dev = NULL,
	.pin = 0,
	.active_high = true,
};

struct gpio_ovfl_config {
	bool enabled;
	const struct device *gpio_dev;
	uint8_t pin;
	bool active_high; /* true for hi, false for lo */
};

static struct gpio_ovfl_config gpio_ovfl_cfg = {
	.enabled = false,
	.gpio_dev = NULL,
	.pin = 0,
	.active_high = true,
};

static struct k_work_delayable gpio_ovfl_trigger_work;
static struct k_work_delayable gpio_ovfl_reset_work;

struct vsp_discon_gpio_config {
	bool enabled;
	const struct device *gpio_dev;
	uint8_t controller;
	uint8_t pin;
	bool trigger_high; /* true for hi, false for lo */
	uint32_t pull_flags; /* GPIO_PULL_UP, GPIO_PULL_DOWN, or 0 for none */
	struct gpio_callback callback;
	struct k_work work;
	bool autoconnect_was_disabled; /* Track if autoconnect was disabled by GPIO */
};

static struct vsp_discon_gpio_config vsp_discon_cfg = {
	.enabled = false,
	.gpio_dev = NULL,
	.controller = 0,
	.pin = 0,
	.trigger_high = true,
	.pull_flags = 0,
	.autoconnect_was_disabled = false,
};

/* Count of active connections (for GPIO indicator) */
static uint8_t active_connection_count = 0;

static struct bond_list_data bond_list_result;

/* Advertisement data storage */
#define AT_BLE_MAX_ADV_ELEMENTS 10
#define AT_BLE_MAX_ADV_ELEMENT_DATA_LEN 253  /* Max for extended advertising (255 - 1 length - 1 type) */

struct adv_element {
	uint8_t type;
	uint8_t data_len;
	uint8_t data[AT_BLE_MAX_ADV_ELEMENT_DATA_LEN];
};

static struct adv_element adv_data[AT_BLE_MAX_ADV_ELEMENTS];
static size_t adv_data_count = 0;

static struct adv_element scan_data[AT_BLE_MAX_ADV_ELEMENTS];
static size_t scan_data_count = 0;

/* Last advertising parameters for restart */
static char last_adv_type[16] = "";
static uint32_t last_adv_interval_ms = 0;
static uint8_t last_adv_phy = BT_GAP_LE_PHY_1M;

/* Extended advertising handle (used for coded PHY) */
static struct bt_le_ext_adv *ext_adv = NULL;
#if defined(CONFIG_BT_EXT_ADV) && defined(CONFIG_BT_CTLR_ADV_EXT)
static char last_eadv_type[16] = "";
static uint32_t last_eadv_interval_ms = 0;
static uint8_t last_eadv_phy = BT_GAP_LE_PHY_1M;
#endif

/* Extract device name from advertisement data */
static const char *extract_device_name(const struct bt_data *ad, size_t ad_len)
{
	for (size_t i = 0; i < ad_len; i++) {
		if (ad[i].type == BT_DATA_NAME_COMPLETE || ad[i].type == BT_DATA_NAME_SHORTENED) {
			/* Ensure null termination */
			static char name_buf[32];
			size_t name_len = ad[i].data_len < (sizeof(name_buf) - 1) ?
					  ad[i].data_len : (sizeof(name_buf) - 1);
			memcpy(name_buf, ad[i].data, name_len);
			name_buf[name_len] = '\0';
			return name_buf;
		}
	}
	return NULL;
}

/* Format MAC address from bt_addr_le_t */
static void format_mac_address(char *buf, size_t buf_len, const bt_addr_le_t *addr,
			       uint8_t *type_val)
{
	const uint8_t *b = addr->a.val;

	snprintf(buf, buf_len, "%02X%02X%02X%02X%02X%02X", b[5], b[4], b[3], b[2], b[1],
		 b[0]);

	if (type_val != NULL) {
		*type_val = addr->type;
	}
}

/* Format complete advertisement data */
static void format_complete_ad_data(char *buf, size_t buf_len, const struct bt_data *ad,
				    size_t ad_len)
{
	size_t pos = 0;

	for (size_t i = 0; i < ad_len && pos < (buf_len - 1); i++) {
		if (pos > 0 && pos < (buf_len - 1)) {
			buf[pos++] = ' ';
		}
		pos += snprintf(buf + pos, buf_len - pos, "[%02X:", ad[i].type);
		for (size_t j = 0; j < ad[i].data_len && pos < (buf_len - 4); j++) {
			pos += snprintf(buf + pos, buf_len - pos, "%02X", ad[i].data[j]);
		}
		if (pos < (buf_len - 1)) {
			buf[pos++] = ']';
		}
	}
	buf[pos] = '\0';
}

/* Callback for scan timeout */
/* VSP auto-GATT query handler - called after connection delay */
static void vsp_gatt_query_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Trigger GATT query for the VSP connection */
	at_ble_gattquery(vsp_gatt_query_slot_id);
}

/* VSP auto-DLE request handler - called after connection delay */
static void vsp_dle_request_handler(struct k_work *work)
{
	ARG_UNUSED(work);

#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
	/* Request DLE for the VSP connection */
	at_ble_req_dle(vsp_dle_request_slot_id);
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
}

static void scan_timeout_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (scanning_active) {
		/* at_ble_scan_stop() will send SCAN_STOPPED message */
		at_ble_scan_stop();
	}
}

/* Manually parse advertisement data (LTV format) */
static void parse_adv_data(const uint8_t *data, size_t data_len, struct bt_data *ad, size_t *ad_len)
{
	size_t pos = 0;
	size_t count = 0;

	*ad_len = 0;

	while (pos < data_len && count < 10) {
		uint8_t len = data[pos];

		if (len == 0 || (pos + len) >= data_len) {
			break;
		}

		if (len < 1) {
			break;
		}

		ad[count].type = data[pos + 1];
		ad[count].data_len = len - 1;
		ad[count].data = (len > 1) ? (uint8_t *)&data[pos + 2] : NULL;

		pos += len + 1;
		count++;
	}

	*ad_len = count;
}

static const char *phy_to_str(uint8_t phy)
{
	switch (phy) {
	case BT_GAP_LE_PHY_1M:
		return "1MPHY";
	case BT_GAP_LE_PHY_2M:
		return "2MPHY";
	case BT_GAP_LE_PHY_CODED:
		return "CODED";
	default:
		return "Unknown";
	}
}

/* Format GATT characteristic properties as human-readable string */
static void format_gatt_props(uint8_t props, char *buf, size_t buf_len)
{
	size_t pos = 0;
	bool first = true;

	buf[0] = '\0';

	if (props & BT_GATT_CHRC_BROADCAST) {
		pos += snprintf(buf + pos, buf_len - pos, "%sbc", first ? "" : "|");
		first = false;
	}
	if (props & BT_GATT_CHRC_READ) {
		pos += snprintf(buf + pos, buf_len - pos, "%srd", first ? "" : "|");
		first = false;
	}
	if (props & BT_GATT_CHRC_WRITE) {
		pos += snprintf(buf + pos, buf_len - pos, "%swrc", first ? "" : "|");
		first = false;
	}
	if (props & BT_GATT_CHRC_WRITE_WITHOUT_RESP) {
		pos += snprintf(buf + pos, buf_len - pos, "%swrr", first ? "" : "|");
		first = false;
	}
	if (props & BT_GATT_CHRC_NOTIFY) {
		pos += snprintf(buf + pos, buf_len - pos, "%snot", first ? "" : "|");
		first = false;
	}
	if (props & BT_GATT_CHRC_INDICATE) {
		pos += snprintf(buf + pos, buf_len - pos, "%sind", first ? "" : "|");
		first = false;
	}
	/* BT_GATT_CHRC_AUTH is deprecated - authentication is now handled via permissions */
	/* Removed check for BT_GATT_CHRC_AUTH to eliminate deprecation warning */
	if (props & BT_GATT_CHRC_EXT_PROP) {
		pos += snprintf(buf + pos, buf_len - pos, "%sext", first ? "" : "|");
		first = false;
	}
}

void at_ble_apply_passkey_setting(void)
{
#if defined(CONFIG_BT_FIXED_PASSKEY)
	char passkey_str[16]; /* Enough for "random" or 6-digit number */
	int ret = at_settings_get_string("passkey", passkey_str, sizeof(passkey_str));
	
	if (ret >= 0) {
		/* Check if passkey is "random" (use random passkeys) */
		if (strcasecmp(passkey_str, "random") == 0) {
			/* For "random", don't set a fixed passkey - stack will use random passkeys */
			/* Note: With CONFIG_BT_FIXED_PASSKEY enabled, if bt_passkey_set() is not called,
			 * the stack behavior depends on the Zephyr version. Some versions may require
			 * bt_passkey_set() to be called. If random passkeys are needed, consider
			 * disabling CONFIG_BT_FIXED_PASSKEY at compile time. */
			return;
		}
		
		/* Parse 6-digit passkey */
		if (strlen(passkey_str) == 6) {
			char *endptr;
			unsigned long passkey_val = strtoul(passkey_str, &endptr, 10);
			
			if (endptr == passkey_str + 6 && passkey_val <= 999999) {
				/* Valid 6-digit passkey - set it */
				/* Note: bt_passkey_set() is deprecated in some Zephyr versions,
				 * but it's still the standard way to set a fixed passkey */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
				int err = bt_passkey_set((unsigned int)passkey_val);
#pragma GCC diagnostic pop
				if (err != 0) {
					/* Error setting passkey - silently ignore (user can check via AT I passkey) */
					(void)err;
				}
			}
		}
	}
#else
	/* CONFIG_BT_FIXED_PASSKEY not enabled - fixed passkey not supported */
#endif
}

/* Process scan result in work queue context (more stack available) */
static void process_scan_result_work(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Use static buffers to reduce stack usage */
	static char mac_str[18];
	static char ad_data_str[256];
	static char output[512];
	static struct bt_data ad[10];
	const char *device_name = NULL;
	size_t ad_len = 0;
	bool is_scan_response = (scan_result.adv_type == BT_GAP_ADV_TYPE_SCAN_RSP);

	/* Manually parse advertisement data */
	parse_adv_data(scan_result.data, scan_result.data_len, ad, &ad_len);

	/* Extract device name */
	device_name = extract_device_name(ad, ad_len);

	/* Apply name filter if set (substring match, case-insensitive) */
	if (name_filter_enabled) {
		if (device_name == NULL) {
			return; /* Filter out this advertisement */
		}
		/* Case-insensitive substring search */
		bool found = false;
		size_t device_len = strlen(device_name);
		size_t filter_len = strlen(name_filter);
		
		if (filter_len <= device_len) {
			/* Check if filter is a substring of device name (case-insensitive) */
			for (size_t i = 0; i <= device_len - filter_len; i++) {
				bool match = true;
				for (size_t j = 0; j < filter_len; j++) {
					if (tolower((unsigned char)device_name[i + j]) !=
					    tolower((unsigned char)name_filter[j])) {
						match = false;
						break;
					}
				}
				if (match) {
					found = true;
					break;
				}
			}
		}
		
		if (!found) {
			return; /* Filter out this advertisement */
		}
	}

	/* Format MAC address + type */
	uint8_t mac_type = BT_ADDR_LE_PUBLIC;

	format_mac_address(mac_str, sizeof(mac_str), &scan_result.addr, &mac_type);

	/* Format advertisement data */
	format_complete_ad_data(ad_data_str, sizeof(ad_data_str), ad, ad_len);

		/* Output advertisement information */
	int pos = 0;

	if (is_scan_response) {
		pos += snprintf(output + pos, sizeof(output) - pos, "SCN: MAC=%s TYPE=%u RSSI=%d",
				mac_str, mac_type, scan_result.rssi);
	} else {
		pos += snprintf(output + pos, sizeof(output) - pos, "ADV: MAC=%s TYPE=%u RSSI=%d",
				mac_str, mac_type, scan_result.rssi);
	}

	if (scan_result.tx_power != BT_GAP_TX_POWER_INVALID) {
		pos += snprintf(output + pos, sizeof(output) - pos, " TX=%d",
				scan_result.tx_power);
	}

	pos += snprintf(output + pos, sizeof(output) - pos,
	      " LEN=%u", scan_result.data_len);

	if (device_name != NULL) {
		pos += snprintf(output + pos, sizeof(output) - pos, " NAME=\"%s\"", device_name);
	}

	if (ad_len > 0) {
		pos += snprintf(output + pos, sizeof(output) - pos, " DATA=%s", ad_data_str);
	}

	if (current_format == AT_BLE_OUTPUT_FORMAT_FULL) {
		uint8_t data_status = BT_HCI_LE_ADV_EVT_TYPE_DATA_STATUS(scan_result.adv_props);
		const char *primary_phy_str = phy_to_str(scan_result.primary_phy);
		const char *secondary_phy_str = (scan_result.adv_props & BT_GAP_ADV_PROP_EXT_ADV) ?
			phy_to_str(scan_result.secondary_phy) : "-";

		pos += snprintf(output + pos, sizeof(output) - pos,
		      " PHY=%s/%s DS=%u C:%u S:%u D:%u SR:%u E:%u INT=%u SID=%u",
		      primary_phy_str, secondary_phy_str,
		      data_status,
		      (scan_result.adv_props & BT_GAP_ADV_PROP_CONNECTABLE) != 0,
		      (scan_result.adv_props & BT_GAP_ADV_PROP_SCANNABLE) != 0,
		      (scan_result.adv_props & BT_GAP_ADV_PROP_DIRECTED) != 0,
		      (scan_result.adv_props & BT_GAP_ADV_PROP_SCAN_RESPONSE) != 0,
		      (scan_result.adv_props & BT_GAP_ADV_PROP_EXT_ADV) != 0,
		      scan_result.interval, scan_result.sid);
	}

	at_uart_send_line(output);
}

/* Forward declaration */
static bool at_ble_is_vsp_discon_gpio_active(void);

/* BLE scan callback - defer processing to work queue (rich metadata) */
static void scan_recv_cb(const struct bt_le_scan_recv_info *info,
			 struct net_buf_simple *buf)
{
	/* Apply RSSI filter if set */
	if (info->rssi < rssi_filter_threshold) {
		return;
	}

	/* Apply MAC address filter if set */
	if (mac_filter_enabled) {
		if (memcmp(info->addr->a.val, mac_filter_addr.val, 6) != 0) {
			return;
		}
	}

	/* Check for VSP autoconnect match */
	if (vsp_autoconnect.active && vsp_autoconnect.scanning) {
		/* Check if MAC and address type match */
		if (memcmp(info->addr->a.val, vsp_autoconnect.target_mac, 6) == 0 &&
		    info->addr->type == vsp_autoconnect.addr_type) {
			/* Match found! Check if VSP disconnect GPIO is active - if so, inhibit connection */
			if (at_ble_is_vsp_discon_gpio_active()) {
				/* GPIO is at active level - don't connect, but continue scanning */
				/* Don't send VSP_AUTOCONNECT_FOUND event since we're not connecting */
				return; /* Don't process as normal scan result */
			}

			/* Match found! Stop scanning and connect */
			vsp_autoconnect.scanning = false;
			k_work_cancel_delayable(&vsp_autoconnect.timeout_work);
			at_ble_scan_stop();

			/* Connect using VSP connection function (auto-requests MTU, enters VSP mode) */
			at_ble_connect_vsp(vsp_autoconnect.target_mac, BT_GAP_LE_PHY_1M, vsp_autoconnect.addr_type);

			/* Clear autoconnect state (connection callback will handle VSP setup) */
			vsp_autoconnect.active = false;
			memset(vsp_autoconnect.target_mac, 0, sizeof(vsp_autoconnect.target_mac));

			/* Send event */
			at_uart_send_line("VSP_AUTOCONNECT_FOUND");
			return; /* Don't process as normal scan result */
		} else {
			/* Autoconnect is active but this is not the target - suppress scan output */
			return; /* Skip processing this scan result */
		}
	}

	/* Copy metadata */
	scan_result.addr = *info->addr;
	scan_result.rssi = info->rssi;
	scan_result.tx_power = info->tx_power;
	scan_result.adv_type = info->adv_type;
	scan_result.adv_props = info->adv_props;
	scan_result.primary_phy = info->primary_phy;
	scan_result.secondary_phy = info->secondary_phy;
	scan_result.sid = info->sid;
	scan_result.interval = info->interval;

	/* Copy advertisement data */
	scan_result.data_len = buf->len < sizeof(scan_result.data) ? buf->len :
								     sizeof(scan_result.data);
	memcpy(scan_result.data, buf->data, scan_result.data_len);

	/* Submit work to process in work queue context (more stack) */
	k_work_submit(&scan_result_work);
}

static struct bt_le_scan_cb at_scan_callbacks = {
	.recv = scan_recv_cb,
};

/* Forward declarations */
static void process_gatt_read_result_work(struct k_work *work);
static void process_gatt_write_result_work(struct k_work *work);
static void process_gatt_notify_work(struct k_work *work);
static void process_gatt_server_write_work(struct k_work *work);
static void process_gatt_server_read_work(struct k_work *work);
static void process_gatt_server_sub_work(struct k_work *work);
static void process_bond_list_work(struct k_work *work);
static void gatt_server_cleanup_ccc_for_conn(struct bt_conn *conn);
static void gatt_find_char_indices(struct gatt_server_char *ch, uint16_t *svc_idx, uint16_t *char_idx);
static void gatt_find_desc_indices(struct gatt_server_desc *desc, uint16_t *svc_idx, uint16_t *char_idx, uint16_t *desc_idx);
static void vsp_svc_check_handler(struct k_work *work);
static void vsp_periph_uart_forward_handler(struct k_work *work);
static void vsp_periph_rx_write_handler(struct k_work *work);
static void vsp_periph_clear_active_connection(void);
static void vsp_periph_disable(void);
static int vsp_periph_build_and_register(void);
static int vsp_periph_parse_tx_props(const char *props_str, bool *out_read,
				     bool *out_notify, bool *out_indicate);
static ssize_t gatt_char_read_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				 void *buf, uint16_t len, uint16_t offset);
static void vsp_adv_restart_handler(struct k_work *work);
static void adv_autostart_restart_handler(struct k_work *work);
static void gatt_server_free_ccc_structures(struct bt_gatt_attr *attrs, size_t attr_count);
static void gatt_server_free_service(struct gatt_server_service *svc);
static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err);
static void auth_cancel(struct bt_conn *conn);
static void pairing_confirm(struct bt_conn *conn);
static void passkey_display(struct bt_conn *conn, unsigned int passkey);
static void passkey_entry(struct bt_conn *conn);
static void passkey_confirm(struct bt_conn *conn, unsigned int passkey);
static void oob_data_request(struct bt_conn *conn, struct bt_conn_oob_info *info);
static void pairing_complete(struct bt_conn *conn, bool bonded);
static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason);
static struct conn_slot *conn_slot_find_by_conn(struct bt_conn *conn);
static struct conn_slot *conn_slot_find_active(uint8_t slot_id);
static struct conn_slot *conn_slot_find_vsp_active(void);
static struct at_ble_gatt_char *gatt_find_char(struct conn_slot *slot, uint16_t svc_idx,
						uint16_t char_idx, uint16_t *global_index);
static int at_ble_uuid_parse_hex(const char *hex_str, struct at_ble_uuid *uuid);
static bool at_ble_uuid_equal(const struct at_ble_uuid *uuid1, const struct at_ble_uuid *uuid2);
static void vsp_uart_forward_handler(struct k_work *work);
#if defined(CONFIG_BT_USER_PHY_UPDATE)
static void le_phy_updated(struct bt_conn *conn, struct bt_conn_le_phy_info *info);
#endif /* CONFIG_BT_USER_PHY_UPDATE */
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
static void le_data_len_updated(struct bt_conn *conn, struct bt_conn_le_data_len_info *info);
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */

/* Authentication callbacks structure - built dynamically based on iocap setting */
static struct bt_conn_auth_cb auth_cb;

/* Pairing information callbacks structure */
static struct bt_conn_auth_info_cb auth_info_callbacks = {
	.pairing_complete = pairing_complete,
	.pairing_failed = pairing_failed,
};

/* Helper function to check if iocap setting contains a specific method */
static bool iocap_has_method(const char *iocap_str, const char *method)
{
	if (iocap_str == NULL || method == NULL) {
		return false;
	}

	/* Check if method is in the pipe-separated list */
	const char *pos = iocap_str;
	size_t method_len = strlen(method);

	while (*pos != '\0') {
		/* Skip leading spaces */
		while (*pos == ' ' || *pos == '\t') {
			pos++;
		}
		if (*pos == '\0') {
			break;
		}

		/* Check if this token matches the method */
		if (strncmp(pos, method, method_len) == 0) {
			/* Check if it's a complete match (followed by pipe, space, or end) */
			char next = pos[method_len];
			if (next == '\0' || next == '|' || next == ' ' || next == '\t') {
				return true;
			}
		}

		/* Skip to next token */
		while (*pos != '\0' && *pos != '|' && *pos != ' ' && *pos != '\t') {
			pos++;
		}
		if (*pos == '|') {
			pos++;
		}
	}

	return false;
}

#if defined(CONFIG_BT_USER_PHY_UPDATE)
void at_ble_apply_default_phy_setting(void)
{
	char phy_str[32];
	int ret = at_settings_get_string("default_phy", phy_str, sizeof(phy_str));
	if (ret < 0) {
		return;
	}

	uint8_t mask = 0;
	char buf[32];
	strncpy(buf, phy_str, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';
	char *token = strtok(buf, "|");
	while (token != NULL) {
		if (strcasecmp(token, "1mphy") == 0) {
			mask |= BT_GAP_LE_PHY_1M;
		} else if (strcasecmp(token, "2mphy") == 0) {
			mask |= BT_GAP_LE_PHY_2M;
		} else if (strcasecmp(token, "lecoded") == 0) {
			mask |= BT_GAP_LE_PHY_CODED;
		}
		token = strtok(NULL, "|");
	}

	if (mask == 0) {
		return;
	}

	bt_conn_le_set_default_phy(mask, mask);
}
#endif /* CONFIG_BT_USER_PHY_UPDATE */

/* Nordic vendor-specific handle types for TX power control */
/* These are always defined so the code compiles, but only used when CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL is enabled */
#define BT_HCI_VS_LL_HANDLE_TYPE_ADV  0x00  /* Advertising */
#define BT_HCI_VS_LL_HANDLE_TYPE_SCAN 0x01  /* Scanning */
#define BT_HCI_VS_LL_HANDLE_TYPE_CONN 0x02  /* Connection */

/* Nordic vendor-specific HCI command opcodes and structures for TX power control */
/* These are defined in zephyr/bluetooth/hci_vs.h - no need to redefine them */

#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
/* Set TX power for a specific operation (internal helper)
 * For Nordic controllers using BT_HCI_OP_VS_WRITE_TX_POWER_LEVEL
 * If actual_tx_power_out is not NULL, returns the actual TX power set by the controller
 */
static int at_ble_set_tx_power_internal(int8_t tx_power, uint8_t handle_type, uint16_t handle, int8_t *actual_tx_power_out)
{
	struct bt_hci_cp_vs_write_tx_power_level *cp;
	struct bt_hci_rp_vs_write_tx_power_level *rp;
	struct net_buf *buf, *rsp = NULL;
	int err;

	buf = bt_hci_cmd_alloc(K_FOREVER);
	if (!buf) {
		return -ENOMEM;
	}

	cp = net_buf_add(buf, sizeof(*cp));
	/* Note: Zephyr's structure has handle_type first, then handle */
	cp->handle_type = handle_type;
	cp->handle = sys_cpu_to_le16(handle);
	cp->tx_power_level = tx_power;

	err = bt_hci_cmd_send_sync(BT_HCI_OP_VS_WRITE_TX_POWER_LEVEL, buf, &rsp);
	if (err) {
		if (rsp) {
			net_buf_unref(rsp);
		}
		return err;
	}

	rp = (void *)rsp->data;
	if (actual_tx_power_out != NULL) {
		*actual_tx_power_out = rp->selected_tx_power;
	}
	net_buf_unref(rsp);
	return 0;
}

/* Get TX power for a specific operation (internal helper)
 * For Nordic controllers using BT_HCI_OP_VS_READ_TX_POWER_LEVEL
 * Returns the actual TX power in dBm, or error code on failure
 */
static int at_ble_get_tx_power_internal(uint8_t handle_type, uint16_t handle, int8_t *tx_power_out)
{
	struct bt_hci_cp_vs_read_tx_power_level *cp;
	struct bt_hci_rp_vs_read_tx_power_level *rp;
	struct net_buf *buf, *rsp = NULL;
	int err;

	if (tx_power_out == NULL) {
		return -EINVAL;
	}

	buf = bt_hci_cmd_alloc(K_FOREVER);
	if (!buf) {
		return -ENOMEM;
	}

	cp = net_buf_add(buf, sizeof(*cp));
	/* Note: Zephyr's structure has handle_type first, then handle */
	cp->handle_type = handle_type;
	cp->handle = sys_cpu_to_le16(handle);

	err = bt_hci_cmd_send_sync(BT_HCI_OP_VS_READ_TX_POWER_LEVEL, buf, &rsp);
	if (err) {
		if (rsp) {
			net_buf_unref(rsp);
		}
		return err;
	}

	rp = (void *)rsp->data;
	/* Check HCI response status */
	if (rp->status != 0) {
		net_buf_unref(rsp);
		return -EIO;
	}
	/* Return the actual TX power level from the controller */
	*tx_power_out = rp->tx_power_level;
	net_buf_unref(rsp);
	return 0;
}
#endif /* CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL */

#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
/* Get current TX power setting
 * Returns the TX power for advertising (which is the same for all operations)
 * Returns error code on failure
 */
int at_ble_get_tx_power(int8_t *tx_power_out)
{
	return at_ble_get_tx_power_internal(BT_HCI_VS_LL_HANDLE_TYPE_ADV, 0, tx_power_out);
}
#endif /* CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL */

/* Apply TX power setting from NVS
 * Sets the same TX power for advertising, scanning, and connections
 * Returns the actual TX power set by the controller (may differ from requested)
 * Returns error code on failure
 */
int at_ble_apply_tx_power_setting(int8_t *actual_tx_power_out)
{
#if !defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
	/* Dynamic TX power control only supported for Nordic controllers */
	ARG_UNUSED(actual_tx_power_out);
	return -ENOTSUP;
#else
	int32_t tx_power;
	int err;

	err = at_settings_get("tx_power", &tx_power);
	if (err != 0) {
		/* Use default if not set */
		tx_power = 0; /* AT_SETTINGS_DEFAULT_TX_POWER */
	}

	/* Apply for advertising (handle 0 for default advertising set) */
	err = at_ble_set_tx_power_internal((int8_t)tx_power, BT_HCI_VS_LL_HANDLE_TYPE_ADV, 0, actual_tx_power_out);
	if (err != 0) {
		return err;
	}
	
	/* Apply for scanning (handle 0 for default scan) - continue even if this fails */
	(void)at_ble_set_tx_power_internal((int8_t)tx_power, BT_HCI_VS_LL_HANDLE_TYPE_SCAN, 0, NULL);
	
	/* Apply for connections (handle 0 means default for future connections) - continue even if this fails */
	(void)at_ble_set_tx_power_internal((int8_t)tx_power, BT_HCI_VS_LL_HANDLE_TYPE_CONN, 0, NULL);
	
	return 0;
#endif
}

/* Build auth_cb structure based on iocap setting */
static void build_auth_cb_from_iocap(struct bt_conn_auth_cb *cb, const char *iocap_str)
{
	/* Initialize all callbacks to NULL */
	memset(cb, 0, sizeof(*cb));

	/* Always set cancel (required if any other callback is set) */
	cb->cancel = auth_cancel;

	/* If no iocap setting or empty, default to justworks */
	if (iocap_str == NULL || strlen(iocap_str) == 0) {
		cb->pairing_confirm = pairing_confirm;
		return;
	}

	/* Check which methods are enabled and set corresponding callbacks */
	if (iocap_has_method(iocap_str, "justworks")) {
		cb->pairing_confirm = pairing_confirm;
	}

	if (iocap_has_method(iocap_str, "passkey_entry")) {
		cb->passkey_entry = passkey_entry;
	}

	if (iocap_has_method(iocap_str, "passkey_display")) {
		cb->passkey_display = passkey_display;
	}

	if (iocap_has_method(iocap_str, "passkey_compare")) {
		cb->passkey_confirm = passkey_confirm;
	}

	if (iocap_has_method(iocap_str, "out-of-band")) {
		cb->oob_data_request = oob_data_request;
	}

	/* If no callbacks were set, default to justworks */
	if (cb->pairing_confirm == NULL && cb->passkey_entry == NULL &&
	    cb->passkey_display == NULL && cb->passkey_confirm == NULL &&
	    cb->oob_data_request == NULL) {
		cb->pairing_confirm = pairing_confirm;
	}
}

/* Register auth callbacks based on current iocap setting */
static void register_auth_callbacks(void)
{
	char iocap_str[128];
	int ret = at_settings_get_string("iocap", iocap_str, sizeof(iocap_str));

	/* Build auth_cb based on iocap setting */
	build_auth_cb_from_iocap(&auth_cb, (ret >= 0) ? iocap_str : NULL);

	/* Register the callbacks */
	bt_conn_auth_cb_register(&auth_cb);
}

/* Re-register auth callbacks (public API for when iocap setting changes) */
void at_ble_reregister_auth_callbacks(void)
{
	/* Unregister current callbacks by passing NULL */
	bt_conn_auth_cb_register(NULL);
	/* Re-register with new callbacks based on updated iocap setting */
	register_auth_callbacks();
}

/* Apply bondable setting from ATS configuration */
void at_ble_apply_bondable_setting(void)
{
	char bondable_str[8];
	int ret = at_settings_get_string("bondable", bondable_str, sizeof(bondable_str));
	bool bondable = false; /* Default: disabled */

	if (ret >= 0) {
		/* Parse bondable value (case-insensitive) */
		if (strcasecmp(bondable_str, "n") == 0) {
			bondable = false;
		} else if (strcasecmp(bondable_str, "y") == 0) {
			bondable = true;
		}
		/* Default is false if value is invalid or not found */
	}

	bt_set_bondable(bondable);
}

/* Apply gattsrd_event setting from ATS configuration */
void at_ble_apply_gattsrd_event_setting(void)
{
	char gattsrd_event_str[2];
	int ret = at_settings_get_string("gattsrd_event", gattsrd_event_str, sizeof(gattsrd_event_str));
	
	/* Default: disabled */
	gattsrd_event_enabled = false;
	
	if (ret >= 0) {
		/* Parse gattsrd_event value (case-insensitive) */
		if (gattsrd_event_str[0] == 'y' || gattsrd_event_str[0] == 'Y') {
			gattsrd_event_enabled = true;
		}
	}
}

/* Apply VSP peripheral settings (vsp_mode, vsp_tx_props) */
void at_ble_apply_vsp_periph_setting(void)
{
	int err = vsp_periph_build_and_register();
	if (err != 0) {
		/* On error, disable to avoid partial state */
		vsp_periph_disable();
	}
}

/* Update GPIO connection indicator state */
static void update_gpio_conn_indicator(void)
{
	if (!gpio_conn_cfg.enabled || gpio_conn_cfg.gpio_dev == NULL) {
		return;
	}

	/* Determine desired state: active if any connections, inactive otherwise */
	bool any_connected = (active_connection_count > 0);
	bool desired_state = gpio_conn_cfg.active_high ? any_connected : !any_connected;

	/* Set GPIO pin */
	gpio_pin_set(gpio_conn_cfg.gpio_dev, gpio_conn_cfg.pin, desired_state ? 1 : 0);
}

/* Apply gpio_conn setting from ATS configuration */
void at_ble_apply_gpio_conn_setting(void)
{
	char gpio_conn_str[16];
	int ret = at_settings_get_string("gpio_conn", gpio_conn_str, sizeof(gpio_conn_str));

	/* Disable previous configuration if any */
	if (gpio_conn_cfg.enabled && gpio_conn_cfg.gpio_dev != NULL) {
		/* Set pin to inactive state before disabling */
		bool inactive_state = gpio_conn_cfg.active_high ? 0 : 1;
		gpio_pin_set(gpio_conn_cfg.gpio_dev, gpio_conn_cfg.pin, inactive_state);
		gpio_conn_cfg.enabled = false;
		gpio_conn_cfg.gpio_dev = NULL;
	}

	/* Default: disabled */
	if (ret < 0) {
		return;
	}

	/* Check if disabled */
	if (strcasecmp(gpio_conn_str, "none") == 0) {
		return;
	}

	/* Parse format: <controller>.<pin>|hi|lo */
	const char *dot_pos = strchr(gpio_conn_str, '.');
	const char *pipe_pos = strchr(gpio_conn_str, '|');
	if (dot_pos == NULL || pipe_pos == NULL || dot_pos >= pipe_pos) {
		printk("Invalid gpio_conn format\n");
		return;
	}

	/* Extract controller number */
	size_t controller_len = (size_t)(dot_pos - gpio_conn_str);
	if (controller_len == 0 || controller_len >= 8) {
		printk("Invalid gpio_conn controller\n");
		return;
	}
	char controller_str[8];
	memcpy(controller_str, gpio_conn_str, controller_len);
	controller_str[controller_len] = '\0';

	char *endptr;
	unsigned long controller_num = strtoul(controller_str, &endptr, 10);
	if (*endptr != '\0' || controller_num >= ARRAY_SIZE(gpio_controllers)) {
		printk("Invalid gpio_conn controller number\n");
		return;
	}

	/* Extract pin number */
	size_t pin_len = (size_t)(pipe_pos - dot_pos - 1);
	if (pin_len == 0 || pin_len >= 8) {
		printk("Invalid gpio_conn pin\n");
		return;
	}
	char pin_str[8];
	memcpy(pin_str, dot_pos + 1, pin_len);
	pin_str[pin_len] = '\0';

	unsigned long pin_num = strtoul(pin_str, &endptr, 10);
	if (*endptr != '\0' || pin_num > 255) {
		printk("Invalid gpio_conn pin number\n");
		return;
	}

	/* Extract polarity */
	const char *polarity_str = pipe_pos + 1;
	bool active_high = false;
	if (strcasecmp(polarity_str, "hi") == 0) {
		active_high = true;
	} else if (strcasecmp(polarity_str, "lo") == 0) {
		active_high = false;
	} else {
		printk("Invalid gpio_conn polarity (must be hi or lo)\n");
		return;
	}

	/* Get GPIO controller device */
	const struct device *gpio_dev = gpio_controllers[controller_num];
	if (gpio_dev == NULL || !device_is_ready(gpio_dev)) {
		printk("GPIO controller %lu not available\n", controller_num);
		return;
	}

	/* Configure GPIO pin as output */
	int err = gpio_pin_configure(gpio_dev, (uint8_t)pin_num, GPIO_OUTPUT_INACTIVE);
	if (err != 0) {
		printk("Failed to configure GPIO %lu.%lu (err %d)\n", controller_num, pin_num, err);
		return;
	}

	/* Store configuration */
	gpio_conn_cfg.enabled = true;
	gpio_conn_cfg.gpio_dev = gpio_dev;
	gpio_conn_cfg.pin = (uint8_t)pin_num;
	gpio_conn_cfg.active_high = active_high;

	/* Update GPIO state based on current connection count */
	update_gpio_conn_indicator();
}

/* Turn off GPIO overflow indicator (called after delay) */
static void gpio_ovfl_reset_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!gpio_ovfl_cfg.enabled || gpio_ovfl_cfg.gpio_dev == NULL) {
		return;
	}

	/* Set GPIO to inactive state */
	bool inactive_state = gpio_ovfl_cfg.active_high ? 0 : 1;
	gpio_pin_set(gpio_ovfl_cfg.gpio_dev, gpio_ovfl_cfg.pin, inactive_state);
}

/* Trigger GPIO overflow indicator (called from work queue) */
static void gpio_ovfl_trigger_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!gpio_ovfl_cfg.enabled || gpio_ovfl_cfg.gpio_dev == NULL) {
		return;
	}

	/* Set GPIO to active state */
	bool active_state = gpio_ovfl_cfg.active_high ? 1 : 0;
	gpio_pin_set(gpio_ovfl_cfg.gpio_dev, gpio_ovfl_cfg.pin, active_state);

	/* Cancel any pending reset work and schedule a new one (resettable delay) */
	/* This ensures the LED stays on for at least 1 second, and longer if overflows continue */
	k_work_cancel_delayable(&gpio_ovfl_reset_work);
	k_work_schedule(&gpio_ovfl_reset_work, K_SECONDS(1));
}

/* Apply gpio_ovfl setting from ATS configuration */
void at_ble_apply_gpio_ovfl_setting(void)
{
	char gpio_ovfl_str[16];
	int ret = at_settings_get_string("gpio_ovfl", gpio_ovfl_str, sizeof(gpio_ovfl_str));

	/* Disable previous configuration if any */
	if (gpio_ovfl_cfg.enabled && gpio_ovfl_cfg.gpio_dev != NULL) {
		/* Cancel any pending work */
		k_work_cancel_delayable(&gpio_ovfl_trigger_work);
		k_work_cancel_delayable(&gpio_ovfl_reset_work);
		/* Set pin to inactive state before disabling */
		bool inactive_state = gpio_ovfl_cfg.active_high ? 0 : 1;
		gpio_pin_set(gpio_ovfl_cfg.gpio_dev, gpio_ovfl_cfg.pin, inactive_state);
		gpio_ovfl_cfg.enabled = false;
		gpio_ovfl_cfg.gpio_dev = NULL;
	}

	/* Default: disabled */
	if (ret < 0) {
		return;
	}

	/* Check if disabled */
	if (strcasecmp(gpio_ovfl_str, "none") == 0) {
		return;
	}

	/* Parse format: <controller>.<pin>|hi|lo */
	const char *dot_pos = strchr(gpio_ovfl_str, '.');
	const char *pipe_pos = strchr(gpio_ovfl_str, '|');
	if (dot_pos == NULL || pipe_pos == NULL || dot_pos >= pipe_pos) {
		printk("Invalid gpio_ovfl format\n");
		return;
	}

	/* Extract controller number */
	size_t controller_len = (size_t)(dot_pos - gpio_ovfl_str);
	if (controller_len == 0 || controller_len >= 8) {
		printk("Invalid gpio_ovfl controller\n");
		return;
	}
	char controller_str[8];
	memcpy(controller_str, gpio_ovfl_str, controller_len);
	controller_str[controller_len] = '\0';

	char *endptr;
	unsigned long controller_num = strtoul(controller_str, &endptr, 10);
	if (*endptr != '\0' || controller_num >= ARRAY_SIZE(gpio_controllers)) {
		printk("Invalid gpio_ovfl controller number\n");
		return;
	}

	/* Extract pin number */
	size_t pin_len = (size_t)(pipe_pos - dot_pos - 1);
	if (pin_len == 0 || pin_len >= 8) {
		printk("Invalid gpio_ovfl pin\n");
		return;
	}
	char pin_str[8];
	memcpy(pin_str, dot_pos + 1, pin_len);
	pin_str[pin_len] = '\0';

	unsigned long pin_num = strtoul(pin_str, &endptr, 10);
	if (*endptr != '\0' || pin_num > 255) {
		printk("Invalid gpio_ovfl pin number\n");
		return;
	}

	/* Extract polarity */
	const char *polarity_str = pipe_pos + 1;
	bool active_high = false;
	if (strcasecmp(polarity_str, "hi") == 0) {
		active_high = true;
	} else if (strcasecmp(polarity_str, "lo") == 0) {
		active_high = false;
	} else {
		printk("Invalid gpio_ovfl polarity (must be hi or lo)\n");
		return;
	}

	/* Get GPIO controller device */
	const struct device *gpio_dev = gpio_controllers[controller_num];
	if (gpio_dev == NULL || !device_is_ready(gpio_dev)) {
		printk("GPIO controller %lu not available\n", controller_num);
		return;
	}

	/* Configure GPIO pin as output, initially inactive */
	int err = gpio_pin_configure(gpio_dev, (uint8_t)pin_num, GPIO_OUTPUT_INACTIVE);
	if (err != 0) {
		printk("Failed to configure GPIO %lu.%lu (err %d)\n", controller_num, pin_num, err);
		return;
	}

	/* Set initial inactive state */
	bool initial_state = active_high ? 0 : 1;
	gpio_pin_set(gpio_dev, (uint8_t)pin_num, initial_state);

	/* Store configuration */
	gpio_ovfl_cfg.enabled = true;
	gpio_ovfl_cfg.gpio_dev = gpio_dev;
	gpio_ovfl_cfg.pin = (uint8_t)pin_num;
	gpio_ovfl_cfg.active_high = active_high;
}

/* VSP disconnect GPIO work handler */
static void vsp_discon_gpio_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Check current GPIO state to determine which edge occurred */
	bool gpio_active = at_ble_is_vsp_discon_gpio_active();

	if (gpio_active) {
		/* Active edge: GPIO went to active level */
		/* Disconnect VSP if active */
		if (at_ble_is_vsp_mode_active()) {
			at_ble_disconnect_vsp();
		}

		/* Disable autoconnect if it's enabled */
		if (at_ble_is_vsp_autoconnect_enabled()) {
			/* Stop scanning if active */
			if (vsp_autoconnect.scanning && scanning_active) {
				at_ble_scan_stop();
			}
			/* Disable autoconnect but remember it was enabled */
			vsp_autoconnect.active = false;
			vsp_autoconnect.scanning = false;
			vsp_discon_cfg.autoconnect_was_disabled = true;
		}
	} else {
		/* Inactive edge: GPIO went to inactive level */
		/* Re-enable autoconnect if it was disabled by GPIO */
		if (vsp_discon_cfg.autoconnect_was_disabled) {
			vsp_discon_cfg.autoconnect_was_disabled = false;
			/* Re-apply autoconnect setting to restart it */
			at_ble_apply_vsp_autoconnect();
		}
	}
}

/* Check if VSP disconnect GPIO is at its active level */
static bool at_ble_is_vsp_discon_gpio_active(void)
{
	/* If GPIO is not configured, it's not active */
	if (!vsp_discon_cfg.enabled || vsp_discon_cfg.gpio_dev == NULL) {
		return false;
	}

	/* Read GPIO pin value */
	int val = gpio_pin_get(vsp_discon_cfg.gpio_dev, vsp_discon_cfg.pin);
	if (val < 0) {
		/* Error reading GPIO - assume not active */
		return false;
	}

	/* Check if GPIO is at its active level */
	bool pin_high = (val != 0);
	return (pin_high == vsp_discon_cfg.trigger_high);
}

/* VSP disconnect GPIO interrupt callback */
static void vsp_discon_gpio_callback(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(pins);

	/* Submit work to handle in work queue context */
	/* The work handler will check GPIO state to determine active/inactive edge */
	k_work_submit(&vsp_discon_cfg.work);
}

/* Apply vsp_discon setting from ATS configuration */
void at_ble_apply_vsp_discon_setting(void)
{
	char vsp_discon_str[32];
	int ret = at_settings_get_string("vsp_discon", vsp_discon_str, sizeof(vsp_discon_str));

	/* Disable previous configuration if any */
	if (vsp_discon_cfg.enabled && vsp_discon_cfg.gpio_dev != NULL) {
		/* Cancel any pending work */
		k_work_cancel(&vsp_discon_cfg.work);
		/* Disable interrupt */
		gpio_pin_interrupt_configure(vsp_discon_cfg.gpio_dev, vsp_discon_cfg.pin, GPIO_INT_DISABLE);
		gpio_remove_callback(vsp_discon_cfg.gpio_dev, &vsp_discon_cfg.callback);
		vsp_discon_cfg.enabled = false;
		vsp_discon_cfg.gpio_dev = NULL;
		vsp_discon_cfg.autoconnect_was_disabled = false;
	}

	/* Default: disabled */
	if (ret < 0) {
		return;
	}

	/* Check if disabled */
	if (strcasecmp(vsp_discon_str, "none") == 0 || strcasecmp(vsp_discon_str, "n") == 0) {
		return;
	}

	/* Parse format: <controller>.<pin>|hi|lo[,pull=up|down|none] */
	const char *dot_pos = strchr(vsp_discon_str, '.');
	const char *pipe_pos = strchr(vsp_discon_str, '|');
	if (dot_pos == NULL || pipe_pos == NULL || dot_pos >= pipe_pos) {
		printk("Invalid vsp_discon format\n");
		return;
	}

	/* Extract controller number */
	size_t controller_len = (size_t)(dot_pos - vsp_discon_str);
	if (controller_len == 0 || controller_len >= 8) {
		printk("Invalid vsp_discon controller\n");
		return;
	}
	char controller_str[8];
	memcpy(controller_str, vsp_discon_str, controller_len);
	controller_str[controller_len] = '\0';

	char *endptr;
	unsigned long controller_num = strtoul(controller_str, &endptr, 10);
	if (*endptr != '\0' || controller_num >= ARRAY_SIZE(gpio_controllers)) {
		printk("Invalid vsp_discon controller number\n");
		return;
	}

	/* Extract pin number */
	size_t pin_len = (size_t)(pipe_pos - dot_pos - 1);
	if (pin_len == 0 || pin_len >= 8) {
		printk("Invalid vsp_discon pin\n");
		return;
	}
	char pin_str[8];
	memcpy(pin_str, dot_pos + 1, pin_len);
	pin_str[pin_len] = '\0';

	unsigned long pin_num = strtoul(pin_str, &endptr, 10);
	if (*endptr != '\0' || pin_num > 255) {
		printk("Invalid vsp_discon pin number\n");
		return;
	}

	/* Extract polarity and optional pull parameter */
	const char *polarity_start = pipe_pos + 1;
	const char *comma_pos = strchr(polarity_start, ',');
	const char *polarity_end = comma_pos != NULL ? comma_pos : (polarity_start + strlen(polarity_start));
	
	size_t polarity_len = (size_t)(polarity_end - polarity_start);
	if (polarity_len == 0 || polarity_len >= 4) {
		printk("Invalid vsp_discon polarity\n");
		return;
	}
	char polarity_str[4];
	memcpy(polarity_str, polarity_start, polarity_len);
	polarity_str[polarity_len] = '\0';

	bool trigger_high = false;
	if (strcasecmp(polarity_str, "hi") == 0) {
		trigger_high = true;
	} else if (strcasecmp(polarity_str, "lo") == 0) {
		trigger_high = false;
	} else {
		printk("Invalid vsp_discon polarity (must be hi or lo)\n");
		return;
	}

	/* Parse optional pull parameter (default: none) */
	uint32_t pull_flags = 0;
	if (comma_pos != NULL) {
		const char *pull_start = comma_pos + 1;
		if (strncmp(pull_start, "pull=", 5) == 0) {
			pull_start += 5;
			if (strcasecmp(pull_start, "up") == 0) {
				pull_flags = GPIO_PULL_UP;
			} else if (strcasecmp(pull_start, "down") == 0) {
				pull_flags = GPIO_PULL_DOWN;
			} else if (strcasecmp(pull_start, "none") == 0) {
				pull_flags = 0;
			} else {
				printk("Invalid vsp_discon pull parameter (must be up, down, or none)\n");
				return;
			}
		}
	}

	/* Get GPIO controller device */
	const struct device *gpio_dev = gpio_controllers[controller_num];
	if (gpio_dev == NULL || !device_is_ready(gpio_dev)) {
		printk("GPIO controller %lu not available\n", controller_num);
		return;
	}

	/* Configure GPIO pin as input with pull resistor */
	uint32_t pin_flags = GPIO_INPUT | pull_flags;
	int err = gpio_pin_configure(gpio_dev, (uint8_t)pin_num, pin_flags);
	if (err != 0) {
		printk("Failed to configure GPIO %lu.%lu (err %d)\n", controller_num, pin_num, err);
		return;
	}

	/* Initialize work item */
	k_work_init(&vsp_discon_cfg.work, vsp_discon_gpio_work_handler);

	/* Initialize callback */
	gpio_init_callback(&vsp_discon_cfg.callback, vsp_discon_gpio_callback, BIT(pin_num));
	err = gpio_add_callback(gpio_dev, &vsp_discon_cfg.callback);
	if (err != 0) {
		printk("Failed to add GPIO callback (err %d)\n", err);
		return;
	}

	/* Configure interrupt for both edge detection */
	/* This allows us to detect both active (disconnect/disable) and inactive (re-enable) transitions */
	uint32_t int_flags = GPIO_INT_EDGE_BOTH;
	err = gpio_pin_interrupt_configure(gpio_dev, (uint8_t)pin_num, int_flags);
	if (err != 0) {
		gpio_remove_callback(gpio_dev, &vsp_discon_cfg.callback);
		printk("Failed to configure GPIO interrupt (err %d)\n", err);
		return;
	}

	/* Store configuration */
	vsp_discon_cfg.enabled = true;
	vsp_discon_cfg.gpio_dev = gpio_dev;
	vsp_discon_cfg.controller = (uint8_t)controller_num;
	vsp_discon_cfg.pin = (uint8_t)pin_num;
	vsp_discon_cfg.trigger_high = trigger_high;
	vsp_discon_cfg.pull_flags = pull_flags;
	vsp_discon_cfg.autoconnect_was_disabled = false;

	/* Check initial GPIO state and handle if already active */
	/* This handles the case where GPIO is already at active level on startup */
	if (at_ble_is_vsp_discon_gpio_active()) {
		/* GPIO is already active - disable autoconnect if enabled */
		if (at_ble_is_vsp_autoconnect_enabled()) {
			if (vsp_autoconnect.scanning && scanning_active) {
				at_ble_scan_stop();
			}
			vsp_autoconnect.active = false;
			vsp_autoconnect.scanning = false;
			vsp_discon_cfg.autoconnect_was_disabled = true;
		}
	}
}

/* Trigger GPIO overflow indicator (called from UART ISR via work queue) */
void at_ble_trigger_gpio_ovfl(void)
{
	if (gpio_ovfl_cfg.enabled) {
		k_work_schedule(&gpio_ovfl_trigger_work, K_NO_WAIT);
	}
}

/* Parse adv_autostart setting value */
static int parse_adv_autostart(const char *value, char *adv_type_str, size_t adv_type_str_size, uint32_t *interval_ms)
{
	if (value == NULL || adv_type_str == NULL || interval_ms == NULL) {
		return -EINVAL;
	}

	/* Check if disabled */
	if (strcasecmp(value, "n") == 0) {
		return -ENODATA; /* Special return code to indicate disabled */
	}

	/* Must be in format <adv_type>|<adv_int> */
	const char *pipe_pos = strchr(value, '|');
	if (pipe_pos == NULL) {
		return -EINVAL;
	}

	/* Extract adv_type (before pipe) */
	size_t adv_type_len = pipe_pos - value;
	if (adv_type_len == 0 || adv_type_len >= adv_type_str_size) {
		return -EINVAL;
	}

	memcpy(adv_type_str, value, adv_type_len);
	adv_type_str[adv_type_len] = '\0';

	/* Convert to uppercase for consistency */
	for (size_t i = 0; i < adv_type_len; i++) {
		adv_type_str[i] = (char)toupper((unsigned char)adv_type_str[i]);
	}

	/* Validate adv_type (case-insensitive check, but we've already converted to uppercase) */
	if (strcmp(adv_type_str, "ADV_IND") != 0 &&
	    strcmp(adv_type_str, "ADV_DIRECT_IND") != 0 &&
	    strcmp(adv_type_str, "ADV_SCAN_IND") != 0 &&
	    strcmp(adv_type_str, "ADV_NONCONN_IND") != 0) {
		return -EINVAL;
	}

	/* Extract adv_int (after pipe) */
	const char *adv_int_str = pipe_pos + 1;
	if (*adv_int_str == '\0') {
		return -EINVAL;
	}

	/* Parse adv_int as positive integer */
	char *endptr;
	unsigned long interval = strtoul(adv_int_str, &endptr, 10);
	if (*endptr != '\0' || interval == 0 || interval > UINT32_MAX) {
		return -EINVAL;
	}

	*interval_ms = (uint32_t)interval;
	return 0;
}

/* Parse vsp_autoconnect setting value */
static int parse_vsp_autoconnect(const char *value, uint8_t *mac_out, uint8_t *addr_type_out, uint32_t *timeout_sec_out)
{
	if (value == NULL || mac_out == NULL || addr_type_out == NULL || timeout_sec_out == NULL) {
		return -EINVAL;
	}

	/* Check if disabled */
	if (strcasecmp(value, "n") == 0) {
		return -ENODATA; /* Special return code to indicate disabled */
	}

	/* Must start with 12-digit hex MAC address */
	if (strlen(value) < 12) {
		return -EINVAL;
	}

	/* Parse MAC address (first 12 characters) */
	for (int i = 0; i < 6; i++) {
		char hex_str[3] = {value[i * 2], value[i * 2 + 1], '\0'};
		char *endptr;
		unsigned long byte_val = strtoul(hex_str, &endptr, 16);
		if (*endptr != '\0' || byte_val > 255) {
			return -EINVAL;
		}
		mac_out[5 - i] = (uint8_t)byte_val; /* Reverse byte order for BLE */
	}

	/* Default values */
	*addr_type_out = BT_ADDR_LE_RANDOM; /* Default: random address */
	*timeout_sec_out = 30; /* Default: 30 seconds */

	/* Parse optional parameters if present */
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
				if (endptr == param_str || (*endptr != '\0' && *endptr != ',' && !isspace((unsigned char)*endptr))) {
					return -EINVAL;
				}
				if (timeout > 655) {
					return -EINVAL;
				}
				/* timeout=0 is allowed for infinite scanning */
				*timeout_sec_out = (uint32_t)timeout;
				param_str = endptr;
			}
			/* Parse type= parameter */
			else if (strncasecmp(param_str, "type=", 5) == 0) {
				param_str += 5;
				char *endptr;
				unsigned long type = strtoul(param_str, &endptr, 10);
				if (endptr == param_str || (*endptr != '\0' && *endptr != ',' && !isspace((unsigned char)*endptr))) {
					return -EINVAL;
				}
				if (type != BT_ADDR_LE_PUBLIC && type != BT_ADDR_LE_RANDOM) {
					return -EINVAL;
				}
				*addr_type_out = (uint8_t)type;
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

/* Apply adv_autostart setting from ATS configuration */
static void at_ble_apply_adv_autostart(void)
{
	char adv_autostart_str[32]; /* Max length for adv_autostart setting */
	int ret = at_settings_get_string("adv_autostart", adv_autostart_str, sizeof(adv_autostart_str));

	if (ret < 0) {
		/* Setting not found or error - skip autostart */
		return;
	}

	/* Parse the value */
	char adv_type_str[32];
	uint32_t interval_ms;
	ret = parse_adv_autostart(adv_autostart_str, adv_type_str, sizeof(adv_type_str), &interval_ms);

	if (ret == -ENODATA) {
		/* Disabled - do nothing */
		return;
	}

	if (ret < 0) {
		/* Invalid format - log and skip */
		printk("Invalid adv_autostart format, skipping autostart\n");
		return;
	}

	/* Stop any existing advertising first (in case it's in a stopping state) */
	at_ble_adv_stop(); /* Ignore errors - advertising might already be stopped */

	/* Load saved advertisement data */
	ret = at_ble_adv_load(false, true); /* Load both adv and scan */
	if (ret < 0) {
		/* Failed to load - log and skip autostart */
		printk("Failed to load saved advertisement data for autostart (%d)\n", ret);
		return;
	}

	/* Start advertising */
	ret = at_ble_adv_start(adv_type_str, interval_ms, BT_GAP_LE_PHY_1M);
	if (ret < 0) {
		/* Failed to start - log and continue */
		printk("Failed to start advertising on autostart (%d)\n", ret);
		return;
	}

	/* Autostart succeeded */
}

/* Deferred autoconnect scan start handler */
static void vsp_autoconnect_start_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!vsp_autoconnect.active || vsp_autoconnect.scanning) {
		/* Already started or disabled */
		return;
	}

	/* Check if VSP disconnect GPIO is active - if so, inhibit autoconnect */
	if (at_ble_is_vsp_discon_gpio_active()) {
		/* GPIO is at active level - don't start autoconnect */
		/* Mark that autoconnect was disabled by GPIO */
		vsp_discon_cfg.autoconnect_was_disabled = true;
		return;
	}

	/* Stop any existing scan */
	if (scanning_active) {
		at_ble_scan_stop();
	}

	/* Set scan PHY for autoconnect (1M PHY) */
	uint8_t saved_scan_phy = scan_phy;
	scan_phy = BT_GAP_LE_PHY_1M;

	/* Start scanning (indefinite timeout - we'll handle timeout ourselves) */
	int ret = at_ble_scan_start(0);
	if (ret < 0) {
		/* Restore scan_phy on failure */
		scan_phy = saved_scan_phy;
		/* Failed to start scanning - log and disable */
		printk("Failed to start scanning for VSP autoconnect (%d)\n", ret);
		vsp_autoconnect.active = false;
		vsp_autoconnect.scanning = false;
		return;
	}

	vsp_autoconnect.scanning = true;

	/* Schedule timeout (skip if timeout=0 for infinite scanning) */
	k_work_cancel_delayable(&vsp_autoconnect.timeout_work);
	if (vsp_autoconnect.timeout_sec > 0) {
		k_work_schedule(&vsp_autoconnect.timeout_work, K_SECONDS(vsp_autoconnect.timeout_sec));
	}
}

/* VSP autoconnect timeout handler */
static void vsp_autoconnect_timeout_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Stop scanning if active */
	if (vsp_autoconnect.scanning && scanning_active) {
		at_ble_scan_stop();
	}

	/* Clear autoconnect state */
	vsp_autoconnect.active = false;
	vsp_autoconnect.scanning = false;
	memset(vsp_autoconnect.target_mac, 0, sizeof(vsp_autoconnect.target_mac));

	/* Send timeout event */
	at_uart_send_line("VSP_AUTOCONNECT_TIMEOUT");
}

/* Apply vsp_autoconnect setting from ATS configuration */
void at_ble_apply_vsp_autoconnect(void)
{
	char vsp_autoconnect_str[64];
	int ret = at_settings_get_string("vsp_autoconnect", vsp_autoconnect_str, sizeof(vsp_autoconnect_str));

	if (ret < 0) {
		/* Setting not found or error - disable autoconnect */
		vsp_autoconnect.active = false;
		vsp_autoconnect.scanning = false;
		return;
	}

	/* Parse the value */
	uint8_t mac[6];
	uint8_t addr_type;
	uint32_t timeout_sec;
	ret = parse_vsp_autoconnect(vsp_autoconnect_str, mac, &addr_type, &timeout_sec);

	if (ret == -ENODATA) {
		/* Disabled - stop any active autoconnect */
		if (vsp_autoconnect.scanning && scanning_active) {
			at_ble_scan_stop();
		}
		vsp_autoconnect.active = false;
		vsp_autoconnect.scanning = false;
		memset(vsp_autoconnect.target_mac, 0, sizeof(vsp_autoconnect.target_mac));
		return;
	}

	if (ret < 0) {
		/* Invalid format - log and disable */
		printk("Invalid vsp_autoconnect format, disabling autoconnect\n");
		vsp_autoconnect.active = false;
		vsp_autoconnect.scanning = false;
		return;
	}

	/* Check if VSP disconnect GPIO is active - if so, inhibit autoconnect */
	if (at_ble_is_vsp_discon_gpio_active()) {
		/* GPIO is at active level - don't enable autoconnect */
		vsp_autoconnect.active = false;
		vsp_autoconnect.scanning = false;
		memset(vsp_autoconnect.target_mac, 0, sizeof(vsp_autoconnect.target_mac));
		vsp_discon_cfg.autoconnect_was_disabled = true;
		return;
	}

	/* Store autoconnect parameters */
	vsp_autoconnect.active = true;
	memcpy(vsp_autoconnect.target_mac, mac, 6);
	vsp_autoconnect.addr_type = addr_type;
	vsp_autoconnect.timeout_sec = timeout_sec;
	vsp_autoconnect.scanning = false; /* Will be set to true when scan actually starts */

	/* Stop any existing scan */
	if (scanning_active) {
		at_ble_scan_stop();
	}

	/* Cancel any pending deferred start */
	k_work_cancel_delayable(&vsp_autoconnect_start_work);

	/* Defer scan start to ensure system is fully initialized */
	/* Use a small delay (500ms) to allow initialization to complete */
	k_work_schedule(&vsp_autoconnect_start_work, K_MSEC(500));
}

/* Check if a security level is compatible with current iocap setting */
static bool is_security_level_compatible(bt_security_t level)
{
	char iocap_str[128];
	int ret = at_settings_get_string("iocap", iocap_str, sizeof(iocap_str));
	const char *iocap = (ret >= 0) ? iocap_str : NULL;

	/* If no iocap setting, default to justworks (compatible with L2) */
	if (iocap == NULL || strlen(iocap) == 0) {
		/* Default: justworks - compatible with L2 */
		return (level == BT_SECURITY_L2);
	}

	switch (level) {
	case BT_SECURITY_L2:
		/* L2 (encryption, no MITM) - compatible with justworks */
		return iocap_has_method(iocap, "justworks");

	case BT_SECURITY_L3:
	case BT_SECURITY_L4:
		/* L3/L4 (encryption + authentication/MITM) - requires authentication methods */
		return (iocap_has_method(iocap, "passkey_entry") ||
			iocap_has_method(iocap, "passkey_display") ||
			iocap_has_method(iocap, "passkey_compare") ||
			iocap_has_method(iocap, "out-of-band"));

	default:
		/* Unknown level */
		return false;
	}
}

int at_ble_init(void)
{
	int err;


	err = bt_enable(NULL);
	if (err) {
		return err;
	}

	/* Load Bluetooth settings (bonds, keys, etc.) from persistent storage */
	err = settings_load_subtree("bt");
	if (err) {
		/* Non-fatal: settings may not exist yet, or may have failed to load */
		/* Continue initialization even if settings load fails */
	}

	/* Apply bondable setting */
	at_ble_apply_bondable_setting();

	/* Apply adv_autostart setting */
	at_ble_apply_adv_autostart();

	/* Apply vsp_discon setting */
	at_ble_apply_vsp_discon_setting();

	/* Apply gattsrd_event setting */
	at_ble_apply_gattsrd_event_setting();

	/* Initialize GPIO overflow trigger work (before applying setting) */
	k_work_init_delayable(&gpio_ovfl_trigger_work, gpio_ovfl_trigger_work_handler);
	k_work_init_delayable(&gpio_ovfl_reset_work, gpio_ovfl_reset_work_handler);
	/* Apply gpio_conn setting */
	at_ble_apply_gpio_conn_setting();
	/* Apply gpio_ovfl setting */
	at_ble_apply_gpio_ovfl_setting();

	/* Initialize cached VSP mode state */
	at_uart_update_vsp_mode_cache(false);

	/* Apply VSP peripheral setting (register service if enabled) */
	at_ble_apply_vsp_periph_setting();

	/* Initialize work items (must be done before applying autoconnect which schedules work) */
	k_work_init_delayable(&scan_timeout_work, scan_timeout_handler);
	k_work_init_delayable(&vsp_autoconnect.timeout_work, vsp_autoconnect_timeout_handler);
	k_work_init_delayable(&vsp_autoconnect_start_work, vsp_autoconnect_start_handler);

	/* Apply VSP autoconnect setting */
	at_ble_apply_vsp_autoconnect();
	k_work_init(&scan_result_work, process_scan_result_work);
	k_work_init(&gatt_read_result_work, process_gatt_read_result_work);
	k_work_init(&gatt_write_result_work, process_gatt_write_result_work);
	k_work_init(&gatt_notify_work, process_gatt_notify_work);
	k_work_init(&bond_list_work, process_bond_list_work);
	k_work_init_delayable(&vsp_gatt_query_work, vsp_gatt_query_handler);
	k_work_init_delayable(&vsp_dle_request_work, vsp_dle_request_handler);
	k_work_init(&vsp_svc_check_work, vsp_svc_check_handler);
	k_work_init_delayable(&vsp_uart_forward_work, vsp_uart_forward_handler);
	k_work_init_delayable(&vsp_adv_restart_work, vsp_adv_restart_handler);
	k_work_init_delayable(&adv_autostart_restart_work, adv_autostart_restart_handler);
	k_work_init(&gatt_server_write_work, process_gatt_server_write_work);
	k_work_init(&gatt_server_read_work, process_gatt_server_read_work);
	k_work_init(&gatt_server_sub_work, process_gatt_server_sub_work);
	k_work_init(&vsp_periph_rx_write_work, vsp_periph_rx_write_handler);
	bt_le_scan_cb_register(&at_scan_callbacks);
	/* Register GATT callbacks (registered via BT_GATT_CB_DEFINE) */
	/* Register auth callbacks based on current iocap setting */
	register_auth_callbacks();
	bt_conn_auth_info_cb_register(&auth_info_callbacks);
	
	/* Apply fixed passkey setting (if configured) */
	at_ble_apply_passkey_setting();

	/* Apply TX power setting (for Nordic controllers) */
	(void)at_ble_apply_tx_power_setting(NULL);

#if defined(CONFIG_BT_USER_PHY_UPDATE)
	/* Set default PHY to "no preference" to prevent automatic PHY updates after connection */
	/* This allows manual control via AT+REQPHY command */
	bt_conn_le_set_default_phy(BT_GAP_LE_PHY_NONE, BT_GAP_LE_PHY_NONE);
	/* Apply ATS default_phy preference (if set) */
	at_ble_apply_default_phy_setting();
#endif /* CONFIG_BT_USER_PHY_UPDATE */

	scanning_active = false;

	return 0;
}

int at_ble_scan_start(uint32_t timeout_sec)
{
	int err;
	uint32_t interval, window;

	if (scanning_active) {
		return -EALREADY;
	}

	/* Load scan interval and window from settings */
	err = at_settings_get("scan_interval", &interval);
	if (err == 0) {
		scan_param.interval = (uint16_t)interval;
	} else {
		/* Use default if not set */
		scan_param.interval = BT_GAP_SCAN_FAST_INTERVAL;
	}

	err = at_settings_get("scan_window", &window);
	if (err == 0) {
		scan_param.window = (uint16_t)window;
	} else {
		/* Use default if not set */
		scan_param.window = BT_GAP_SCAN_FAST_WINDOW;
	}

	/* Update scan parameters based on duplicate filter setting */
	if (show_duplicates) {
		scan_param.options = 0; /* No duplicate filtering - show all */
	} else {
		scan_param.options = BT_LE_SCAN_OPT_FILTER_DUPLICATE; /* Filter duplicates */
	}

	/* Set PHY options */
	if (scan_phy == BT_GAP_LE_PHY_CODED) {
		/* Only coded PHY: enable coded and disable 1M */
		scan_param.options |= BT_LE_SCAN_OPT_CODED;
		scan_param.options |= BT_LE_SCAN_OPT_NO_1M;
	} else if (scan_phy == (BT_GAP_LE_PHY_1M | BT_GAP_LE_PHY_CODED)) {
		/* Both PHYs - enable coded but don't disable 1M */
		scan_param.options |= BT_LE_SCAN_OPT_CODED;
	} else {
		/* Only 1M PHY - don't set coded option, and ensure NO_1M is not set */
		/* scan_param.options already doesn't have BT_LE_SCAN_OPT_CODED */
	}

	/* Apply TX power setting before starting scan */
	(void)at_ble_apply_tx_power_setting(NULL);

	err = bt_le_scan_start(&scan_param, NULL);
	if (err) {
		return err;
	}

	scanning_active = true;

	/* Schedule timeout if specified */
	if (timeout_sec > 0) {
		k_work_schedule(&scan_timeout_work, K_SECONDS(timeout_sec));
	} else {
		/* Cancel any pending timeout for indefinite scan */
		k_work_cancel_delayable(&scan_timeout_work);
	}

	return 0;
}

int at_ble_scan_stop(void)
{
	int err;

	if (!scanning_active) {
		return -EALREADY;
	}

	err = bt_le_scan_stop();
	if (err) {
		return err;
	}

	scanning_active = false;
	k_work_cancel_delayable(&scan_timeout_work);

	/* If autoconnect was active, disable it when scan is manually stopped */
	if (vsp_autoconnect.active && vsp_autoconnect.scanning) {
		vsp_autoconnect.active = false;
		vsp_autoconnect.scanning = false;
		k_work_cancel_delayable(&vsp_autoconnect.timeout_work);
		/* Autoconnect is disabled - user must re-enable with ATS vsp_autoconnect=<mac> to resume */
	}

	return 0;
}

bool at_ble_is_scanning(void)
{
	return scanning_active;
}

int at_ble_filter_set_rssi(int8_t rssi_threshold)
{
	rssi_filter_threshold = rssi_threshold;
	return 0;
}

int at_ble_filter_set_mac(const uint8_t *mac_addr)
{
	if (mac_addr == NULL) {
		return -EINVAL;
	}
	memcpy(mac_filter_addr.val, mac_addr, 6);
	mac_filter_enabled = true;
	return 0;
}

int at_ble_filter_clear_mac(void)
{
	mac_filter_enabled = false;
	return 0;
}

int at_ble_filter_set_name(const char *name)
{
	if (name == NULL) {
		return -EINVAL;
	}
	size_t name_len = strlen(name);
	if (name_len >= sizeof(name_filter)) {
		return -EINVAL;
	}
	strncpy(name_filter, name, sizeof(name_filter) - 1);
	name_filter[sizeof(name_filter) - 1] = '\0';
	name_filter_enabled = true;
	return 0;
}

int at_ble_filter_clear_name(void)
{
	name_filter_enabled = false;
	return 0;
}

int at_ble_filter_set_dups(bool show_dups)
{
	show_duplicates = show_dups;
	return 0;
}

int at_ble_set_output_format(enum at_ble_output_format format)
{
	switch (format) {
	case AT_BLE_OUTPUT_FORMAT_COMPACT:
	case AT_BLE_OUTPUT_FORMAT_FULL:
		current_format = format;
		return 0;
	default:
		return -EINVAL;
	}
}

int at_ble_scan_set_phy(uint8_t phy)
{
	scan_phy = phy;
	return 0;
}

int at_ble_filter_clear_all(void)
{
	rssi_filter_threshold = INT8_MIN; /* No filter */
	mac_filter_enabled = false;
	name_filter_enabled = false;
	show_duplicates = true; /* Reset to default: show duplicates */
	return 0;
}

#define AT_BLE_INVALID_HANDLE 0xFFFF

struct conn_slot {
	struct bt_conn *conn;
	uint8_t mac[6];
	uint8_t addr_type;
	uint8_t phy;
	uint16_t handle;
	bool pending;
	bool in_use;
	bool is_vsp; /* VSP connection - auto-request MTU on connect */
	bool vsp_mode_active; /* VSP transparent mode active - UART↔BLE forwarding */
	uint16_t vsp_svc_idx; /* VSP service index when mode is active */
	uint16_t vsp_tx_char_idx; /* VSP TX characteristic index when mode is active */
	uint16_t vsp_rx_char_idx; /* VSP RX characteristic index when mode is active */
	/* VSP UART → BLE write state */
	uint8_t vsp_uart_pending_buffer[512]; /* Buffer for pending UART data to write */
	size_t vsp_uart_pending_len; /* Total length of pending data */
	size_t vsp_uart_pending_offset; /* Offset of next chunk to write */
	uint8_t id;
	/* GATT cache */
	struct at_ble_gatt_service services[AT_BLE_MAX_GATT_SERVICES];
	struct at_ble_gatt_char characteristics[AT_BLE_MAX_GATT_CHARACTERISTICS];
	struct at_ble_gatt_desc descriptors[AT_BLE_MAX_GATT_DESCRIPTORS];
	uint16_t service_count;
	uint16_t char_count;
	uint16_t desc_count;
	bool gatt_discovery_in_progress;
	bool gatt_discovery_done;
	enum at_ble_gatt_stage gatt_stage;
	struct bt_gatt_discover_params discover_params;
	uint16_t current_service_index;
	uint16_t current_char_index;
	uint16_t current_desc_service_index;
	uint16_t current_desc_char_index;
	uint16_t pending_desc_char_index;
	/* GATT read state */
	struct bt_gatt_read_params read_params;
	uint8_t read_buffer[512]; /* Buffer for read data */
	uint16_t read_length;
	bool read_in_progress;
	bool read_fmt_ascii; /* true for ASCII format, false for hex format */
	uint8_t read_err; /* Error code from read callback */
	bool read_complete; /* Flag to signal read completion in work queue */
	/* GATT write state */
	struct bt_gatt_write_params write_params;
	uint8_t write_buffer[512]; /* Buffer for write data */
	uint16_t write_length;
	bool write_in_progress;
	/* GATT subscription state */
	struct at_gatt_subscription subscriptions[AT_BLE_MAX_SUBSCRIPTIONS];
	/* Pairing state */
	enum at_pairing_method pending_pairing_method;
	unsigned int pending_pairing_passkey;
	uint8_t pending_pairing_oob_local[16];
	uint8_t pending_pairing_oob_remote[16];
	bool pending_pairing_oob_local_set;
	bool pending_pairing_oob_remote_set;
	/* MTU exchange state */
	struct bt_gatt_exchange_params exchange_params;
	bool mtu_exchange_in_progress;
};

static struct conn_slot conn_slots[CONFIG_BT_MAX_CONN];



/* MTU exchange callback */
static void mtu_exchange_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_exchange_params *params)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return;
	}

	slot->mtu_exchange_in_progress = false;

	/* If exchange succeeded, query the actual MTU and send notification */
	/* Suppress MTU_CHANGED output for VSP connections (only show errors) */
	if (err == 0 && !slot->is_vsp) {
		uint16_t mtu = bt_gatt_get_mtu(conn);
		if (mtu > 0) {
			char msg[64];
			snprintf(msg, sizeof(msg), "MTU_CHANGED id=%u,mtu=%u", slot->id, mtu);
			at_uart_send_line(msg);
		}
	}

	ARG_UNUSED(params);
}

static void format_mac_string(const uint8_t *mac_addr, char *buf, size_t buf_len)
{
	snprintf(buf, buf_len, "%02X%02X%02X%02X%02X%02X", mac_addr[5], mac_addr[4],
		 mac_addr[3], mac_addr[2], mac_addr[1], mac_addr[0]);
}

static void at_ble_uuid_copy(struct at_ble_uuid *dst, const struct bt_uuid *src)
{
	if (src == NULL) {
		dst->type = AT_BLE_UUID_TYPE_NONE;
		dst->u16 = 0;
		return;
	}

	switch (src->type) {
	case BT_UUID_TYPE_16:
		dst->type = AT_BLE_UUID_TYPE_16;
		dst->u16 = BT_UUID_16(src)->val;
		break;
	case BT_UUID_TYPE_128:
		dst->type = AT_BLE_UUID_TYPE_128;
		memcpy(dst->u128, BT_UUID_128(src)->val, sizeof(dst->u128));
		break;
	default:
		dst->type = AT_BLE_UUID_TYPE_NONE;
		dst->u16 = 0;
		break;
	}
}

static bool at_ble_uuid_is_16(const struct at_ble_uuid *uuid, uint16_t value)
{
	return (uuid != NULL && uuid->type == AT_BLE_UUID_TYPE_16 && uuid->u16 == value);
}

/* Parse a 32-character hex UUID string into at_ble_uuid structure */
static int at_ble_uuid_parse_hex(const char *hex_str, struct at_ble_uuid *uuid)
{
	if (hex_str == NULL || uuid == NULL) {
		return -EINVAL;
	}

	size_t len = strlen(hex_str);
	if (len != 32) {
		return -EINVAL;
	}

	/* Parse 32 hex characters (16 bytes) for 128-bit UUID */
	/* UUID bytes are stored to match at_ble_uuid_to_string format */
	/* at_ble_uuid_to_string prints from index 15 (MSB) to index 0 (LSB) */
	/* So first hex pair goes to index 15, last hex pair goes to index 0 */
	uuid->type = AT_BLE_UUID_TYPE_128;
	for (int i = 0; i < 16; i++) {
		char hex_byte[3] = {hex_str[i * 2], hex_str[i * 2 + 1], '\0'};
		char *endptr;
		unsigned long value = strtoul(hex_byte, &endptr, 16);

		if (endptr != hex_byte + 2 || value > 255) {
			return -EINVAL;
		}

		/* First hex pair (MSB) goes to index 15, last hex pair (LSB) goes to index 0 */
		uuid->u128[15 - i] = (uint8_t)value;
	}

	return 0;
}

/* Compare two UUIDs for equality */
static bool at_ble_uuid_equal(const struct at_ble_uuid *uuid1, const struct at_ble_uuid *uuid2)
{
	if (uuid1 == NULL || uuid2 == NULL) {
		return false;
	}

	if (uuid1->type != uuid2->type) {
		return false;
	}

	if (uuid1->type == AT_BLE_UUID_TYPE_16) {
		return uuid1->u16 == uuid2->u16;
	} else if (uuid1->type == AT_BLE_UUID_TYPE_128) {
		return memcmp(uuid1->u128, uuid2->u128, 16) == 0;
	}

	return false;
}

/* VSP service UUID check handler - called after GATT discovery completes */
static void vsp_svc_check_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	struct conn_slot *slot = conn_slot_find_active(vsp_svc_check_slot_id);
	if (slot == NULL || !slot->is_vsp) {
		return;
	}

	char vsp_svc_uuid_str[33];
	int ret = at_settings_get_string("vsp_svc_uuid", vsp_svc_uuid_str, sizeof(vsp_svc_uuid_str));

	if (ret == 0) {
		/* Strip whitespace and non-hex characters from the UUID string */
		/* This handles newlines, spaces, null terminators, etc. */
		char *p = vsp_svc_uuid_str;
		char *q = vsp_svc_uuid_str;
		while (*p != '\0') {
			char c = *p;
			if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
				*q++ = c;
			}
			p++;
		}
		*q = '\0';
		
		/* Also ensure we don't have any trailing garbage beyond the null terminator */
		/* by explicitly limiting to 32 characters */
		if (strlen(vsp_svc_uuid_str) > 32) {
			vsp_svc_uuid_str[32] = '\0';
		}

		size_t uuid_len = strlen(vsp_svc_uuid_str);
		if (uuid_len == 32) {
			struct at_ble_uuid vsp_svc_uuid;
			ret = at_ble_uuid_parse_hex(vsp_svc_uuid_str, &vsp_svc_uuid);

			if (ret == 0) {
				/* Search for the VSP service UUID in discovered services */
				bool found = false;
				uint16_t found_svc_idx = 0;
				for (uint16_t i = 0; i < slot->service_count; i++) {
					if (at_ble_uuid_equal(&slot->services[i].uuid, &vsp_svc_uuid)) {
						found = true;
						found_svc_idx = i;
						break;
					}
				}

				if (found) {
					/* Check for VSP TX and RX characteristics within the found service */
					/* Read and parse TX UUID */
					char vsp_tx_uuid_str[33];
					bool tx_found = false;
					uint16_t tx_char_idx = 0;
					ret = at_settings_get_string("vsp_tx_uuid", vsp_tx_uuid_str, sizeof(vsp_tx_uuid_str));
					if (ret == 0) {
						/* Strip whitespace and non-hex characters */
						char *p = vsp_tx_uuid_str;
						char *q = vsp_tx_uuid_str;
						while (*p != '\0') {
							char c = *p;
							if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
								*q++ = c;
							}
							p++;
						}
						*q = '\0';
						if (strlen(vsp_tx_uuid_str) > 32) {
							vsp_tx_uuid_str[32] = '\0';
						}

						size_t tx_uuid_len = strlen(vsp_tx_uuid_str);
						if (tx_uuid_len == 32) {
							struct at_ble_uuid vsp_tx_uuid;
							ret = at_ble_uuid_parse_hex(vsp_tx_uuid_str, &vsp_tx_uuid);
							if (ret == 0) {
								/* Search for TX characteristic in the VSP service */
								uint16_t char_local_idx = 0;
								for (uint16_t i = 0; i < slot->char_count; i++) {
									struct at_ble_gatt_char *ch = &slot->characteristics[i];
									if (ch->service_index == found_svc_idx) {
										if (at_ble_uuid_equal(&ch->uuid, &vsp_tx_uuid)) {
											tx_found = true;
											tx_char_idx = char_local_idx;
											break;
										}
										char_local_idx++;
									}
								}

								if (!tx_found) {
									char msg[128];
									snprintf(msg, sizeof(msg),
										 "VSP_TX_NOT_FOUND id=%u,expected_uuid=%s",
										 slot->id, vsp_tx_uuid_str);
									at_uart_send_line(msg);
								}
							} else {
								char msg[160];
								snprintf(msg, sizeof(msg),
									 "VSP_TX_CHECK_ERROR id=%u,err=uuid_parse_failed,uuid=%s",
									 slot->id, vsp_tx_uuid_str);
								at_uart_send_line(msg);
							}
						} else {
							char msg[160];
							snprintf(msg, sizeof(msg),
								 "VSP_TX_CHECK_ERROR id=%u,err=invalid_uuid_length,len=%zu,uuid=%s",
								 slot->id, tx_uuid_len, vsp_tx_uuid_str);
							at_uart_send_line(msg);
						}
					} else {
						char msg[128];
						snprintf(msg, sizeof(msg),
							 "VSP_TX_CHECK_ERROR id=%u,err=settings_read_failed", slot->id);
						at_uart_send_line(msg);
					}

					/* Read and parse RX UUID */
					char vsp_rx_uuid_str[33];
					bool rx_found = false;
					uint16_t rx_char_idx = 0;
					ret = at_settings_get_string("vsp_rx_uuid", vsp_rx_uuid_str, sizeof(vsp_rx_uuid_str));
					if (ret == 0) {
						/* Strip whitespace and non-hex characters */
						char *p = vsp_rx_uuid_str;
						char *q = vsp_rx_uuid_str;
						while (*p != '\0') {
							char c = *p;
							if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
								*q++ = c;
							}
							p++;
						}
						*q = '\0';
						if (strlen(vsp_rx_uuid_str) > 32) {
							vsp_rx_uuid_str[32] = '\0';
						}

						size_t rx_uuid_len = strlen(vsp_rx_uuid_str);
						if (rx_uuid_len == 32) {
							struct at_ble_uuid vsp_rx_uuid;
							ret = at_ble_uuid_parse_hex(vsp_rx_uuid_str, &vsp_rx_uuid);
							if (ret == 0) {
								/* Search for RX characteristic in the VSP service */
								uint16_t char_local_idx = 0;
								for (uint16_t i = 0; i < slot->char_count; i++) {
									struct at_ble_gatt_char *ch = &slot->characteristics[i];
									if (ch->service_index == found_svc_idx) {
										if (at_ble_uuid_equal(&ch->uuid, &vsp_rx_uuid)) {
											rx_found = true;
											rx_char_idx = char_local_idx;
											break;
										}
										char_local_idx++;
									}
								}

								if (!rx_found) {
									char msg[128];
									snprintf(msg, sizeof(msg),
										 "VSP_RX_NOT_FOUND id=%u,expected_uuid=%s",
										 slot->id, vsp_rx_uuid_str);
									at_uart_send_line(msg);
								}
							} else {
								char msg[160];
								snprintf(msg, sizeof(msg),
									 "VSP_RX_CHECK_ERROR id=%u,err=uuid_parse_failed,uuid=%s",
									 slot->id, vsp_rx_uuid_str);
								at_uart_send_line(msg);
							}
						} else {
							char msg[160];
							snprintf(msg, sizeof(msg),
								 "VSP_RX_CHECK_ERROR id=%u,err=invalid_uuid_length,len=%zu,uuid=%s",
								 slot->id, rx_uuid_len, vsp_rx_uuid_str);
							at_uart_send_line(msg);
						}
					} else {
						char msg[128];
						snprintf(msg, sizeof(msg),
							 "VSP_RX_CHECK_ERROR id=%u,err=settings_read_failed", slot->id);
						at_uart_send_line(msg);
					}

					/* Activate VSP mode only if all checks passed */
					if (tx_found && rx_found) {
						/* Store VSP characteristic indices */
						slot->vsp_svc_idx = found_svc_idx;
						slot->vsp_tx_char_idx = tx_char_idx;
						slot->vsp_rx_char_idx = rx_char_idx;

						/* Subscribe to TX characteristic for notifications/indications */
						/* Prefer indications if available, otherwise notifications */
						struct at_ble_gatt_char *tx_ch = gatt_find_char(slot, found_svc_idx, tx_char_idx, NULL);
						enum at_gatt_subscribe_type sub_type = AT_GATT_SUBSCRIBE_TYPE_NOTIFY;
						if (tx_ch != NULL) {
							if (tx_ch->properties & BT_GATT_CHRC_INDICATE) {
								sub_type = AT_GATT_SUBSCRIBE_TYPE_INDICATE;
							} else if (tx_ch->properties & BT_GATT_CHRC_NOTIFY) {
								sub_type = AT_GATT_SUBSCRIBE_TYPE_NOTIFY;
							} else {
								/* TX characteristic doesn't support notify/indicate */
								char msg[128];
								snprintf(msg, sizeof(msg),
									 "VSP_MODE_ERROR id=%u,err=tx_char_no_notify", slot->id);
								at_uart_send_line(msg);
								return;
							}
						}

						int sub_err = at_ble_gattsubscribe(slot->id, found_svc_idx, tx_char_idx,
											sub_type, false);
						if (sub_err == 0) {
							/* Subscription successful - activate VSP mode */
							slot->vsp_mode_active = true;
							/* Update cached VSP mode state for ISR */
							at_uart_update_vsp_mode_cache(true);
							char msg[128];
							snprintf(msg, sizeof(msg),
								 "VSP_MODE_ACTIVE id=%u", slot->id);
							at_uart_send_line(msg);
							/* Start UART → RX forwarding (will be triggered by UART ISR when data arrives) */
							/* Trigger immediately to check for any pending data */
							k_work_schedule(&vsp_uart_forward_work, K_NO_WAIT);
						} else {
							/* Subscription failed */
							char msg[128];
							snprintf(msg, sizeof(msg),
								 "VSP_MODE_ERROR id=%u,err=subscribe_failed,err_code=%d",
								 slot->id, sub_err);
							at_uart_send_line(msg);
						}
					}
				} else {
					char msg[128];
					snprintf(msg, sizeof(msg),
						 "VSP_SVC_NOT_FOUND id=%u,expected_uuid=%s", slot->id, vsp_svc_uuid_str);
					at_uart_send_line(msg);
				}
			} else {
				/* UUID parsing failed */
				char msg[160];
				snprintf(msg, sizeof(msg),
					 "VSP_SVC_CHECK_ERROR id=%u,err=uuid_parse_failed,uuid=%s",
					 slot->id, vsp_svc_uuid_str);
				at_uart_send_line(msg);
			}
		} else {
			/* Invalid UUID length */
			char msg[160];
			snprintf(msg, sizeof(msg),
				 "VSP_SVC_CHECK_ERROR id=%u,err=invalid_uuid_length,len=%zu,uuid=%s",
				 slot->id, uuid_len, vsp_svc_uuid_str);
			at_uart_send_line(msg);
		}
	} else {
		/* Failed to read setting */
		char msg[128];
		snprintf(msg, sizeof(msg),
			 "VSP_SVC_CHECK_ERROR id=%u,err=settings_read_failed", slot->id);
		at_uart_send_line(msg);
	}
}

/* VSP UART → RX characteristic forwarding handler */
static void vsp_uart_forward_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	struct conn_slot *slot = conn_slot_find_vsp_active();
	if (slot == NULL) {
		return;
	}

	/* Read all available UART data and append to pending buffer */
	/* Keep reading until ring buffer is empty or our buffer is full */
	while (slot->vsp_uart_pending_len < sizeof(slot->vsp_uart_pending_buffer)) {
		size_t available = sizeof(slot->vsp_uart_pending_buffer) - slot->vsp_uart_pending_len;
		size_t new_data = at_uart_get_raw_bytes(
			&slot->vsp_uart_pending_buffer[slot->vsp_uart_pending_len], available);
		if (new_data == 0) {
			/* No more data available in ring buffer */
			break;
		}
		slot->vsp_uart_pending_len += new_data;
	}

	/* If no pending data or write in progress, return (will be triggered by UART ISR when data arrives) */
	if (slot->vsp_uart_pending_len == 0 || slot->write_in_progress) {
		return;
	}

	/* Calculate MTU size for writes */
	uint16_t mtu = bt_gatt_get_mtu(slot->conn);
	if (mtu == 0) {
		mtu = 23; /* Default ATT MTU */
	}
	/* Account for ATT header (3 bytes) */
	if (mtu > 3) {
		mtu -= 3;
	}

	/* Determine write mode */
	struct at_ble_gatt_char *rx_ch = gatt_find_char(slot, slot->vsp_svc_idx,
							 slot->vsp_rx_char_idx, NULL);
	enum at_gatt_write_mode write_mode = AT_GATT_WRITE_MODE_AUTO;
	bool is_write_without_response = false;
	
	if (rx_ch != NULL) {
		bool has_write = (rx_ch->properties & BT_GATT_CHRC_WRITE) != 0;
		bool has_write_without_resp = (rx_ch->properties & BT_GATT_CHRC_WRITE_WITHOUT_RESP) != 0;
		
		if (has_write && has_write_without_resp) {
			/* Characteristic supports both - use ATS vsp_wr_mode setting */
			char vsp_wr_mode[10];
			int ret = at_settings_get_string("vsp_wr_mode", vsp_wr_mode, sizeof(vsp_wr_mode));
			if (ret == 0 && strcmp(vsp_wr_mode, "command") == 0) {
				write_mode = AT_GATT_WRITE_MODE_COMMAND;
				is_write_without_response = true;
			} else {
				/* Default to response or if setting is "response" */
				write_mode = AT_GATT_WRITE_MODE_REQUEST;
				is_write_without_response = false;
			}
		} else if (has_write_without_resp) {
			/* Only write without response supported */
			write_mode = AT_GATT_WRITE_MODE_COMMAND;
			is_write_without_response = true;
		} else if (has_write) {
			/* Only write with response supported */
			write_mode = AT_GATT_WRITE_MODE_REQUEST;
			is_write_without_response = false;
		}
		/* else: neither supported - will fail in at_ble_gattwrite */
	}

	/* Write chunks until all data is sent or we need to wait for a response */
	while (slot->vsp_uart_pending_offset < slot->vsp_uart_pending_len && !slot->write_in_progress) {
		/* Try to read more UART data before writing to keep draining the ring buffer */
		/* This helps prevent buffer overflow when data arrives faster than we can send */
		while (slot->vsp_uart_pending_len < sizeof(slot->vsp_uart_pending_buffer)) {
			size_t available = sizeof(slot->vsp_uart_pending_buffer) - slot->vsp_uart_pending_len;
			size_t new_data = at_uart_get_raw_bytes(
				&slot->vsp_uart_pending_buffer[slot->vsp_uart_pending_len], available);
			if (new_data == 0) {
				/* No more data available in ring buffer */
				break;
			}
			slot->vsp_uart_pending_len += new_data;
		}

		/* Calculate chunk size */
		size_t remaining = slot->vsp_uart_pending_len - slot->vsp_uart_pending_offset;
		uint16_t chunk_len = (remaining > mtu) ? mtu : (uint16_t)remaining;

		/* Write this chunk */
		int err = at_ble_gattwrite(slot->id, slot->vsp_svc_idx, slot->vsp_rx_char_idx,
					   0, false,
					   &slot->vsp_uart_pending_buffer[slot->vsp_uart_pending_offset],
					   chunk_len, write_mode);
		if (err != 0) {
			/* Write failed - silently drop in VSP mode to maintain transparency */
			/* Could optionally exit VSP mode on persistent errors */
			/* Clear pending buffer on error to prevent getting stuck */
			slot->vsp_uart_pending_len = 0;
			slot->vsp_uart_pending_offset = 0;
			break;
		}

		/* Don't update offset here - wait for callback to confirm write succeeded */
		/* The offset will be updated in process_gatt_write_result_work after success */
		/* This ensures we don't lose data if the write fails in the callback */

		/* Wait for callback before sending next chunk */
		/* For write without response, callback indicates data is queued to controller */
		/* For write with response, callback indicates write completed */
		/* This ensures proper sequencing and prevents overwhelming the BLE stack */
		break;
	}

	/* If all pending data has been written, reset the buffer */
	if (slot->vsp_uart_pending_offset >= slot->vsp_uart_pending_len) {
		slot->vsp_uart_pending_len = 0;
		slot->vsp_uart_pending_offset = 0;
	}

	/* If there's more data available and not waiting for write response, schedule immediately */
	/* If waiting for write response, the callback will trigger the handler */
	/* If no data, handler will be triggered by UART ISR when new data arrives */
	if (slot->vsp_mode_active && !slot->write_in_progress) {
		/* Check if there's more data in pending buffer */
		if (slot->vsp_uart_pending_len > 0) {
			/* More data available - schedule immediately */
			k_work_schedule(&vsp_uart_forward_work, K_NO_WAIT);
		}
		/* If no pending data, don't schedule - wait for UART ISR to trigger when new data arrives */
	}
}

/* === VSP Peripheral (self-hosted service) === */

static int vsp_periph_parse_tx_props(const char *props_str, bool *out_read,
				     bool *out_notify, bool *out_indicate)
{
	bool rd = false;
	bool notify = false;
	bool indicate = false;

	if (props_str == NULL || strlen(props_str) == 0) {
		return -EINVAL;
	}

	const char *pos = props_str;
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
			rd = true;
		} else if (len == 3 && strncasecmp(start, "not", 3) == 0) {
			notify = true;
		} else if (len == 3 && strncasecmp(start, "ind", 3) == 0) {
			indicate = true;
		} else {
			return -EINVAL;
		}
	}

	if (!rd && !notify && !indicate) {
		return -EINVAL;
	}

	*out_read = rd;
	*out_notify = notify;
	*out_indicate = indicate;
	return 0;
}

static int vsp_periph_uuid_from_setting(const char *setting_name,
					struct at_ble_uuid *out_parsed,
					struct bt_uuid_128 **out_uuid)
{
	char uuid_str[33];
	int ret = at_settings_get_string(setting_name, uuid_str, sizeof(uuid_str));
	if (ret < 0 || strlen(uuid_str) != 32) {
		return -EINVAL;
	}

	struct at_ble_uuid parsed;
	ret = at_ble_uuid_parse_hex(uuid_str, &parsed);
	if (ret < 0) {
		return ret;
	}

	struct bt_uuid_128 *uuid = malloc(sizeof(struct bt_uuid_128));
	if (uuid == NULL) {
		return -ENOMEM;
	}
	memset(uuid, 0, sizeof(*uuid));
	uuid->uuid.type = BT_UUID_TYPE_128;
	/* Copy bytes in the same order as parsed; do NOT reverse */
	memcpy(uuid->val, parsed.u128, 16);

	if (out_parsed != NULL) {
		*out_parsed = parsed;
	}
	*out_uuid = uuid;
	return 0;
}

static void vsp_periph_clear_active_connection(void)
{
	vsp_periph.tx_notify_enabled = false;
	vsp_periph.tx_indicate_enabled = false;
	vsp_periph.indication_in_flight = false;
	vsp_periph.notification_in_flight = false;
	vsp_periph.active = false;
	/* Update cached VSP mode state for ISR */
	at_uart_update_vsp_mode_cache(at_ble_is_vsp_mode_active());
	if (vsp_periph.conn != NULL) {
		bt_conn_unref(vsp_periph.conn);
		vsp_periph.conn = NULL;
	}
	vsp_periph.pending_len = 0;
	vsp_periph.pending_offset = 0;
}

static void vsp_periph_disable(void)
{
	vsp_periph_clear_active_connection();

	if (vsp_periph.registered && vsp_periph.bt_svc != NULL) {
		bt_gatt_service_unregister(vsp_periph.bt_svc);
		if (vsp_periph.bt_svc->attrs != NULL) {
			gatt_server_free_ccc_structures(vsp_periph.bt_svc->attrs,
							vsp_periph.bt_svc->attr_count);
			free(vsp_periph.bt_svc->attrs);
		}
		free(vsp_periph.bt_svc);
	}

	if (vsp_periph.ccc_data != NULL) {
		free(vsp_periph.ccc_data);
	}
	if (vsp_periph.tx_chrc_storage != NULL) {
		free(vsp_periph.tx_chrc_storage);
	}
	if (vsp_periph.rx_chrc_storage != NULL) {
		free(vsp_periph.rx_chrc_storage);
	}
	if (vsp_periph.svc_uuid_storage != NULL) {
		free(vsp_periph.svc_uuid_storage);
	}
	if (vsp_periph.tx_uuid_storage != NULL) {
		free(vsp_periph.tx_uuid_storage);
	}
	if (vsp_periph.rx_uuid_storage != NULL) {
		free(vsp_periph.rx_uuid_storage);
	}
	if (vsp_periph.svc != NULL) {
		gatt_server_free_service(vsp_periph.svc);
	}

	memset(&vsp_periph, 0, sizeof(vsp_periph));
}

static void vsp_periph_ind_cb(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	ARG_UNUSED(err);
	vsp_periph.indication_in_flight = false;
	
	/* Compact buffer first to maximize available space before reading more UART data */
	/* This matches the behavior of the central write callback for consistent performance */
	if (vsp_periph.pending_offset > 0 && vsp_periph.pending_offset < vsp_periph.pending_len) {
		size_t remaining = vsp_periph.pending_len - vsp_periph.pending_offset;
		memmove(vsp_periph.pending_buf, &vsp_periph.pending_buf[vsp_periph.pending_offset], remaining);
		vsp_periph.pending_len = remaining;
		vsp_periph.pending_offset = 0;
	} else if (vsp_periph.pending_offset >= vsp_periph.pending_len) {
		/* All data was sent - reset buffer */
		vsp_periph.pending_len = 0;
		vsp_periph.pending_offset = 0;
	}
	
	/* Read all available UART data that may have arrived while we were sending indication */
	/* This ensures we don't miss data that arrived during the indication operation */
	/* Keep reading until ring buffer is empty or our buffer is full */
	while (vsp_periph.pending_len < sizeof(vsp_periph.pending_buf)) {
		size_t available = sizeof(vsp_periph.pending_buf) - vsp_periph.pending_len;
		size_t new_data = at_uart_get_raw_bytes(
			&vsp_periph.pending_buf[vsp_periph.pending_len], available);
		if (new_data == 0) {
			/* No more data available in ring buffer */
			break;
		}
		vsp_periph.pending_len += new_data;
	}
	
	/* If more data pending (beyond current offset), schedule handler to send next chunk */
	if (vsp_periph.pending_offset < vsp_periph.pending_len) {
		k_work_schedule(&vsp_periph.uart_work, K_NO_WAIT);
	}
}

/* Callback for notification sent (called when notification is transmitted over air) */
/* Note: bt_gatt_notify_params.func uses bt_gatt_complete_func_t signature: void (*)(struct bt_conn *, void *) */
static void vsp_periph_notify_cb(struct bt_conn *conn, void *user_data)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(user_data);
	vsp_periph.notification_in_flight = false;
	
	/* Compact buffer first to maximize available space before reading more UART data */
	/* This matches the behavior of the indication callback for consistent performance */
	if (vsp_periph.pending_offset > 0 && vsp_periph.pending_offset < vsp_periph.pending_len) {
		size_t remaining = vsp_periph.pending_len - vsp_periph.pending_offset;
		memmove(vsp_periph.pending_buf, &vsp_periph.pending_buf[vsp_periph.pending_offset], remaining);
		vsp_periph.pending_len = remaining;
		vsp_periph.pending_offset = 0;
	} else if (vsp_periph.pending_offset >= vsp_periph.pending_len) {
		/* All data was sent - reset buffer */
		vsp_periph.pending_len = 0;
		vsp_periph.pending_offset = 0;
	}
	
	/* Read all available UART data that may have arrived while we were sending notification */
	/* This ensures we don't miss data that arrived during the notification operation */
	/* Keep reading until ring buffer is empty or our buffer is full */
	while (vsp_periph.pending_len < sizeof(vsp_periph.pending_buf)) {
		size_t available = sizeof(vsp_periph.pending_buf) - vsp_periph.pending_len;
		size_t new_data = at_uart_get_raw_bytes(
			&vsp_periph.pending_buf[vsp_periph.pending_len], available);
		if (new_data == 0) {
			/* No more data available in ring buffer */
			break;
		}
		vsp_periph.pending_len += new_data;
	}
	
	/* Trigger work handler to continue processing UART data */
	k_work_schedule(&vsp_periph.uart_work, K_NO_WAIT);
}

static ssize_t vsp_periph_rx_write_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				      const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);
	ARG_UNUSED(flags);

	if (conn == NULL || buf == NULL || len == 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_PDU);
	}

	/* Only accept data from the active connection */
	if (vsp_periph.conn != NULL && conn != vsp_periph.conn) {
		return BT_GATT_ERR(BT_ATT_ERR_WRITE_NOT_PERMITTED);
	}

	/* Queue the write data to be processed in work queue context */
	/* This is necessary because:
	 * 1. The buf pointer may only be valid during this callback
	 * 2. Large writes might cause stack overflow in callback context
	 * 3. We need to copy the data to a safe buffer before forwarding to UART
	 */
	struct vsp_periph_rx_write_msg msg;
	
	/* Limit data size to our buffer size */
	if (len > sizeof(msg.data)) {
		len = sizeof(msg.data);
	}
	
	/* Copy data while buf is still valid */
	memcpy(msg.data, buf, len);
	msg.data_len = len;
	
	/* Queue message (non-blocking - if queue is full, data will be dropped) */
	if (k_msgq_put(&vsp_periph_rx_write_msgq, &msg, K_NO_WAIT) != 0) {
		/* Queue full - data dropped, but return success to avoid BLE stack issues */
		/* In a real implementation, we might want to track this as an error */
		return len;
	}
	
	/* Schedule work to process the queued message */
	k_work_submit(&vsp_periph_rx_write_work);
	
	return len;
}

static void vsp_periph_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(value);

	if (attr == NULL || attr->user_data == NULL) {
		return;
	}

	struct bt_gatt_ccc_managed_user_data *ccc_data =
		(struct bt_gatt_ccc_managed_user_data *)attr->user_data;

	/* Find first enabled entry to bind connection */
	struct bt_conn *conn_ref = NULL;
	bool notify = false;
	bool indicate = false;

	for (size_t i = 0; i < ARRAY_SIZE(ccc_data->cfg); i++) {
		uint16_t cval = ccc_data->cfg[i].value;
		if (cval == 0) {
			continue;
		}
		bt_addr_le_t *peer = &ccc_data->cfg[i].peer;
		if (bt_addr_le_cmp(peer, BT_ADDR_LE_ANY) == 0) {
			continue;
		}
		
		/* Find connection in conn_slot by matching address - this ensures we use */
		/* the connection object from connected() callback, which is guaranteed to be valid */
		struct conn_slot *slot = NULL;
		for (uint8_t j = 0; j < CONFIG_BT_MAX_CONN; j++) {
			if (conn_slots[j].in_use && conn_slots[j].conn != NULL) {
				const bt_addr_le_t *slot_addr = bt_conn_get_dst(conn_slots[j].conn);
				if (slot_addr != NULL && 
				    slot_addr->type == peer->type &&
				    memcmp(slot_addr->a.val, peer->a.val, 6) == 0) {
					slot = &conn_slots[j];
					break;
				}
			}
		}
		
		if (slot != NULL && slot->conn != NULL) {
			/* Use connection from conn_slot - this is the connection from connected() callback */
			conn_ref = bt_conn_ref(slot->conn); /* Take a reference */
			notify = (cval & BT_GATT_CCC_NOTIFY) != 0;
			indicate = (cval & BT_GATT_CCC_INDICATE) != 0;
			break;
		}
	}

	if (conn_ref == NULL || (!notify && !indicate)) {
		/* Disable */
		if (vsp_periph.active) {
			char line[64];
			snprintf(line, sizeof(line), "VSP_MODE_INACTIVE id=%u,reason=unsubscribed",
				 bt_conn_index(vsp_periph.conn));
			at_uart_send_line(line);
		}
		vsp_periph_clear_active_connection();
		return;
	}

	vsp_periph_clear_active_connection();
	vsp_periph.conn = conn_ref; /* keep ref */
	vsp_periph.tx_notify_enabled = notify && vsp_periph.tx_notify_supported;
	vsp_periph.tx_indicate_enabled = indicate && vsp_periph.tx_indicate_supported;
	vsp_periph.active = vsp_periph.tx_notify_enabled || vsp_periph.tx_indicate_enabled;

	/* Update cached VSP mode state for ISR */
	at_uart_update_vsp_mode_cache(at_ble_is_vsp_mode_active());

	if (vsp_periph.active) {
		char line[48];
		snprintf(line, sizeof(line), "VSP_MODE_ACTIVE id=%u",
			 bt_conn_index(vsp_periph.conn));
		at_uart_send_line(line);
		k_work_schedule(&vsp_periph.uart_work, K_NO_WAIT);
	}
}

/* Process VSP peripheral RX writes (BLE -> UART) in work queue context */
static void vsp_periph_rx_write_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	struct vsp_periph_rx_write_msg msg;

	/* Process all queued messages */
	while (k_msgq_get(&vsp_periph_rx_write_msgq, &msg, K_NO_WAIT) == 0) {
		/* Forward to UART - this is safe because we're in work queue context */
		/* and the data has been copied into msg.data */
		if (msg.data_len > 0) {
			at_uart_send_bytes(msg.data, msg.data_len);
		}
	}
}

static void vsp_periph_uart_forward_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!vsp_periph.active || vsp_periph.conn == NULL || vsp_periph.tx_attr == NULL) {
		return;
	}

	/* Compact buffer if we've sent some data but not all */
	/* This frees up space at the beginning so we can read more UART data */
	if (vsp_periph.pending_offset > 0 && vsp_periph.pending_offset < vsp_periph.pending_len) {
		size_t remaining = vsp_periph.pending_len - vsp_periph.pending_offset;
		memmove(vsp_periph.pending_buf, &vsp_periph.pending_buf[vsp_periph.pending_offset], remaining);
		vsp_periph.pending_len = remaining;
		vsp_periph.pending_offset = 0;
	}

	/* Read UART data in a loop until ring buffer is empty or pending_buf is full */
	/* This ensures we drain the UART ring buffer as fast as possible */
	while (vsp_periph.pending_len < sizeof(vsp_periph.pending_buf)) {
		size_t available = sizeof(vsp_periph.pending_buf) - vsp_periph.pending_len;
		size_t new_data = at_uart_get_raw_bytes(
			&vsp_periph.pending_buf[vsp_periph.pending_len], available);
		if (new_data == 0) {
			/* No more data available in ring buffer */
			break;
		}
		vsp_periph.pending_len += new_data;
	}

	if (vsp_periph.pending_len == 0) {
		return;
	}

	uint16_t mtu = bt_gatt_get_mtu(vsp_periph.conn);
	if (mtu == 0) {
		mtu = 23;
	}
	if (mtu > 3) {
		mtu -= 3;
	}

	/* Indications: one in flight */
	if (vsp_periph.tx_indicate_enabled && !vsp_periph.indication_in_flight) {
		size_t remaining = vsp_periph.pending_len - vsp_periph.pending_offset;
		/* Limit chunk size to MTU and available buffer size */
		/* Use MTU directly (already has 3 subtracted above) */
		uint16_t max_chunk = (mtu < VSP_PERIPH_MAX_LEN) ? mtu : VSP_PERIPH_MAX_LEN;
		uint16_t chunk_len = (remaining > max_chunk) ? max_chunk : (uint16_t)remaining;
		memcpy(vsp_periph.ind_buf, &vsp_periph.pending_buf[vsp_periph.pending_offset], chunk_len);

		memset(&vsp_periph.ind_params, 0, sizeof(vsp_periph.ind_params));
		vsp_periph.ind_params.attr = vsp_periph.tx_attr;
		vsp_periph.ind_params.data = vsp_periph.ind_buf;
		vsp_periph.ind_params.len = chunk_len;
		vsp_periph.ind_params.func = vsp_periph_ind_cb;

		int err = bt_gatt_indicate(vsp_periph.conn, &vsp_periph.ind_params);
		if (err == 0) {
			vsp_periph.indication_in_flight = true;
			vsp_periph.pending_offset += chunk_len;
			
			/* After sending indication, try to read more UART data if there's space */
			/* This prevents the UART ring buffer from filling up while waiting for indication callback */
			while (vsp_periph.pending_len < sizeof(vsp_periph.pending_buf)) {
				size_t available = sizeof(vsp_periph.pending_buf) - vsp_periph.pending_len;
				size_t new_data = at_uart_get_raw_bytes(
					&vsp_periph.pending_buf[vsp_periph.pending_len], available);
				if (new_data == 0) {
					break;
				}
				vsp_periph.pending_len += new_data;
			}
		}
		/* On error, drop the data to avoid blocking */
	}

	/* Notifications with callback for flow control */
	if (vsp_periph.tx_notify_enabled && !vsp_periph.tx_indicate_enabled) {
		/* Only send if no notification is currently in flight */
		/* This provides flow control similar to indications, preventing queue overflow */
		if (!vsp_periph.notification_in_flight && 
		    vsp_periph.pending_offset < vsp_periph.pending_len) {
			size_t remaining = vsp_periph.pending_len - vsp_periph.pending_offset;
			/* Limit chunk size to MTU and available buffer size */
			uint16_t max_chunk = (mtu < VSP_PERIPH_MAX_LEN) ? mtu : VSP_PERIPH_MAX_LEN;
			uint16_t chunk_len = (remaining > max_chunk) ? max_chunk : (uint16_t)remaining;
			
			/* Copy data to safe buffer before calling bt_gatt_notify_cb */
			/* This is necessary because bt_gatt_notify_cb may not copy the data immediately,
			 * and the pending_buf might be overwritten with new UART data */
			memcpy(vsp_periph.ind_buf, &vsp_periph.pending_buf[vsp_periph.pending_offset], chunk_len);
			
			memset(&vsp_periph.notify_params, 0, sizeof(vsp_periph.notify_params));
			vsp_periph.notify_params.attr = vsp_periph.tx_attr;
			vsp_periph.notify_params.data = vsp_periph.ind_buf;
			vsp_periph.notify_params.len = chunk_len;
			vsp_periph.notify_params.func = vsp_periph_notify_cb;
			
			int err = bt_gatt_notify_cb(vsp_periph.conn, &vsp_periph.notify_params);
			if (err == 0) {
				vsp_periph.notification_in_flight = true;
				vsp_periph.pending_offset += chunk_len;
				
				/* After sending notification, try to read more UART data if there's space */
				/* This prevents the UART ring buffer from filling up while waiting for notification callback */
				while (vsp_periph.pending_len < sizeof(vsp_periph.pending_buf)) {
					size_t available = sizeof(vsp_periph.pending_buf) - vsp_periph.pending_len;
					size_t new_data = at_uart_get_raw_bytes(
						&vsp_periph.pending_buf[vsp_periph.pending_len], available);
					if (new_data == 0) {
						break;
					}
					vsp_periph.pending_len += new_data;
				}
			}
			/* On error, drop the data to avoid blocking */
		}
	}

	/* Reset or reschedule */
	if (vsp_periph.pending_offset >= vsp_periph.pending_len) {
		vsp_periph.pending_len = 0;
		vsp_periph.pending_offset = 0;
	} else {
		k_work_schedule(&vsp_periph.uart_work, K_MSEC(5));
	}
}

static int vsp_periph_build_and_register(void)
{
	/* Disable any existing instance */
	vsp_periph_disable();

	/* Read setting */
	char vsp_mode_str[4];
	int ret = at_settings_get_string("vsp_mode", vsp_mode_str, sizeof(vsp_mode_str));
	if (ret < 0 || (vsp_mode_str[0] != 'y' && vsp_mode_str[0] != 'Y')) {
		/* Disabled */
		return 0;
	}
	vsp_periph.setting_enabled = true;

	/* Parse tx props */
	char tx_props_str[16];
	ret = at_settings_get_string("vsp_tx_props", tx_props_str, sizeof(tx_props_str));
	if (ret < 0) {
		strcpy(tx_props_str, "not");
	}
	ret = vsp_periph_parse_tx_props(tx_props_str, &vsp_periph.tx_read_supported,
					&vsp_periph.tx_notify_supported,
					&vsp_periph.tx_indicate_supported);
	if (ret < 0) {
		return ret;
	}

	/* Parse UUIDs */
	ret = vsp_periph_uuid_from_setting("vsp_svc_uuid", &vsp_periph.svc_uuid_parsed,
					   &vsp_periph.svc_uuid_storage);
	if (ret < 0) {
		return ret;
	}
	ret = vsp_periph_uuid_from_setting("vsp_tx_uuid", &vsp_periph.tx_uuid_parsed,
					   &vsp_periph.tx_uuid_storage);
	if (ret < 0) {
		return ret;
	}
	ret = vsp_periph_uuid_from_setting("vsp_rx_uuid", &vsp_periph.rx_uuid_parsed,
					   &vsp_periph.rx_uuid_storage);
	if (ret < 0) {
		return ret;
	}

	/* Determine RX properties from vsp_rx_props */
	char rx_props[16];
	bool rx_write = false;
	bool rx_wwr = false;
	ret = at_settings_get_string("vsp_rx_props", rx_props, sizeof(rx_props));
	if (ret != 0) {
		strcpy(rx_props, "wrr");
	}
	if (strcmp(rx_props, "wrc") == 0) {
		rx_write = true;
		rx_wwr = false;
	} else if (strcmp(rx_props, "wrr") == 0) {
		rx_write = false;
		rx_wwr = true;
	} else if (strcmp(rx_props, "wrc|wrr") == 0) {
		rx_write = true;
		rx_wwr = true;
	} else {
		/* Fallback to default */
		rx_write = false;
		rx_wwr = true;
	}

	/* Allocate service and characteristics */
	vsp_periph.svc = malloc(sizeof(struct gatt_server_service));
	if (vsp_periph.svc == NULL) {
		return -ENOMEM;
	}
	memset(vsp_periph.svc, 0, sizeof(*vsp_periph.svc));
	vsp_periph.svc->uuid.type = AT_BLE_UUID_TYPE_128;
	memcpy(vsp_periph.svc->uuid.u128, vsp_periph.svc_uuid_parsed.u128, 16);

	vsp_periph.tx_ch = malloc(sizeof(struct gatt_server_char));
	vsp_periph.rx_ch = malloc(sizeof(struct gatt_server_char));
	if (vsp_periph.tx_ch == NULL || vsp_periph.rx_ch == NULL) {
		return -ENOMEM;
	}
	memset(vsp_periph.tx_ch, 0, sizeof(*vsp_periph.tx_ch));
	memset(vsp_periph.rx_ch, 0, sizeof(*vsp_periph.rx_ch));

	vsp_periph.tx_ch->char_index = 0;
	vsp_periph.tx_ch->properties = 0;
	if (vsp_periph.tx_read_supported) {
		vsp_periph.tx_ch->properties |= BT_GATT_CHRC_READ;
	}
	if (vsp_periph.tx_notify_supported) {
		vsp_periph.tx_ch->properties |= BT_GATT_CHRC_NOTIFY;
	}
	if (vsp_periph.tx_indicate_supported) {
		vsp_periph.tx_ch->properties |= BT_GATT_CHRC_INDICATE;
	}
	vsp_periph.tx_ch->value_len = VSP_PERIPH_MAX_LEN;
	vsp_periph.tx_ch->uuid.type = AT_BLE_UUID_TYPE_128;
	memcpy(vsp_periph.tx_ch->uuid.u128, vsp_periph.tx_uuid_parsed.u128, 16);

	vsp_periph.rx_ch->char_index = 1;
	vsp_periph.rx_ch->properties = 0;
	if (rx_write) {
		vsp_periph.rx_ch->properties |= BT_GATT_CHRC_WRITE;
	}
	if (rx_wwr) {
		vsp_periph.rx_ch->properties |= BT_GATT_CHRC_WRITE_WITHOUT_RESP;
	}
	vsp_periph.rx_ch->value_len = VSP_PERIPH_MAX_LEN;
	vsp_periph.rx_ch->uuid.type = AT_BLE_UUID_TYPE_128;
	memcpy(vsp_periph.rx_ch->uuid.u128, vsp_periph.rx_uuid_parsed.u128, 16);

	/* Link chars */
	vsp_periph.tx_ch->next = vsp_periph.rx_ch;
	vsp_periph.rx_ch->next = NULL;
	vsp_periph.svc->characteristics = vsp_periph.tx_ch;
	vsp_periph.svc->char_count = 2;

	/* Build attribute array manually */
	size_t attr_count = 6; /* svc + tx decl + tx val + ccc + rx decl + rx val */
	struct bt_gatt_attr *attrs = malloc(sizeof(struct bt_gatt_attr) * attr_count);
	if (attrs == NULL) {
		return -ENOMEM;
	}
	memset(attrs, 0, sizeof(struct bt_gatt_attr) * attr_count);

	/* Service UUID pointer */
	const struct bt_uuid *svc_uuid = &vsp_periph.svc_uuid_storage->uuid;

	/* TX/RX UUID pointers */
	const struct bt_uuid *tx_uuid = &vsp_periph.tx_uuid_storage->uuid;
	const struct bt_uuid *rx_uuid = &vsp_periph.rx_uuid_storage->uuid;

	/* Allocate chrc structs */
	vsp_periph.tx_chrc_storage = malloc(sizeof(struct bt_gatt_chrc));
	vsp_periph.rx_chrc_storage = malloc(sizeof(struct bt_gatt_chrc));
	if (vsp_periph.tx_chrc_storage == NULL || vsp_periph.rx_chrc_storage == NULL) {
		return -ENOMEM;
	}
	memset(vsp_periph.tx_chrc_storage, 0, sizeof(struct bt_gatt_chrc));
	memset(vsp_periph.rx_chrc_storage, 0, sizeof(struct bt_gatt_chrc));

	vsp_periph.tx_chrc_storage->uuid = tx_uuid;
	vsp_periph.tx_chrc_storage->properties = vsp_periph.tx_ch->properties;

	vsp_periph.rx_chrc_storage->uuid = rx_uuid;
	vsp_periph.rx_chrc_storage->properties = vsp_periph.rx_ch->properties;

	/* CCC data */
	vsp_periph.ccc_data = malloc(sizeof(struct bt_gatt_ccc_managed_user_data));
	if (vsp_periph.ccc_data == NULL) {
		return -ENOMEM;
	}
	memset(vsp_periph.ccc_data, 0, sizeof(struct bt_gatt_ccc_managed_user_data));
	vsp_periph.ccc_data->value = 0;
	vsp_periph.ccc_data->cfg_changed = vsp_periph_ccc_changed;

	size_t idx = 0;
	/* Service decl */
	attrs[idx].uuid = (const struct bt_uuid *)&gatt_primary_uuid;
	attrs[idx].perm = BT_GATT_PERM_READ;
	attrs[idx].read = bt_gatt_attr_read_service;
	attrs[idx].write = NULL;
	attrs[idx].user_data = (void *)svc_uuid;
	idx++;

	/* TX declaration */
	attrs[idx].uuid = (const struct bt_uuid *)&gatt_chrc_uuid;
	attrs[idx].perm = BT_GATT_PERM_READ;
	attrs[idx].read = bt_gatt_attr_read_chrc;
	attrs[idx].write = NULL;
	attrs[idx].user_data = vsp_periph.tx_chrc_storage;
	idx++;

	/* TX value */
	attrs[idx].uuid = tx_uuid;
	attrs[idx].perm = vsp_periph.tx_read_supported ? BT_GATT_PERM_READ : 0;
	attrs[idx].read = vsp_periph.tx_read_supported ? gatt_char_read_cb : NULL;
	attrs[idx].write = NULL;
	attrs[idx].user_data = vsp_periph.tx_ch;
	vsp_periph.tx_attr = &attrs[idx];
	idx++;

	/* TX CCCD */
	attrs[idx].uuid = (const struct bt_uuid *)&gatt_ccc_uuid;
	attrs[idx].perm = BT_GATT_PERM_READ | BT_GATT_PERM_WRITE;
	attrs[idx].read = bt_gatt_attr_read_ccc;
	attrs[idx].write = bt_gatt_attr_write_ccc;
	attrs[idx].user_data = vsp_periph.ccc_data;
	idx++;

	/* RX declaration */
	attrs[idx].uuid = (const struct bt_uuid *)&gatt_chrc_uuid;
	attrs[idx].perm = BT_GATT_PERM_READ;
	attrs[idx].read = bt_gatt_attr_read_chrc;
	attrs[idx].write = NULL;
	attrs[idx].user_data = vsp_periph.rx_chrc_storage;
	idx++;

	/* RX value */
	attrs[idx].uuid = rx_uuid;
	attrs[idx].perm = BT_GATT_PERM_WRITE;
	attrs[idx].read = NULL;
	attrs[idx].write = vsp_periph_rx_write_cb;
	attrs[idx].user_data = vsp_periph.rx_ch;
	idx++;

	/* Prepare service */
	struct bt_gatt_service *bt_svc = malloc(sizeof(struct bt_gatt_service));
	if (bt_svc == NULL) {
		return -ENOMEM;
	}
	memset(bt_svc, 0, sizeof(*bt_svc));
	bt_svc->attrs = attrs;
	bt_svc->attr_count = attr_count;

	ret = bt_gatt_service_register(bt_svc);
	if (ret != 0) {
		return ret;
	}

	/* Store */
	vsp_periph.bt_svc = bt_svc;
	vsp_periph.attrs = attrs;
	vsp_periph.attr_count = attr_count;
	vsp_periph.registered = true;
	k_work_init_delayable(&vsp_periph.uart_work, vsp_periph_uart_forward_handler);

	return 0;
}

static void at_ble_uuid_to_string(const struct at_ble_uuid *uuid, char *buf, size_t buf_len)
{
	if (uuid->type == AT_BLE_UUID_TYPE_16) {
		snprintf(buf, buf_len, "0x%04X", uuid->u16);
	} else if (uuid->type == AT_BLE_UUID_TYPE_128) {
		snprintf(buf, buf_len,
			 "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
			 uuid->u128[15], uuid->u128[14], uuid->u128[13], uuid->u128[12],
			 uuid->u128[11], uuid->u128[10], uuid->u128[9], uuid->u128[8],
			 uuid->u128[7], uuid->u128[6], uuid->u128[5], uuid->u128[4],
			 uuid->u128[3], uuid->u128[2], uuid->u128[1], uuid->u128[0]);
	} else {
		snprintf(buf, buf_len, "unknown");
	}
}

static void gatt_cache_clear(struct conn_slot *slot)
{
	slot->service_count = 0;
	slot->char_count = 0;
	slot->desc_count = 0;
	slot->gatt_discovery_in_progress = false;
	slot->gatt_discovery_done = false;
	slot->gatt_stage = AT_BLE_GATT_STAGE_IDLE;
	slot->current_service_index = 0;
	slot->current_char_index = 0;
	slot->current_desc_service_index = 0;
	slot->current_desc_char_index = 0;
	slot->pending_desc_char_index = 0;
	memset(&slot->discover_params, 0, sizeof(slot->discover_params));
	slot->read_in_progress = false;
	slot->mtu_exchange_in_progress = false;
	memset(&slot->exchange_params, 0, sizeof(slot->exchange_params));
	slot->read_length = 0;
	slot->read_fmt_ascii = false;
	memset(&slot->read_params, 0, sizeof(slot->read_params));
	slot->write_in_progress = false;
	slot->write_length = 0;
	memset(&slot->write_params, 0, sizeof(slot->write_params));
}

/* Find GATT characteristic from hierarchical indices */
/* Returns pointer to characteristic or NULL if not found */
static struct at_ble_gatt_char *gatt_find_char(struct conn_slot *slot, uint16_t svc_idx,
					       uint16_t char_idx, uint16_t *global_index)
{
	uint16_t char_local_idx = 0;

	/* Find the characteristic */
	for (uint16_t i = 0; i < slot->char_count; i++) {
		struct at_ble_gatt_char *ch = &slot->characteristics[i];

		if (ch->service_index != svc_idx) {
			continue;
		}

		if (char_local_idx == char_idx) {
			/* Found the characteristic */
			if (global_index != NULL) {
				*global_index = i;
			}
			return ch;
		}
		char_local_idx++;
	}

	/* Characteristic not found */
	return NULL;
}

/* Find GATT handle from hierarchical indices */
/* Returns handle or AT_BLE_INVALID_HANDLE if not found */
/* desc_idx_valid indicates if desc_idx should be used (true) or read characteristic value (false) */
static uint16_t gatt_find_handle(struct conn_slot *slot, uint16_t svc_idx, uint16_t char_idx,
				  uint16_t desc_idx, bool desc_idx_valid)
{
	uint16_t char_local_idx = 0;

	/* Find the characteristic */
	for (uint16_t i = 0; i < slot->char_count; i++) {
		struct at_ble_gatt_char *ch = &slot->characteristics[i];

		if (ch->service_index != svc_idx) {
			continue;
		}

		if (char_local_idx == char_idx) {
			/* Found the characteristic */
			if (!desc_idx_valid) {
				/* Return characteristic value handle */
				return ch->value_handle;
			}

			/* Find the descriptor */
			uint16_t desc_local_idx = 0;
			for (uint16_t j = 0; j < slot->desc_count; j++) {
				struct at_ble_gatt_desc *desc = &slot->descriptors[j];

				if (desc->char_index != i || desc->service_index != svc_idx) {
					continue;
				}

				if (desc_local_idx == desc_idx) {
					/* Found the descriptor */
					return desc->handle;
				}
				desc_local_idx++;
			}
			/* Descriptor not found */
			return AT_BLE_INVALID_HANDLE;
		}
		char_local_idx++;
	}

	/* Characteristic not found */
	return AT_BLE_INVALID_HANDLE;
}

static uint16_t gatt_find_ccc_handle(struct conn_slot *slot, uint16_t char_global_idx)
{
	for (uint16_t j = 0; j < slot->desc_count; j++) {
		struct at_ble_gatt_desc *desc = &slot->descriptors[j];

		if (desc->char_index != char_global_idx) {
			continue;
		}

		if (at_ble_uuid_is_16(&desc->uuid, BT_UUID_GATT_CCC_VAL)) {
			return desc->handle;
		}
	}

	return AT_BLE_INVALID_HANDLE;
}

static void conn_slot_clear_subscriptions(struct conn_slot *slot)
{
	for (uint16_t i = 0; i < AT_BLE_MAX_SUBSCRIPTIONS; i++) {
		struct at_gatt_subscription *sub = &slot->subscriptions[i];

		if (!sub->in_use) {
			continue;
		}

		if (slot->conn != NULL) {
			bt_gatt_unsubscribe(slot->conn, &sub->params);
		}

		memset(sub, 0, sizeof(*sub));
	}
}

static struct at_gatt_subscription *subscription_alloc(struct conn_slot *slot)
{
	for (uint16_t i = 0; i < AT_BLE_MAX_SUBSCRIPTIONS; i++) {
		if (!slot->subscriptions[i].in_use) {
			memset(&slot->subscriptions[i], 0, sizeof(slot->subscriptions[i]));
			return &slot->subscriptions[i];
		}
	}

	return NULL;
}

static struct at_gatt_subscription *subscription_find_by_handle(struct conn_slot *slot,
							       uint16_t value_handle)
{
	for (uint16_t i = 0; i < AT_BLE_MAX_SUBSCRIPTIONS; i++) {
		if (slot->subscriptions[i].in_use &&
		    slot->subscriptions[i].value_handle == value_handle) {
			return &slot->subscriptions[i];
		}
	}

	return NULL;
}

static struct at_gatt_subscription *
subscription_find_by_indices(struct conn_slot *slot, uint16_t svc_idx, uint16_t char_idx)
{
	for (uint16_t i = 0; i < AT_BLE_MAX_SUBSCRIPTIONS; i++) {
		if (slot->subscriptions[i].in_use && slot->subscriptions[i].svc_idx == svc_idx &&
		    slot->subscriptions[i].char_idx == char_idx) {
			return &slot->subscriptions[i];
		}
	}

	return NULL;
}

static const char *subscription_type_to_string(enum at_gatt_subscribe_type type)
{
	switch (type) {
	case AT_GATT_SUBSCRIBE_TYPE_INDICATE:
		return "ind";
	case AT_GATT_SUBSCRIBE_TYPE_BOTH:
		return "both";
	case AT_GATT_SUBSCRIBE_TYPE_NOTIFY:
	default:
		return "not";
	}
}

static void conn_slot_reset(struct conn_slot *slot)
{
	conn_slot_clear_subscriptions(slot);

	if (slot->conn != NULL) {
		bt_conn_unref(slot->conn);
		slot->conn = NULL;
	}
	memset(slot->mac, 0, sizeof(slot->mac));
	slot->addr_type = BT_ADDR_LE_RANDOM;
	slot->phy = BT_GAP_LE_PHY_1M;
	slot->handle = AT_BLE_INVALID_HANDLE;
	slot->pending = false;
	slot->in_use = false;
	slot->is_vsp = false;
	slot->vsp_mode_active = false;
	slot->vsp_svc_idx = 0;
	slot->vsp_tx_char_idx = 0;
	slot->vsp_rx_char_idx = 0;
	slot->vsp_uart_pending_len = 0;
	slot->vsp_uart_pending_offset = 0;
	slot->pending_pairing_method = AT_PAIRING_METHOD_NONE;
	slot->pending_pairing_passkey = 0;
	slot->pending_pairing_oob_local_set = false;
	slot->pending_pairing_oob_remote_set = false;
	gatt_cache_clear(slot);
}

static struct conn_slot *conn_slot_alloc(uint8_t *out_id)
{
	for (uint8_t i = 0; i < ARRAY_SIZE(conn_slots); i++) {
		if (!conn_slots[i].pending && !conn_slots[i].in_use &&
		    conn_slots[i].conn == NULL) {
			conn_slot_clear_subscriptions(&conn_slots[i]);
			gatt_cache_clear(&conn_slots[i]);
			conn_slots[i].id = i;
			conn_slots[i].pending = true;
			conn_slots[i].handle = AT_BLE_INVALID_HANDLE;
			conn_slots[i].conn = NULL;
			conn_slots[i].in_use = false;
			conn_slots[i].is_vsp = false;
			conn_slots[i].vsp_mode_active = false;
			conn_slots[i].vsp_svc_idx = 0;
			conn_slots[i].vsp_tx_char_idx = 0;
			conn_slots[i].vsp_rx_char_idx = 0;
			conn_slots[i].vsp_uart_pending_len = 0;
			conn_slots[i].vsp_uart_pending_offset = 0;
			if (out_id) {
				*out_id = i;
			}
			return &conn_slots[i];
		}
	}
	return NULL;
}

static struct conn_slot *conn_slot_find_by_conn(struct bt_conn *conn)
{
	for (size_t i = 0; i < ARRAY_SIZE(conn_slots); i++) {
		if (conn_slots[i].conn == conn) {
			return &conn_slots[i];
		}
	}

	return NULL;
}

/* Check if any connection is in VSP mode */
bool at_ble_is_vsp_mode_active(void)
{
	return (conn_slot_find_vsp_active() != NULL) || vsp_periph.active;
}

bool at_ble_is_vsp_autoconnect_enabled(void)
{
	char vsp_autoconnect_str[64];
	int ret = at_settings_get_string("vsp_autoconnect", vsp_autoconnect_str, sizeof(vsp_autoconnect_str));
	if (ret < 0) {
		return false;
	}
	return (strcasecmp(vsp_autoconnect_str, "n") != 0);
}

bool at_ble_has_active_non_vsp_connections(void)
{
	/* Check all connection slots for active non-VSP connections */
	for (uint8_t i = 0; i < CONFIG_BT_MAX_CONN; i++) {
		if (conn_slots[i].in_use && conn_slots[i].conn != NULL) {
			/* If this connection is not a VSP connection, we have an active non-VSP connection */
			if (!conn_slots[i].is_vsp && !conn_slots[i].vsp_mode_active) {
				return true;
			}
		}
	}
	return false;
}

void at_ble_vsp_trigger_uart_forward(void)
{
	/* Trigger VSP UART forward handler when new data arrives */
	/* This is called from UART ISR when VSP mode is active */
	if (conn_slot_find_vsp_active() != NULL) {
		k_work_schedule(&vsp_uart_forward_work, K_NO_WAIT);
	}
	if (vsp_periph.active) {
		k_work_schedule(&vsp_periph.uart_work, K_NO_WAIT);
	}
}

/* GATT read callback */
static uint8_t gatt_read_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_read_params *params,
			     const void *data, uint16_t length)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return BT_GATT_ITER_STOP;
	}

	if (err != 0) {
		/* Read failed - defer UART output to work queue */
		gatt_read_result.slot_id = slot->id;
		gatt_read_result.err = err;
		gatt_read_result.is_complete = true;
		gatt_read_result.data_len = 0;
		gatt_read_result.fmt_ascii = slot->read_fmt_ascii;
		k_work_submit(&gatt_read_result_work);
		return BT_GATT_ITER_STOP;
	}

	if (data == NULL) {
		/* Read complete - defer UART output to work queue */
		gatt_read_result.slot_id = slot->id;
		gatt_read_result.err = 0;
		gatt_read_result.is_complete = true;
		gatt_read_result.fmt_ascii = slot->read_fmt_ascii;
		/* Copy accumulated data */
		if (slot->read_length > 0 && slot->read_length <= sizeof(gatt_read_result.data)) {
			memcpy(gatt_read_result.data, slot->read_buffer, slot->read_length);
			gatt_read_result.data_len = slot->read_length;
		} else {
			gatt_read_result.data_len = 0;
		}
		k_work_submit(&gatt_read_result_work);
		return BT_GATT_ITER_STOP;
	}

	/* Accumulate data */
	if (slot->read_length + length <= sizeof(slot->read_buffer)) {
		memcpy(&slot->read_buffer[slot->read_length], data, length);
		slot->read_length += length;
		/* Continue reading if this is a long read - update offset in slot's params */
		slot->read_params.single.offset += length;
		return BT_GATT_ITER_CONTINUE;
	} else {
		/* Buffer overflow - defer UART output to work queue */
		gatt_read_result.slot_id = slot->id;
		gatt_read_result.err = BT_ATT_ERR_INVALID_PDU;
		gatt_read_result.is_complete = true;
		gatt_read_result.data_len = 0;
		gatt_read_result.fmt_ascii = slot->read_fmt_ascii;
		k_work_submit(&gatt_read_result_work);
		return BT_GATT_ITER_STOP;
	}
}

static uint8_t gatt_notify_cb(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
			      const void *data, uint16_t length)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return BT_GATT_ITER_STOP;
	}

	struct at_gatt_subscription *sub =
		CONTAINER_OF(params, struct at_gatt_subscription, params);

	if (!sub->in_use) {
		return BT_GATT_ITER_STOP;
	}

	/* Check if this is a VSP TX notification and VSP mode is active */
	if (slot->vsp_mode_active && sub->svc_idx == slot->vsp_svc_idx &&
	    sub->char_idx == slot->vsp_tx_char_idx && data != NULL && length > 0) {
		/* Forward raw bytes directly to UART (transparent mode) */
		at_uart_send_bytes((const uint8_t *)data, length);
		return BT_GATT_ITER_CONTINUE;
	}

	if (data == NULL) {
		struct gatt_notify_msg msg = {
			.slot_id = slot->id,
			.svc_idx = sub->svc_idx,
			.char_idx = sub->char_idx,
			.type = sub->type,
			.fmt_ascii = sub->fmt_ascii,
			.removed = true,
			.data_len = 0,
		};

		if (k_msgq_put(&gatt_notify_msgq, &msg, K_NO_WAIT) == 0) {
			k_work_submit(&gatt_notify_work);
		}
		sub->in_use = false;
		return BT_GATT_ITER_STOP;
	}

	struct gatt_notify_msg msg = {
		.slot_id = slot->id,
		.svc_idx = sub->svc_idx,
		.char_idx = sub->char_idx,
		.type = sub->type,
		.fmt_ascii = sub->fmt_ascii,
		.removed = false,
		.data_len = MIN(length, (uint16_t)AT_BLE_MAX_NOTIFY_LEN),
	};

	if (msg.data_len > 0) {
		memcpy(msg.data, data, msg.data_len);
	}

	if (k_msgq_put(&gatt_notify_msgq, &msg, K_NO_WAIT) == 0) {
		k_work_submit(&gatt_notify_work);
	}

	return BT_GATT_ITER_CONTINUE;
}

static void gatt_subscribe_status_cb(struct bt_conn *conn, uint8_t err,
				     struct bt_gatt_subscribe_params *params)
{
	if (err == 0) {
		return;
	}

	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return;
	}

	struct at_gatt_subscription *sub =
		CONTAINER_OF(params, struct at_gatt_subscription, params);

	/* Suppress GATTSUB messages in VSP mode */
	if (!slot->is_vsp) {
	char msg[96];
	snprintf(msg, sizeof(msg), "GATTSUB id=%u,svc=%u,char=%u,status=ERROR,err=%u", slot->id,
		 sub->svc_idx, sub->char_idx, err);
	at_uart_send_line(msg);
	}

	sub->in_use = false;
}

static struct conn_slot *conn_slot_find_active(uint8_t slot_id)
{
	if (slot_id >= ARRAY_SIZE(conn_slots)) {
		return NULL;
	}

	if (!conn_slots[slot_id].in_use || conn_slots[slot_id].conn == NULL) {
		return NULL;
	}

	return &conn_slots[slot_id];
}

/* Process GATT read result in work queue context */
static void process_gatt_read_result_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct conn_slot *slot = conn_slot_find_active(gatt_read_result.slot_id);

	if (slot == NULL) {
		return;
	}

	if (gatt_read_result.err != 0) {
		/* Read failed */
		char msg[96];
		snprintf(msg, sizeof(msg), "GATTRD id=%u,status=ERROR,err=%u",
			 gatt_read_result.slot_id, gatt_read_result.err);
		at_uart_send_line(msg);
		slot->read_in_progress = false;
		return;
	}

	if (gatt_read_result.is_complete) {
		/* Read complete - send the accumulated data */
		if (gatt_read_result.data_len > 0) {
			char output[1024]; /* Enough for hex/ASCII data + prefix */
			char *pos = output;
			size_t remaining = sizeof(output);

			pos += snprintf(pos, remaining, "GATTRD id=%u,status=OK,data=",
					gatt_read_result.slot_id);
			remaining -= (pos - output);

			if (gatt_read_result.fmt_ascii) {
				/* Format data as ASCII string in double quotes */
				if (remaining > 1) {
					pos += snprintf(pos, remaining, "\"");
					remaining--;
				}
				/* Copy ASCII data, escaping quotes if needed */
				for (uint16_t i = 0; i < gatt_read_result.data_len && remaining > 1; i++) {
					uint8_t byte = gatt_read_result.data[i];
					if (byte == '"' && remaining > 2) {
						/* Escape quote */
						pos += snprintf(pos, remaining, "\\\"");
						remaining -= 2;
					} else if (byte >= 32 && byte <= 126) {
						/* Printable ASCII character */
						pos += snprintf(pos, remaining, "%c", byte);
						remaining--;
					} else if (remaining > 4) {
						/* Non-printable character - output as \xXX */
						pos += snprintf(pos, remaining, "\\x%02X", byte);
						remaining -= 4;
					} else {
						break;
					}
				}
				if (remaining > 1) {
					pos += snprintf(pos, remaining, "\"");
				}
			} else {
				/* Format data as hex string */
				for (uint16_t i = 0; i < gatt_read_result.data_len && remaining > 2; i++) {
					pos += snprintf(pos, remaining, "%02X", gatt_read_result.data[i]);
					remaining -= 2;
				}
			}

			at_uart_send_line(output);
		} else {
			char msg[96];
			if (gatt_read_result.fmt_ascii) {
				snprintf(msg, sizeof(msg), "GATTRD id=%u,status=OK,data=\"\"",
					 gatt_read_result.slot_id);
			} else {
				snprintf(msg, sizeof(msg), "GATTRD id=%u,status=OK,data=",
					 gatt_read_result.slot_id);
			}
			at_uart_send_line(msg);
		}
		slot->read_in_progress = false;
	}
}

/* Process GATT write result in work queue context */
static void process_gatt_write_result_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct conn_slot *slot = conn_slot_find_active(gatt_write_result.slot_id);

	if (slot == NULL) {
		return;
	}

	/* Suppress GATTWR messages in VSP mode (transparent mode) */
	if (!slot->vsp_mode_active) {
	if (gatt_write_result.err != 0) {
		/* Write failed */
		char msg[96];
			snprintf(msg, sizeof(msg), "GATTWR id=%u,status=ERROR,err=%u",
			 gatt_write_result.slot_id, gatt_write_result.err);
		at_uart_send_line(msg);
	} else {
		/* Write succeeded */
		char msg[96];
			snprintf(msg, sizeof(msg), "GATTWR id=%u,status=OK",
			 gatt_write_result.slot_id);
		at_uart_send_line(msg);
		}
	} else {
		/* In VSP mode, handle write result */
		if (gatt_write_result.err != 0) {
			/* Write failed - clear pending buffer to prevent getting stuck */
			slot->vsp_uart_pending_len = 0;
			slot->vsp_uart_pending_offset = 0;
		} else {
			/* Write succeeded - update offset by the amount that was written */
			slot->vsp_uart_pending_offset += slot->write_length;
			
			/* If we've written all pending data, reset the buffer */
			if (slot->vsp_uart_pending_offset >= slot->vsp_uart_pending_len) {
				slot->vsp_uart_pending_len = 0;
				slot->vsp_uart_pending_offset = 0;
			} else {
				/* Shift remaining data to the beginning of the buffer */
				/* This frees up space at the end so we can read more UART data */
				size_t remaining = slot->vsp_uart_pending_len - slot->vsp_uart_pending_offset;
				memmove(slot->vsp_uart_pending_buffer,
					&slot->vsp_uart_pending_buffer[slot->vsp_uart_pending_offset],
					remaining);
				slot->vsp_uart_pending_len = remaining;
				slot->vsp_uart_pending_offset = 0;
			}
			
			/* Read all available UART data that may have arrived while we were writing */
			/* This ensures we don't miss data that arrived during the write operation */
			/* Keep reading until ring buffer is empty or our buffer is full */
			while (slot->vsp_uart_pending_len < sizeof(slot->vsp_uart_pending_buffer)) {
				size_t available = sizeof(slot->vsp_uart_pending_buffer) - slot->vsp_uart_pending_len;
				size_t new_data = at_uart_get_raw_bytes(
					&slot->vsp_uart_pending_buffer[slot->vsp_uart_pending_len], available);
				if (new_data == 0) {
					/* No more data available in ring buffer */
					break;
				}
				slot->vsp_uart_pending_len += new_data;
			}
		}
	}

	slot->write_in_progress = false;

	/* If in VSP mode and there's more pending data, trigger another write immediately */
	if (slot->vsp_mode_active && slot->vsp_uart_pending_offset < slot->vsp_uart_pending_len) {
		k_work_schedule(&vsp_uart_forward_work, K_NO_WAIT);
	}
}

static void process_gatt_notify_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct gatt_notify_msg msg;

	while (k_msgq_get(&gatt_notify_msgq, &msg, K_NO_WAIT) == 0) {
		if (msg.removed) {
			struct conn_slot *slot = conn_slot_find_active(msg.slot_id);
			/* If VSP mode was active and subscription was removed, exit VSP mode */
			if (slot != NULL && slot->vsp_mode_active &&
			    msg.svc_idx == slot->vsp_svc_idx &&
			    msg.char_idx == slot->vsp_tx_char_idx) {
				slot->vsp_mode_active = false;
				/* Update cached VSP mode state for ISR */
				at_uart_update_vsp_mode_cache(at_ble_is_vsp_mode_active());
				char line[96];
				snprintf(line, sizeof(line), "VSP_MODE_INACTIVE id=%u,reason=unsubscribed",
					 msg.slot_id);
				at_uart_send_line(line);
			} else {
			char line[96];
			snprintf(line, sizeof(line), "GATTN id=%u,svc=%u,char=%u,status=UNSUB",
				 msg.slot_id, msg.svc_idx, msg.char_idx);
			at_uart_send_line(line);
			}
			continue;
		}

		/* Check if this is a VSP TX notification - if so, it was already handled in gatt_notify_cb */
		struct conn_slot *slot = conn_slot_find_active(msg.slot_id);
		if (slot != NULL && slot->vsp_mode_active &&
		    msg.svc_idx == slot->vsp_svc_idx &&
		    msg.char_idx == slot->vsp_tx_char_idx) {
			/* Already forwarded raw bytes in gatt_notify_cb, skip formatting */
			continue;
		}

		char output[1152];
		char *pos = output;
		size_t remaining = sizeof(output);

		pos += snprintf(pos, remaining, "GATTN id=%u,svc=%u,char=%u,type=%s,data=",
				msg.slot_id, msg.svc_idx, msg.char_idx,
				subscription_type_to_string(msg.type));
		remaining = sizeof(output) - (pos - output);

		if (msg.fmt_ascii) {
			if (remaining > 1) {
				*pos++ = '"';
				remaining--;
			}
			for (uint16_t i = 0; i < msg.data_len && remaining > 1; i++) {
				uint8_t byte = msg.data[i];
				if (byte == '"' && remaining > 2) {
					*pos++ = '\\';
					*pos++ = '"';
					remaining -= 2;
				} else if (byte >= 32 && byte <= 126 && byte != '\\') {
					*pos++ = (char)byte;
					remaining--;
				} else if (byte == '\\' && remaining > 2) {
					*pos++ = '\\';
					*pos++ = '\\';
					remaining -= 2;
				} else if (remaining > 4) {
					int written = snprintf(pos, remaining, "\\x%02X", byte);
					pos += written;
					remaining -= written;
				} else {
					break;
				}
			}
			if (remaining > 0) {
				*pos++ = '"';
				remaining--;
			}
			*pos = '\0';
		} else {
			for (uint16_t i = 0; i < msg.data_len && remaining > 2; i++) {
				pos += snprintf(pos, remaining, "%02X", msg.data[i]);
				remaining -= 2;
			}
		}

		at_uart_send_line(output);
	}
}

/* GATT write callback (for write with response) */
static void gatt_write_cb(struct bt_conn *conn, uint8_t err,
			  struct bt_gatt_write_params *params)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return;
	}

	/* Defer UART output to work queue */
	gatt_write_result.slot_id = slot->id;
	gatt_write_result.err = err;
	k_work_submit(&gatt_write_result_work);
}

/* GATT write without response callback */
static void gatt_write_without_response_cb(struct bt_conn *conn, void *user_data)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return;
	}

	/* Defer UART output to work queue (err=0 for success) */
	gatt_write_result.slot_id = slot->id;
	gatt_write_result.err = 0;
	k_work_submit(&gatt_write_result_work);
}

static struct conn_slot *conn_slot_first_active(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(conn_slots); i++) {
		if (conn_slots[i].in_use && conn_slots[i].conn != NULL) {
			return &conn_slots[i];
		}
	}

	return NULL;
}

/* Find the first active connection in VSP mode */
static struct conn_slot *conn_slot_find_vsp_active(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(conn_slots); i++) {
		if (conn_slots[i].in_use && conn_slots[i].conn != NULL &&
		    conn_slots[i].vsp_mode_active) {
			return &conn_slots[i];
		}
	}

	return NULL;
}

/* Parse hex string to bytes */
static int parse_hex_string(const char *hex_str, uint8_t *out, size_t *out_len, size_t max_len)
{
	if (hex_str == NULL || out == NULL || out_len == NULL) {
		return -EINVAL;
	}

	size_t hex_len = strlen(hex_str);
	if (hex_len == 0 || hex_len % 2 != 0) {
		return -EINVAL; /* Hex string must have even number of characters */
	}

	size_t bytes_needed = hex_len / 2;
	if (bytes_needed > max_len) {
		return -ENOSPC; /* Too long */
	}

	for (size_t i = 0; i < hex_len; i += 2) {
		char hex_byte[3] = {hex_str[i], hex_str[i + 1], '\0'};
		char *endptr;
		unsigned long val = strtoul(hex_byte, &endptr, 16);
		if (*endptr != '\0' || val > 0xFF) {
			return -EINVAL; /* Invalid hex character */
		}
		out[i / 2] = (uint8_t)val;
	}

	*out_len = bytes_needed;
	return 0;
}

/* Parse quoted ASCII string to bytes */
static int parse_ascii_string(const char *ascii_str, uint8_t *out, size_t *out_len, size_t max_len)
{
	if (ascii_str == NULL || out == NULL || out_len == NULL) {
		return -EINVAL;
	}

	/* Check for opening quote */
	if (ascii_str[0] != '"') {
		return -EINVAL; /* Must start with quote */
	}

	/* Find closing quote */
	const char *end_quote = strchr(ascii_str + 1, '"');
	if (end_quote == NULL) {
		return -EINVAL; /* No closing quote found */
	}

	/* Extract string between quotes */
	const char *start = ascii_str + 1;
	size_t len = end_quote - start;

	if (len > max_len) {
		return -ENOSPC; /* Too long */
	}

	/* Copy bytes */
	memcpy(out, start, len);
	*out_len = len;
	return 0;
}

/* Clear advertisement or scan response data */
static void adv_clear(bool is_scan_response)
{
	if (is_scan_response) {
		scan_data_count = 0;
		memset(scan_data, 0, sizeof(scan_data));
	} else {
		adv_data_count = 0;
		memset(adv_data, 0, sizeof(adv_data));
	}
}

/* Add element to advertisement or scan response data */
/* Returns index of added element on success, negative on error */
static int adv_add_element(bool is_scan_response, uint8_t type, const uint8_t *data, size_t data_len)
{
	struct adv_element *elements;
	size_t *count;
	size_t max_elements;

	if (is_scan_response) {
		elements = scan_data;
		count = &scan_data_count;
		max_elements = ARRAY_SIZE(scan_data);
	} else {
		elements = adv_data;
		count = &adv_data_count;
		max_elements = ARRAY_SIZE(adv_data);
	}

	/* Check if we have space for another element */
	if (*count >= max_elements) {
		return -ENOSPC;
	}

	/* Check data length */
	if (data_len > AT_BLE_MAX_ADV_ELEMENT_DATA_LEN) {
		return -EINVAL;
	}

	/* Store index before incrementing */
	size_t index = *count;

	/* Add element */
	elements[index].type = type;
	elements[index].data_len = data_len;
	if (data_len > 0 && data != NULL) {
		memcpy(elements[index].data, data, data_len);
	}

	(*count)++;
	return (int)index;
}

static uint16_t gatt_char_range_end(const struct conn_slot *slot, uint16_t service_index,
				    uint16_t char_index)
{
	uint16_t end = slot->services[service_index].end_handle;

	for (uint16_t i = char_index + 1; i < slot->char_count; i++) {
		const struct at_ble_gatt_char *next = &slot->characteristics[i];

		if (next->service_index == service_index) {
			if (next->decl_handle > 0) {
				uint16_t candidate = next->decl_handle - 1;

				if (candidate < end) {
					end = candidate;
				}
			}
			break;
		}
	}

	return end;
}

static void gatt_send_summary(struct conn_slot *slot)
{
	char line[256]; /* Increased size to accommodate props and UUID strings */

	snprintf(line, sizeof(line), "GATT id=%u,status=OK,services=%u,chars=%u,descs=%u",
		 slot->id, slot->service_count, slot->char_count, slot->desc_count);
	at_uart_send_line(line);

	for (uint16_t svc_idx = 0; svc_idx < slot->service_count; svc_idx++) {
		char uuid_str[40];
		uint16_t char_local_idx = 0; /* Per-service characteristic index */

		at_ble_uuid_to_string(&slot->services[svc_idx].uuid, uuid_str, sizeof(uuid_str));
		snprintf(line, sizeof(line), "svc[%u] handles=%u-%u uuid=%s", svc_idx,
			 slot->services[svc_idx].start_handle, slot->services[svc_idx].end_handle,
			 uuid_str);
		at_uart_send_line(line);

		for (uint16_t char_idx = 0; char_idx < slot->char_count; char_idx++) {
			struct at_ble_gatt_char *ch = &slot->characteristics[char_idx];

			if (ch->service_index != svc_idx) {
				continue;
			}

			uint16_t desc_local_idx = 0; /* Per-characteristic descriptor index */
			char props_str[32];

			at_ble_uuid_to_string(&ch->uuid, uuid_str, sizeof(uuid_str));
			format_gatt_props(ch->properties, props_str, sizeof(props_str));
			snprintf(line, sizeof(line),
				 "  char[%u] svc=%u handle=%u value=%u props=0x%02X (%s) uuid=%s",
				 char_local_idx, svc_idx, ch->decl_handle, ch->value_handle,
				 ch->properties, props_str, uuid_str);
			at_uart_send_line(line);

			for (uint16_t desc_idx = 0; desc_idx < slot->desc_count; desc_idx++) {
				struct at_ble_gatt_desc *desc = &slot->descriptors[desc_idx];

				if (desc->char_index != char_idx || desc->service_index != svc_idx) {
					continue;
				}

				at_ble_uuid_to_string(&desc->uuid, uuid_str, sizeof(uuid_str));
				snprintf(line, sizeof(line),
					 "    desc[%u] svc=%u char=%u handle=%u uuid=%s",
					 desc_local_idx, svc_idx, char_local_idx,
					 desc->handle, uuid_str);
				at_uart_send_line(line);
				desc_local_idx++;
			}
			char_local_idx++;
		}
	}
	at_uart_send_line("ENDGATT");
}

/* Process GATT server write event in work queue context */
static void process_gatt_server_write_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct gatt_server_write_msg msg;

	while (k_msgq_get(&gatt_server_write_msgq, &msg, K_NO_WAIT) == 0) {
		/* Format data as hex */
		char data_hex[1025]; /* Max 512 bytes * 2 + 1 */
		size_t data_pos = 0;
		for (uint16_t i = 0; i < msg.data_len && data_pos < sizeof(data_hex) - 1; i++) {
			data_pos += snprintf(data_hex + data_pos, sizeof(data_hex) - data_pos,
					     "%02X", msg.data[i]);
		}
		data_hex[data_pos] = '\0';

		/* Send GATTSWR event */
		char msg_buf[1152]; /* Large enough for max data */
		const char *wr_type = msg.is_write_without_response ? "wrc" : "wrr";
		if (msg.has_desc) {
			snprintf(msg_buf, sizeof(msg_buf),
				 "GATTSWR id=%u,svc=%u,char=%u,desc=%u,wr=%s,data=%s",
				 msg.slot_id, msg.svc_idx, msg.char_idx, msg.desc_idx,
				 wr_type, data_hex);
		} else {
			snprintf(msg_buf, sizeof(msg_buf),
				 "GATTSWR id=%u,svc=%u,char=%u,wr=%s,data=%s",
				 msg.slot_id, msg.svc_idx, msg.char_idx, wr_type, data_hex);
		}
		at_uart_send_line(msg_buf);
	}
}

/* Process GATT server read event in work queue context */
static void process_gatt_server_read_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct gatt_server_read_msg msg;

	while (k_msgq_get(&gatt_server_read_msgq, &msg, K_NO_WAIT) == 0) {
		/* Format data as hex */
		char data_hex[1025]; /* Max 512 bytes * 2 + 1 */
		size_t data_pos = 0;
		for (uint16_t i = 0; i < msg.data_len && data_pos < sizeof(data_hex) - 1; i++) {
			data_pos += snprintf(data_hex + data_pos, sizeof(data_hex) - data_pos,
					     "%02X", msg.data[i]);
		}
		data_hex[data_pos] = '\0';

		/* Send GATTSRD event */
		char msg_buf[1152]; /* Large enough for max data */
		if (msg.has_desc) {
			snprintf(msg_buf, sizeof(msg_buf),
				 "GATTSRD id=%u,svc=%u,char=%u,desc=%u,data=%s",
				 msg.slot_id, msg.svc_idx, msg.char_idx, msg.desc_idx, data_hex);
		} else {
			snprintf(msg_buf, sizeof(msg_buf),
				 "GATTSRD id=%u,svc=%u,char=%u,data=%s",
				 msg.slot_id, msg.svc_idx, msg.char_idx, data_hex);
		}
		at_uart_send_line(msg_buf);
	}
}

/* Process GATT server subscription notification event in work queue context */
static void process_gatt_server_sub_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct gatt_server_sub_msg msg;

	while (k_msgq_get(&gatt_server_sub_msgq, &msg, K_NO_WAIT) == 0) {
		/* Format subscription type string */
		const char *type_str;
		if (msg.type == 0) {
			type_str = "none";
		} else if (msg.type == 1) {
			type_str = "not";
		} else if (msg.type == 2) {
			type_str = "ind";
		} else {
			type_str = "unknown";
		}

		/* Send GATTSN event */
		char msg_buf[128];
		const char *action = msg.subscribed ? "sub" : "unsub";
		snprintf(msg_buf, sizeof(msg_buf),
			 "GATTSN id=%u,svc=%u,char=%u,action=%s,type=%s",
			 msg.slot_id, msg.svc_idx, msg.char_idx, action, type_str);
		at_uart_send_line(msg_buf);
	}
}

static void gatt_discovery_complete(struct conn_slot *slot, int err)
{
	slot->gatt_discovery_in_progress = false;
	slot->gatt_stage = AT_BLE_GATT_STAGE_IDLE;

	if (err) {
		char msg[96];

		snprintf(msg, sizeof(msg), "GATT id=%u,status=ERROR,err=%d", slot->id, err);
		at_uart_send_line(msg);
		gatt_cache_clear(slot);
		return;
	}

	slot->gatt_discovery_done = true;
	
	/* Suppress GATT discovery output for VSP connections (only show errors) */
	if (!slot->is_vsp) {
	gatt_send_summary(slot);
	}

	/* For VSP connections, defer service and characteristic check to work queue */
	/* This avoids doing heavy processing in the BLE callback context */
	if (slot->is_vsp) {
		vsp_svc_check_slot_id = slot->id;
		k_work_submit(&vsp_svc_check_work);
	}
}

static int gatt_start_descriptor_discovery(struct conn_slot *slot);
static int gatt_start_characteristic_discovery(struct conn_slot *slot);
static uint8_t gatt_discover_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				struct bt_gatt_discover_params *params);

static int gatt_start_descriptor_discovery(struct conn_slot *slot)
{
	if (slot->service_count == 0 || slot->char_count == 0) {
		return 1;
	}

	while (slot->current_desc_service_index < slot->service_count) {
		while (slot->current_desc_char_index < slot->char_count) {
			struct at_ble_gatt_char *ch =
				&slot->characteristics[slot->current_desc_char_index];

			if (ch->service_index != slot->current_desc_service_index) {
				slot->current_desc_char_index++;
				continue;
			}

			uint16_t start = ch->value_handle + 1U;
			uint16_t end = gatt_char_range_end(slot, slot->current_desc_service_index,
							   slot->current_desc_char_index);

			if (start > end) {
				slot->current_desc_char_index++;
				continue;
			}

			slot->pending_desc_char_index = slot->current_desc_char_index;
			slot->discover_params.start_handle = start;
			slot->discover_params.end_handle = end;
			slot->discover_params.type = BT_GATT_DISCOVER_DESCRIPTOR;
			slot->discover_params.uuid = NULL;
			slot->discover_params.func = gatt_discover_cb;
			slot->gatt_stage = AT_BLE_GATT_STAGE_DESCRIPTORS;

			return bt_gatt_discover(slot->conn, &slot->discover_params);
		}

		slot->current_desc_service_index++;
		slot->current_desc_char_index = 0;
	}

	return 1;
}

static int gatt_start_characteristic_discovery(struct conn_slot *slot)
{
	while (slot->current_service_index < slot->service_count) {
		struct at_ble_gatt_service *svc = &slot->services[slot->current_service_index];

		slot->discover_params.start_handle = svc->start_handle;
		slot->discover_params.end_handle = svc->end_handle;
		slot->discover_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;
		slot->discover_params.uuid = NULL;
		slot->discover_params.func = gatt_discover_cb;
		slot->gatt_stage = AT_BLE_GATT_STAGE_CHARACTERISTICS;

		return bt_gatt_discover(slot->conn, &slot->discover_params);
	}

	return 1;
}

static uint8_t gatt_discover_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				struct bt_gatt_discover_params *params)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return BT_GATT_ITER_STOP;
	}

	switch (slot->gatt_stage) {
	case AT_BLE_GATT_STAGE_SERVICES:
		if (attr == NULL) {
			slot->current_service_index = 0;
			slot->current_char_index = slot->char_count;
			slot->current_desc_service_index = 0;
			slot->current_desc_char_index = 0;
			int err = gatt_start_characteristic_discovery(slot);

			if (err == 0) {
				return BT_GATT_ITER_STOP;
			} else if (err == 1) {
				err = gatt_start_descriptor_discovery(slot);
				if (err == 0) {
					return BT_GATT_ITER_STOP;
				} else if (err == 1) {
					gatt_discovery_complete(slot, 0);
				} else {
					gatt_discovery_complete(slot, err);
				}
				return BT_GATT_ITER_STOP;
			}

			gatt_discovery_complete(slot, err);
			return BT_GATT_ITER_STOP;
		}

		if (slot->service_count >= AT_BLE_MAX_GATT_SERVICES) {
			gatt_discovery_complete(slot, -ENOMEM);
			return BT_GATT_ITER_STOP;
		}

		const struct bt_gatt_service_val *value = attr->user_data;
		struct at_ble_gatt_service *svc = &slot->services[slot->service_count++];

		svc->start_handle = attr->handle;
		svc->end_handle = value->end_handle;
		at_ble_uuid_copy(&svc->uuid, value->uuid);
		return BT_GATT_ITER_CONTINUE;

	case AT_BLE_GATT_STAGE_CHARACTERISTICS:
		if (attr == NULL) {
			slot->current_service_index++;
			int err = gatt_start_characteristic_discovery(slot);

			if (err == 0) {
				return BT_GATT_ITER_STOP;
			} else if (err == 1) {
				slot->current_desc_service_index = 0;
				slot->current_desc_char_index = 0;
				err = gatt_start_descriptor_discovery(slot);

				if (err == 0) {
					return BT_GATT_ITER_STOP;
				} else if (err == 1) {
					gatt_discovery_complete(slot, 0);
				} else {
					gatt_discovery_complete(slot, err);
				}
				return BT_GATT_ITER_STOP;
			}

			gatt_discovery_complete(slot, err);
			return BT_GATT_ITER_STOP;
		}

		if (slot->char_count >= AT_BLE_MAX_GATT_CHARACTERISTICS) {
			gatt_discovery_complete(slot, -ENOMEM);
			return BT_GATT_ITER_STOP;
		}

		const struct bt_gatt_chrc *chrc = attr->user_data;
		struct at_ble_gatt_char *ch = &slot->characteristics[slot->char_count++];

		ch->decl_handle = attr->handle;
		ch->value_handle = chrc->value_handle;
		ch->properties = chrc->properties;
		ch->service_index = slot->current_service_index;
		at_ble_uuid_copy(&ch->uuid, chrc->uuid);
		return BT_GATT_ITER_CONTINUE;

	case AT_BLE_GATT_STAGE_DESCRIPTORS:
		if (attr == NULL) {
			slot->current_desc_char_index++;
			int err = gatt_start_descriptor_discovery(slot);

			if (err == 0) {
				return BT_GATT_ITER_STOP;
			} else if (err == 1) {
				gatt_discovery_complete(slot, 0);
			} else {
				gatt_discovery_complete(slot, err);
			}
			return BT_GATT_ITER_STOP;
		}

		if (slot->desc_count >= AT_BLE_MAX_GATT_DESCRIPTORS) {
			gatt_discovery_complete(slot, -ENOMEM);
			return BT_GATT_ITER_STOP;
		}

		struct at_ble_gatt_desc *desc = &slot->descriptors[slot->desc_count++];

		desc->handle = attr->handle;
		desc->service_index = slot->current_desc_service_index;
		desc->char_index = slot->pending_desc_char_index;
		at_ble_uuid_copy(&desc->uuid, attr->uuid);
		return BT_GATT_ITER_CONTINUE;

	default:
		return BT_GATT_ITER_STOP;
	}
}

/* Connection callback */
static void connected(struct bt_conn *conn, uint8_t err)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	/* If slot doesn't exist, this is an incoming connection (peripheral role) */
	/* Allocate a slot and populate it with the remote address */
	if (slot == NULL) {
		uint8_t slot_id;
		slot = conn_slot_alloc(&slot_id);
		if (slot == NULL) {
			/* No free slots - connection cannot be tracked */
		return;
		}

		/* Get remote address from connection */
		const bt_addr_le_t *remote_addr = bt_conn_get_dst(conn);
		if (remote_addr != NULL) {
			memcpy(slot->mac, remote_addr->a.val, 6);
			slot->addr_type = remote_addr->type;
		} else {
			/* Fallback: zero MAC if we can't get it */
			memset(slot->mac, 0, 6);
			slot->addr_type = 0;
		}

		/* Set connection pointer */
		slot->conn = conn;
		slot->pending = false; /* Not pending since connection already established */
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	if (err) {
		char error_msg[96];
		snprintf(error_msg, sizeof(error_msg),
			 "Could not connect to %s (id=%u,err=%d)", mac_str, slot->id, err);
		at_uart_send_line(error_msg);
		conn_slot_reset(slot);
		return;
	}

	slot->pending = false;
	slot->in_use = true;
	if (bt_hci_get_conn_handle(conn, &slot->handle) != 0) {
		slot->handle = AT_BLE_INVALID_HANDLE;
	}

	/* Update connection count for GPIO indicator */
	active_connection_count++;
	update_gpio_conn_indicator();

	char ok_msg[96];
	snprintf(ok_msg, sizeof(ok_msg), "CONNECTED id=%u,mac=%s", slot->id, mac_str);
	at_uart_send_line(ok_msg);

	/* If this is a VSP connection (central role), automatically request MTU exchange, data length extension, and query GATT table */
	if (slot->is_vsp) {
		at_ble_req_mtu(slot->id);
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
		/* Request data length extension for VSP connections to maximize throughput */
		/* BLE 5.0+ supports up to 251 bytes per packet (vs default 27 bytes) */
		/* Note: Both central and peripheral must request DLE to get bidirectional 251 bytes */
		/* Defer DLE request to allow connection to stabilize at Link Layer */
		/* Use a short delay (100ms) to ensure connection is ready for Link Layer operations */
		vsp_dle_request_slot_id = slot->id;
		k_work_schedule(&vsp_dle_request_work, K_MSEC(100));
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
		/* Defer GATT query to allow connection to stabilize */
		/* Use a short delay (200ms) to ensure connection is ready for GATT operations */
		vsp_gatt_query_slot_id = slot->id;
		k_work_schedule(&vsp_gatt_query_work, K_MSEC(200));
	}

	/* If VSP peripheral mode is enabled, also request DLE for incoming connections */
	/* This ensures bidirectional DLE negotiation (both TX and RX directions) */
	/* The central will request DLE, and the peripheral should also request it */
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
	if (vsp_periph.setting_enabled) {
		/* Request data length extension for VSP peripheral connections */
		/* Both devices need to request DLE to negotiate both directions to 251 bytes */
		at_ble_req_dle(slot->id);
	}
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
}

/* Disconnection callback */
static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return;
	}

	/* Cancel any pending MTU exchange */
	if (slot->mtu_exchange_in_progress) {
		slot->mtu_exchange_in_progress = false;
		memset(&slot->exchange_params, 0, sizeof(slot->exchange_params));
	}

	/* Cancel any pending VSP GATT query, DLE request, and service check if this was a VSP connection */
	if (slot->is_vsp) {
		k_work_cancel_delayable(&vsp_gatt_query_work);
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
		k_work_cancel_delayable(&vsp_dle_request_work);
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
		k_work_cancel(&vsp_svc_check_work);
	}

	/* Exit VSP mode if it was active */
	if (slot->vsp_mode_active) {
		k_work_cancel_delayable(&vsp_uart_forward_work);
		slot->vsp_mode_active = false;
		/* Update cached VSP mode state for ISR */
		at_uart_update_vsp_mode_cache(at_ble_is_vsp_mode_active());
		char vsp_msg[96];
		snprintf(vsp_msg, sizeof(vsp_msg), "VSP_MODE_INACTIVE id=%u,reason=disconnected",
			 slot->id);
		at_uart_send_line(vsp_msg);
	}

	char msg[64];
	snprintf(msg, sizeof(msg), "DISCONNECTED id=%u,reason=0x%02X", slot->id, reason);
	at_uart_send_line(msg);

	if (slot->gatt_discovery_in_progress) {
		gatt_discovery_complete(slot, -ECONNABORTED);
	}

	/* Clean up CCCD cfg entries for this connection before resetting the slot */
	gatt_server_cleanup_ccc_for_conn(conn);

	/* Clear peripheral VSP binding if this connection owned it */
	if (vsp_periph.conn == conn) {
		vsp_periph_clear_active_connection();
	}

	/* Update connection count for GPIO indicator */
	if (slot->in_use) {
		if (active_connection_count > 0) {
			active_connection_count--;
		}
		update_gpio_conn_indicator();
	}

	/* Save VSP flag before resetting slot (conn_slot_reset clears it) */
	bool was_vsp = slot->is_vsp;

	conn_slot_reset(slot);

	/* If we host VSP as a peripheral and autostart is enabled, restart advertising */
	if (vsp_periph.setting_enabled) {
		vsp_adv_restart_attempts = 0;
		k_work_schedule(&vsp_adv_restart_work, K_MSEC(250));
	}

	/* If adv_autostart is enabled, restart advertising after disconnect (with delay to allow stack cleanup) */
	k_work_schedule(&adv_autostart_restart_work, K_MSEC(250));

	/* If this was a VSP connection and autoconnect is configured, restart autoconnect scanning */
	if (was_vsp) {
		char vsp_autoconnect_str[64];
		int ret = at_settings_get_string("vsp_autoconnect", vsp_autoconnect_str, sizeof(vsp_autoconnect_str));
		if (ret >= 0 && strcasecmp(vsp_autoconnect_str, "n") != 0) {
			/* Check if VSP disconnect GPIO is active - if so, inhibit autoconnect */
			/* Note: If GPIO was active and disabled autoconnect, the GPIO interrupt handler
			 * will re-enable it when GPIO goes inactive */
			if (!at_ble_is_vsp_discon_gpio_active() && !vsp_discon_cfg.autoconnect_was_disabled) {
				/* Autoconnect is still configured, GPIO is not active, and wasn't disabled by GPIO */
				/* Re-apply it to restart scanning */
				at_ble_apply_vsp_autoconnect();
			}
		}
	}
}

#if defined(CONFIG_BT_USER_PHY_UPDATE)
/* Helper function to convert PHY value to text */
static const char *phy_to_string(uint8_t phy)
{
	switch (phy) {
	case BT_GAP_LE_PHY_1M:
		return "1mphy";
	case BT_GAP_LE_PHY_2M:
		return "2mphy";
	case BT_GAP_LE_PHY_CODED:
		return "lecoded";
	default:
		return "unknown";
	}
}

/* PHY updated callback */
static void le_phy_updated(struct bt_conn *conn, struct bt_conn_le_phy_info *info)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL) {
		return;
	}

	/* Suppress PHY_CHANGED output for VSP connections (only show errors) */
	/* If we are hosting VSP (peripheral) or in VSP central mode, skip */
	if (slot->is_vsp || vsp_periph.setting_enabled) {
		return;
	}

	char msg[80];
	snprintf(msg, sizeof(msg), "PHY_CHANGED id=%u,tx_phy=%s,rx_phy=%s",
		 slot->id, phy_to_string(info->tx_phy), phy_to_string(info->rx_phy));
	at_uart_send_line(msg);
}
#endif /* CONFIG_BT_USER_PHY_UPDATE */

#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
/* Data length updated callback */
static void le_data_len_updated(struct bt_conn *conn, struct bt_conn_le_data_len_info *info)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);

	if (slot == NULL || info == NULL) {
		return;
	}

	/* Always send DLE_CHANGED event to help debug DLE negotiation */
	/* Note: tx_max_len is what THIS device can transmit (peer's RX capability) */
	/*       rx_max_len is what THIS device can receive (peer's TX capability) */
	/* So if central requests DLE: central TX=251 means peripheral RX=251 */
	/*     But central RX=27 means peripheral TX=27 (peripheral didn't request or support higher) */
	char msg[80];
	snprintf(msg, sizeof(msg), "DLE_CHANGED id=%u,tx_len=%u,rx_len=%u",
		 slot->id, info->tx_max_len, info->rx_max_len);
	at_uart_send_line(msg);
}
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */

/* Security changed callback */
static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	if (err == 0) {
		/* Security level changed successfully */
		char msg[96];
		snprintf(msg, sizeof(msg), "PAIRING_SECURITY_CHANGED id=%u,mac=%s,level=%u",
			 slot->id, mac_str, level);
		at_uart_send_line(msg);
	} else {
		/* Security change failed */
		char msg[96];
		snprintf(msg, sizeof(msg), "PAIRING_SECURITY_CHANGED id=%u,mac=%s,level=%u,err=%u",
			 slot->id, mac_str, level, err);
		at_uart_send_line(msg);
	}
}

/* Authentication callbacks */
static void auth_cancel(struct bt_conn *conn)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	char msg[64];
	snprintf(msg, sizeof(msg), "PAIRING_CANCELLED id=%u,mac=%s", slot->id, mac_str);
	at_uart_send_line(msg);
}

static void pairing_confirm(struct bt_conn *conn)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];
	char iocap_str[128];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	/* Check if justworks is the ONLY method enabled in iocap setting */
	int ret = at_settings_get_string("iocap", iocap_str, sizeof(iocap_str));
	bool auto_confirm = false;

	if (ret >= 0 && strlen(iocap_str) > 0) {
		/* Check if "justworks" is in the iocap string */
		bool has_justworks = iocap_has_method(iocap_str, "justworks");
		
		if (has_justworks) {
			/* Only auto-confirm if justworks is the ONLY method enabled */
			/* Check if any other methods are also enabled */
			bool has_other_methods = (iocap_has_method(iocap_str, "passkey_entry") ||
						  iocap_has_method(iocap_str, "passkey_display") ||
						  iocap_has_method(iocap_str, "passkey_compare") ||
						  iocap_has_method(iocap_str, "out-of-band"));
			
			/* Auto-confirm only if justworks is enabled and no other methods */
			auto_confirm = !has_other_methods;
		}
	} else {
		/* Default: auto-confirm just works if iocap not set */
		auto_confirm = true;
	}

	if (auto_confirm) {
		/* Auto-confirm just works pairing */
		bt_conn_auth_pairing_confirm(conn);
	} else {
		/* Wait for user confirmation */
		slot->pending_pairing_method = AT_PAIRING_METHOD_JUSTWORKS;
	}

	char msg[64];
	snprintf(msg, sizeof(msg), "PAIRING_CONFIRM id=%u,mac=%s", slot->id, mac_str);
	at_uart_send_line(msg);
}

static void passkey_display(struct bt_conn *conn, unsigned int passkey)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	slot->pending_pairing_method = AT_PAIRING_METHOD_PASSKEY_DISPLAY;
	slot->pending_pairing_passkey = passkey;

	char msg[96];
	snprintf(msg, sizeof(msg), "PAIRING_PASSKEY_DISPLAY id=%u,mac=%s,passkey=%06u", slot->id,
		 mac_str, passkey);
	at_uart_send_line(msg);
}

static void passkey_entry(struct bt_conn *conn)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	slot->pending_pairing_method = AT_PAIRING_METHOD_PASSKEY_ENTRY;
	slot->pending_pairing_passkey = 0;

	char msg[64];
	snprintf(msg, sizeof(msg), "PAIRING_PASSKEY_ENTRY id=%u,mac=%s", slot->id, mac_str);
	at_uart_send_line(msg);
}

static void passkey_confirm(struct bt_conn *conn, unsigned int passkey)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	slot->pending_pairing_method = AT_PAIRING_METHOD_PASSKEY_CONFIRM;
	slot->pending_pairing_passkey = passkey;

	char msg[96];
	snprintf(msg, sizeof(msg), "PAIRING_PASSKEY_CONFIRM id=%u,mac=%s,passkey=%06u", slot->id,
		 mac_str, passkey);
	at_uart_send_line(msg);
}

static void oob_data_request(struct bt_conn *conn, struct bt_conn_oob_info *info)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	slot->pending_pairing_method = AT_PAIRING_METHOD_OOB;
	slot->pending_pairing_passkey = 0;
	slot->pending_pairing_oob_local_set = false;
	slot->pending_pairing_oob_remote_set = false;

	char msg[128];
	if (info->type == BT_CONN_OOB_LE_SC) {
		if (info->lesc.oob_config == BT_CONN_OOB_LOCAL_ONLY) {
			snprintf(msg, sizeof(msg), "PAIRING_OOB_REQUEST id=%u,mac=%s,oob_type=local",
				 slot->id, mac_str);
		} else if (info->lesc.oob_config == BT_CONN_OOB_REMOTE_ONLY) {
			snprintf(msg, sizeof(msg), "PAIRING_OOB_REQUEST id=%u,mac=%s,oob_type=remote",
				 slot->id, mac_str);
		} else {
			snprintf(msg, sizeof(msg), "PAIRING_OOB_REQUEST id=%u,mac=%s,oob_type=both",
				 slot->id, mac_str);
		}
	} else {
		snprintf(msg, sizeof(msg), "PAIRING_OOB_REQUEST id=%u,mac=%s", slot->id, mac_str);
	}
	at_uart_send_line(msg);
}

/* Pairing information callbacks */
static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	char msg[96];
	snprintf(msg, sizeof(msg), "PAIRING_COMPLETE id=%u,mac=%s,bonded=%s", slot->id, mac_str,
		 bonded ? "yes" : "no");
	at_uart_send_line(msg);
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	char mac_str[13];

	if (slot == NULL) {
		return;
	}

	format_mac_string(slot->mac, mac_str, sizeof(mac_str));

	char msg[96];
	snprintf(msg, sizeof(msg), "PAIRING_FAILED id=%u,mac=%s,reason=%u", slot->id, mac_str,
		 reason);
	at_uart_send_line(msg);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
#if defined(CONFIG_BT_USER_PHY_UPDATE)
	.le_phy_updated = le_phy_updated,
#endif /* CONFIG_BT_USER_PHY_UPDATE */
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
	.le_data_len_updated = le_data_len_updated,
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
};

int at_ble_disconnect(uint8_t slot_id)
{
	struct conn_slot *slot;

	if (slot_id == AT_BLE_CONN_INDEX_ANY) {
		slot = conn_slot_first_active();
	} else {
		slot = conn_slot_find_active(slot_id);
	}

	if (slot == NULL) {
		return -ENOTCONN;
	}

	return bt_conn_disconnect(slot->conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
}

int at_ble_disconnect_vsp(void)
{
	struct conn_slot *slot = conn_slot_find_vsp_active();

	if (slot != NULL) {
		return bt_conn_disconnect(slot->conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}

	if (vsp_periph.active && vsp_periph.conn != NULL) {
		return bt_conn_disconnect(vsp_periph.conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}

	return -ENOTCONN;
}

int at_ble_pairing_start(uint8_t slot_id, bt_security_t level)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL || slot->conn == NULL) {
		return -ENOTCONN;
	}

	/* Validate that the requested security level is compatible with current iocap setting */
	if (!is_security_level_compatible(level)) {
		return -EINVAL;
	}

	/* Request the specified security level - this will trigger pairing if not already paired */
	int err = bt_conn_set_security(slot->conn, level);

	return err;
}

int at_ble_pairing_respond(uint8_t slot_id, const char *action, unsigned int passkey,
			   const uint8_t *oob_local, const uint8_t *oob_remote)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL || slot->conn == NULL) {
		return -ENOTCONN;
	}

	if (slot->pending_pairing_method == AT_PAIRING_METHOD_NONE) {
		return -EINVAL; /* No pending pairing */
	}

	struct bt_conn *conn = slot->conn;
	int err;

	switch (slot->pending_pairing_method) {
	case AT_PAIRING_METHOD_JUSTWORKS:
		if (strcmp(action, "accept") == 0) {
			err = bt_conn_auth_pairing_confirm(conn);
		} else if (strcmp(action, "reject") == 0) {
			err = bt_conn_auth_cancel(conn);
		} else {
			return -EINVAL;
		}
		break;

	case AT_PAIRING_METHOD_PASSKEY_ENTRY:
		if (strcmp(action, "passkey") == 0) {
			if (passkey > 999999) {
				return -ERANGE;
			}
			err = bt_conn_auth_passkey_entry(conn, passkey);
		} else {
			return -EINVAL;
		}
		break;

	case AT_PAIRING_METHOD_PASSKEY_DISPLAY:
		if (strcmp(action, "confirm") == 0 || strcmp(action, "accept") == 0) {
			err = bt_conn_auth_passkey_confirm(conn);
		} else if (strcmp(action, "reject") == 0) {
			err = bt_conn_auth_cancel(conn);
		} else {
			return -EINVAL;
		}
		break;

	case AT_PAIRING_METHOD_PASSKEY_CONFIRM:
		if (strcmp(action, "confirm") == 0 || strcmp(action, "accept") == 0) {
			err = bt_conn_auth_passkey_confirm(conn);
		} else if (strcmp(action, "reject") == 0) {
			err = bt_conn_auth_cancel(conn);
		} else {
			return -EINVAL;
		}
		break;

	case AT_PAIRING_METHOD_OOB:
		if (strcmp(action, "oob") == 0) {
			struct bt_le_oob_sc_data local_oob;
			struct bt_le_oob_sc_data remote_oob;
			const struct bt_le_oob_sc_data *local_ptr = NULL;
			const struct bt_le_oob_sc_data *remote_ptr = NULL;

			if (oob_local != NULL) {
				memcpy(local_oob.r, oob_local, 16);
				local_ptr = &local_oob;
			}

			if (oob_remote != NULL) {
				memcpy(remote_oob.r, oob_remote, 16);
				remote_ptr = &remote_oob;
			}

			err = bt_le_oob_set_sc_data(conn, local_ptr, remote_ptr);
		} else {
			return -EINVAL;
		}
		break;

	default:
		return -EINVAL;
	}

	if (err) {
		return err;
	}

	/* Clear pending pairing state after successful response */
	slot->pending_pairing_method = AT_PAIRING_METHOD_NONE;
	slot->pending_pairing_passkey = 0;
	slot->pending_pairing_oob_local_set = false;
	slot->pending_pairing_oob_remote_set = false;

	return 0;
}

/* Data structure for pairing query bond check */
struct pairing_query_bond_data {
	const bt_addr_le_t *target_addr;
	bool found;
};

/* Callback for bt_foreach_bond to check if a bond exists for pairing query */
static void pairing_query_bond_callback(const struct bt_bond_info *info, void *user_data)
{
	struct pairing_query_bond_data *data = (struct pairing_query_bond_data *)user_data;
	if (bt_addr_le_cmp(&info->addr, data->target_addr) == 0) {
		data->found = true;
	}
}

int at_ble_pairing_query(uint8_t slot_id, bt_security_t *out_level, bool *out_bonded)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL || slot->conn == NULL) {
		return -ENOTCONN;
	}

	/* Get current security level */
	bt_security_t level = bt_conn_get_security(slot->conn);
	if (out_level != NULL) {
		*out_level = level;
	}

	/* Check if connection is bonded by querying the bond database */
	bool bonded = false;
#if defined(CONFIG_BT_BONDABLE)
	const bt_addr_le_t *addr = bt_conn_get_dst(slot->conn);
	if (addr != NULL) {
		struct pairing_query_bond_data query_data = {
			.target_addr = addr,
			.found = false,
		};
		bt_foreach_bond(BT_ID_DEFAULT, pairing_query_bond_callback, &query_data);
		bonded = query_data.found;
	}
#endif
	if (out_bonded != NULL) {
		*out_bonded = bonded;
	}

	return 0;
}

int at_ble_connect(const uint8_t *mac_addr, uint8_t phy, uint8_t addr_type)
{
	int err;
	bt_addr_le_t addr;
	int32_t slave_latency;
	int32_t scan_interval, scan_window;
	int32_t scan_interval_coded, scan_window_coded;
	int ret;

	if (mac_addr == NULL) {
		return -EINVAL;
	}

	/* Reserve a slot for this connection attempt */
	uint8_t slot_id;
	struct conn_slot *slot = conn_slot_alloc(&slot_id);

	if (slot == NULL) {
		at_uart_send_line("Could not initiate connection (no free slots)");
		return 0;
	}

	memcpy(slot->mac, mac_addr, sizeof(slot->mac));
	slot->addr_type = addr_type;
	slot->phy = phy;
	slot->conn = NULL;

	/* Copy MAC address bytes for bt_addr_le_t */
	for (int i = 0; i < 6; i++) {
		addr.a.val[i] = mac_addr[i];
	}
	addr.type = addr_type;

	/* Stop active scanning before initiating a connection */
	if (scanning_active) {
		int scan_stop_err = at_ble_scan_stop();
		if (scan_stop_err < 0 && scan_stop_err != -EALREADY) {
			conn_slot_reset(slot);
			return scan_stop_err;
		}
	}

	/* Load slave latency from settings */
	ret = at_settings_get("slave_latency", &slave_latency);
	if (ret < 0) {
		/* Fall back to default if settings not available */
		slave_latency = 0;
	}

	/* Load supervision timeout from settings */
	int32_t sup_timeout;
	ret = at_settings_get("sup_timeout", &sup_timeout);
	if (ret < 0) {
		/* Fall back to default if settings not available (4000ms = 400 in units of 10ms) */
		sup_timeout = 400;
	}

	/* Load connection interval min and max from settings */
	int32_t conn_int_min, conn_int_max;
	ret = at_settings_get("conn_int_min", &conn_int_min);
	if (ret < 0) {
		/* Fall back to default if settings not available (30ms = 24 in units of 1.25ms) */
		conn_int_min = BT_GAP_INIT_CONN_INT_MIN;
	}
	ret = at_settings_get("conn_int_max", &conn_int_max);
	if (ret < 0) {
		/* Fall back to default if settings not available (50ms = 40 in units of 1.25ms) */
		conn_int_max = BT_GAP_INIT_CONN_INT_MAX;
	}

	/* Create connection parameters with PHY */
	/* Load scan interval and window from settings */

	ret = at_settings_get("scan_interval", &scan_interval);
	if (ret < 0) {
		/* Fall back to default if settings not available */
		scan_interval = BT_GAP_SCAN_FAST_INTERVAL;
	}

	ret = at_settings_get("scan_window", &scan_window);
	if (ret < 0) {
		/* Fall back to default if settings not available */
		scan_window = BT_GAP_SCAN_FAST_WINDOW;
	}

	ret = at_settings_get("scan_interval_coded", &scan_interval_coded);
	if (ret < 0) {
		/* Fall back to default if settings not available */
		scan_interval_coded = BT_GAP_SCAN_FAST_INTERVAL;
	}

	ret = at_settings_get("scan_window_coded", &scan_window_coded);
	if (ret < 0) {
		/* Fall back to default if settings not available */
		scan_window_coded = BT_GAP_SCAN_FAST_WINDOW;
	}

	/* Load connection timeout from settings */
	int32_t conn_timeout_sec;
	ret = at_settings_get("conn_timeout", &conn_timeout_sec);
	if (ret < 0) {
		/* Fall back to default if settings not available (30 seconds) */
		conn_timeout_sec = 30;
	}
	/* Convert seconds to units of 10ms for create_param.timeout */
	uint16_t conn_timeout_10ms = (uint16_t)(conn_timeout_sec * 100);

	struct bt_le_conn_param conn_param = {
		.interval_min = (uint16_t)conn_int_min, /* Connection interval min (in units of 1.25ms) */
		.interval_max = (uint16_t)conn_int_max, /* Connection interval max (in units of 1.25ms) */
		.latency = (uint16_t)slave_latency,
		.timeout = (uint16_t)sup_timeout, /* Supervision timeout (in units of 10ms) */
	};

	struct bt_conn_le_create_param create_param = {
		.options = 0,
		.interval = (uint16_t)scan_interval,
		.window = (uint16_t)scan_window,
		.interval_coded = (uint16_t)scan_interval_coded,
		.window_coded = (uint16_t)scan_window_coded,
		.timeout = conn_timeout_10ms, /* Connection timeout (in units of 10ms) */
	};

	/* Set PHY option */
	if (phy == BT_GAP_LE_PHY_CODED) {
		create_param.options |= BT_CONN_LE_OPT_CODED;
	}

	/* Create connection (asynchronous - callback will handle result) */
	err = bt_conn_le_create(&addr, &create_param, &conn_param, &slot->conn);
	if (err) {
		/* Immediate error (e.g., invalid parameters) - send error message */
		char mac_str[13];
		char error_msg[96];

		format_mac_string(slot->mac, mac_str, sizeof(mac_str));
		snprintf(error_msg, sizeof(error_msg),
			 "Could not initiate connection to %s (id=%u err=%d)", mac_str, slot->id,
			 err);
		at_uart_send_line(error_msg);
		conn_slot_reset(slot);
		/* Still return 0 to indicate command was properly formatted */
		return 0;
	}

	/* Connection attempt started - return success immediately */
	return 0;
}

int at_ble_gattwrite(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx, uint16_t desc_idx,
		     bool desc_idx_valid, const uint8_t *data, uint16_t data_len,
		     enum at_gatt_write_mode mode)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	if (!slot->gatt_discovery_done) {
		return -EAGAIN; /* GATT table not discovered yet */
	}

	if (slot->write_in_progress) {
		return -EBUSY;
	}

	if (data_len == 0 || data_len > sizeof(slot->write_buffer)) {
		return -EINVAL;
	}

	/* Find the handle from hierarchical indices */
	uint16_t handle = gatt_find_handle(slot, svc_idx, char_idx, desc_idx, desc_idx_valid);

	if (handle == AT_BLE_INVALID_HANDLE) {
		return -ENOENT;
	}

	/* Copy write data to slot buffer */
	memcpy(slot->write_buffer, data, data_len);
	slot->write_length = data_len;
	slot->write_in_progress = true;

	int err;

	/* Check if writing to a descriptor or characteristic */
	if (desc_idx_valid) {
		/* Descriptors must use write with response */
		if (mode != AT_GATT_WRITE_MODE_AUTO) {
			slot->write_in_progress = false;
			return -EOPNOTSUPP;
		}

		memset(&slot->write_params, 0, sizeof(slot->write_params));
		slot->write_params.func = gatt_write_cb;
		slot->write_params.handle = handle;
		slot->write_params.offset = 0;
		slot->write_params.data = slot->write_buffer;
		slot->write_params.length = data_len;

		err = bt_gatt_write(slot->conn, &slot->write_params);
	} else {
		/* Writing to a characteristic - check properties */
		struct at_ble_gatt_char *ch = gatt_find_char(slot, svc_idx, char_idx, NULL);

		if (ch == NULL) {
			slot->write_in_progress = false;
			return -ENOENT;
		}

		bool has_write = (ch->properties & BT_GATT_CHRC_WRITE) != 0;
		bool has_write_without_resp = (ch->properties & BT_GATT_CHRC_WRITE_WITHOUT_RESP) != 0;

		if (!has_write && !has_write_without_resp) {
			slot->write_in_progress = false;
			return -EOPNOTSUPP;
		}

		bool use_request;

		switch (mode) {
		case AT_GATT_WRITE_MODE_REQUEST:
			if (!has_write) {
				slot->write_in_progress = false;
				return -EOPNOTSUPP;
			}
			use_request = true;
			break;
		case AT_GATT_WRITE_MODE_COMMAND:
			if (!has_write_without_resp) {
				slot->write_in_progress = false;
				return -EOPNOTSUPP;
			}
			use_request = false;
			break;
		case AT_GATT_WRITE_MODE_AUTO:
		default:
			use_request = has_write;
			break;
		}

		if (use_request) {
			memset(&slot->write_params, 0, sizeof(slot->write_params));
			slot->write_params.func = gatt_write_cb;
			slot->write_params.handle = handle;
			slot->write_params.offset = 0;
			slot->write_params.data = slot->write_buffer;
			slot->write_params.length = data_len;

			err = bt_gatt_write(slot->conn, &slot->write_params);
		} else {
			err = bt_gatt_write_without_response_cb(slot->conn, handle,
								slot->write_buffer, data_len,
								false, /* sign */
								gatt_write_without_response_cb,
								NULL);
		}
	}

	if (err) {
		slot->write_in_progress = false;
		return err;
	}

	return 0;
}

int at_ble_gattsubscribe(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx,
			 enum at_gatt_subscribe_type type, bool fmt_ascii)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	if (!slot->gatt_discovery_done) {
		return -EAGAIN;
	}

	bool want_notify = (type == AT_GATT_SUBSCRIBE_TYPE_NOTIFY ||
			    type == AT_GATT_SUBSCRIBE_TYPE_BOTH);
	bool want_indicate = (type == AT_GATT_SUBSCRIBE_TYPE_INDICATE ||
			      type == AT_GATT_SUBSCRIBE_TYPE_BOTH);

	if (!want_notify && !want_indicate) {
		return -EINVAL;
	}

	uint16_t char_global_idx;
	struct at_ble_gatt_char *ch = gatt_find_char(slot, svc_idx, char_idx, &char_global_idx);

	if (ch == NULL) {
		return -ENOENT;
	}

	if (want_notify && !(ch->properties & BT_GATT_CHRC_NOTIFY)) {
		return -EOPNOTSUPP;
	}

	if (want_indicate && !(ch->properties & BT_GATT_CHRC_INDICATE)) {
		return -EOPNOTSUPP;
	}

	if (subscription_find_by_handle(slot, ch->value_handle) != NULL ||
	    subscription_find_by_indices(slot, svc_idx, char_idx) != NULL) {
		return -EALREADY;
	}

	uint16_t ccc_handle = gatt_find_ccc_handle(slot, char_global_idx);

	if (ccc_handle == AT_BLE_INVALID_HANDLE) {
		return -ENOENT;
	}

	struct at_gatt_subscription *sub = subscription_alloc(slot);

	if (sub == NULL) {
		return -ENOMEM;
	}

	sub->in_use = true;
	sub->svc_idx = svc_idx;
	sub->char_idx = char_idx;
	sub->type = type;
	sub->fmt_ascii = fmt_ascii;
	sub->value_handle = ch->value_handle;
	sub->ccc_handle = ccc_handle;

	memset(&sub->params, 0, sizeof(sub->params));
	sub->params.notify = gatt_notify_cb;
	sub->params.subscribe = gatt_subscribe_status_cb;
	sub->params.value_handle = ch->value_handle;
	sub->params.ccc_handle = ccc_handle;
	if (want_notify) {
		sub->params.value |= BT_GATT_CCC_NOTIFY;
	}
	if (want_indicate) {
		sub->params.value |= BT_GATT_CCC_INDICATE;
	}
	atomic_set_bit(sub->params.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE);

	int err = bt_gatt_subscribe(slot->conn, &sub->params);

	if (err) {
		sub->in_use = false;
		memset(&sub->params, 0, sizeof(sub->params));
		return err;
	}

	/* Suppress GATTSUB messages in VSP mode */
	if (!slot->is_vsp) {
	char msg[96];
		snprintf(msg, sizeof(msg), "GATTSUB id=%u,svc=%u,char=%u,status=SUB,type=%s", slot->id,
		 sub->svc_idx, sub->char_idx, subscription_type_to_string(sub->type));
	at_uart_send_line(msg);
	}

	return 0;
}

int at_ble_gattunsubscribe(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	struct at_gatt_subscription *sub = subscription_find_by_indices(slot, svc_idx, char_idx);

	if (sub == NULL) {
		return -ENOENT;
	}

	int err = bt_gatt_unsubscribe(slot->conn, &sub->params);

	if (err) {
		return err;
	}

	return 0;
}

int at_ble_gattquery(uint8_t slot_id)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	if (slot->gatt_discovery_in_progress) {
		return -EBUSY;
	}

	gatt_cache_clear(slot);
	slot->gatt_discovery_in_progress = true;
	slot->gatt_stage = AT_BLE_GATT_STAGE_SERVICES;
	slot->discover_params.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	slot->discover_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	slot->discover_params.type = BT_GATT_DISCOVER_PRIMARY;
	slot->discover_params.uuid = NULL;
	slot->discover_params.func = gatt_discover_cb;

	int err = bt_gatt_discover(slot->conn, &slot->discover_params);

	if (err) {
		slot->gatt_discovery_in_progress = false;
		slot->gatt_stage = AT_BLE_GATT_STAGE_IDLE;
	}

	return err;
}

int at_ble_gattread(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx, uint16_t desc_idx,
		    bool desc_idx_valid, bool fmt_ascii)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	if (!slot->gatt_discovery_done) {
		return -EAGAIN; /* GATT table not discovered yet */
	}

	if (slot->read_in_progress) {
		return -EBUSY;
	}

	/* Find the handle from hierarchical indices */
	uint16_t handle = gatt_find_handle(slot, svc_idx, char_idx, desc_idx, desc_idx_valid);

	if (handle == AT_BLE_INVALID_HANDLE) {
		return -ENOENT;
	}

	/* Initialize read parameters */
	memset(&slot->read_params, 0, sizeof(slot->read_params));
	slot->read_params.func = gatt_read_cb;
	slot->read_params.handle_count = 1;
	slot->read_params.single.handle = handle;
	slot->read_params.single.offset = 0;
	slot->read_length = 0;
	slot->read_fmt_ascii = fmt_ascii;
	slot->read_in_progress = true;

	int err = bt_gatt_read(slot->conn, &slot->read_params);

	if (err) {
		slot->read_in_progress = false;
		return err;
	}

	return 0;
}

int at_ble_connect_vsp(const uint8_t *mac_addr, uint8_t phy, uint8_t addr_type)
{
	int err;
	bt_addr_le_t addr;
	int32_t slave_latency;
	int32_t scan_interval, scan_window;
	int32_t scan_interval_coded, scan_window_coded;
	int ret;

	if (mac_addr == NULL) {
		return -EINVAL;
	}

	/* Reserve a slot for this connection attempt */
	uint8_t slot_id;
	struct conn_slot *slot = conn_slot_alloc(&slot_id);

	if (slot == NULL) {
		at_uart_send_line("Could not initiate connection (no free slots)");
		return 0;
	}

	/* Mark as VSP connection */
	slot->is_vsp = true;
	memcpy(slot->mac, mac_addr, sizeof(slot->mac));
	slot->addr_type = addr_type;
	slot->phy = phy;
	slot->conn = NULL;

	/* Copy MAC address bytes for bt_addr_le_t */
	for (int i = 0; i < 6; i++) {
		addr.a.val[i] = mac_addr[i];
	}
	addr.type = addr_type;

	/* Stop active scanning before initiating a connection */
	if (scanning_active) {
		int scan_stop_err = at_ble_scan_stop();
		if (scan_stop_err < 0 && scan_stop_err != -EALREADY) {
			conn_slot_reset(slot);
			return scan_stop_err;
		}
	}

	/* Load connection parameters from settings (same as at_ble_connect) */
	ret = at_settings_get("slave_latency", &slave_latency);
	if (ret < 0) {
		slave_latency = 0;
	}

	int32_t sup_timeout;
	ret = at_settings_get("sup_timeout", &sup_timeout);
	if (ret < 0) {
		sup_timeout = 400;
	}

	int32_t conn_int_min, conn_int_max;
	ret = at_settings_get("conn_int_min", &conn_int_min);
	if (ret < 0) {
		conn_int_min = BT_GAP_INIT_CONN_INT_MIN;
	}
	ret = at_settings_get("conn_int_max", &conn_int_max);
	if (ret < 0) {
		conn_int_max = BT_GAP_INIT_CONN_INT_MAX;
	}

	ret = at_settings_get("scan_interval", &scan_interval);
	if (ret < 0) {
		scan_interval = BT_GAP_SCAN_FAST_INTERVAL;
	}

	ret = at_settings_get("scan_window", &scan_window);
	if (ret < 0) {
		scan_window = BT_GAP_SCAN_FAST_WINDOW;
	}

	ret = at_settings_get("scan_interval_coded", &scan_interval_coded);
	if (ret < 0) {
		scan_interval_coded = BT_GAP_SCAN_FAST_INTERVAL;
	}

	ret = at_settings_get("scan_window_coded", &scan_window_coded);
	if (ret < 0) {
		scan_window_coded = BT_GAP_SCAN_FAST_WINDOW;
	}

	int32_t conn_timeout_sec;
	ret = at_settings_get("conn_timeout", &conn_timeout_sec);
	if (ret < 0) {
		conn_timeout_sec = 30;
	}
	uint16_t conn_timeout_10ms = (uint16_t)(conn_timeout_sec * 100);

	struct bt_le_conn_param conn_param = {
		.interval_min = (uint16_t)conn_int_min,
		.interval_max = (uint16_t)conn_int_max,
		.latency = (uint16_t)slave_latency,
		.timeout = (uint16_t)sup_timeout,
	};

	struct bt_conn_le_create_param create_param = {
		.options = 0,
		.interval = (uint16_t)scan_interval,
		.window = (uint16_t)scan_window,
		.interval_coded = (uint16_t)scan_interval_coded,
		.window_coded = (uint16_t)scan_window_coded,
		.timeout = conn_timeout_10ms,
	};

	/* Set PHY option */
	if (phy == BT_GAP_LE_PHY_CODED) {
		create_param.options |= BT_CONN_LE_OPT_CODED;
	}

	/* Create connection (asynchronous - callback will handle result) */
	err = bt_conn_le_create(&addr, &create_param, &conn_param, &slot->conn);

	if (err) {
		conn_slot_reset(slot);
		return err;
	}

	return 0;
}

uint8_t at_get_supported_phys(void)
{
	uint8_t mask = BIT(0); /* 1M PHY always available */

	if (IS_ENABLED(CONFIG_BT_CTLR_PHY_2M)) {
		mask |= BIT(1);
	}

	if (IS_ENABLED(CONFIG_BT_CTLR_PHY_CODED)) {
		mask |= BIT(2);
	}

	return mask;
}

/* Callback for bt_foreach_bond to collect bond information */
static void bond_list_callback(const struct bt_bond_info *info, void *user_data)
{
	struct bond_list_data *data = (struct bond_list_data *)user_data;

	if (data->count >= 16) {
		return; /* Limit reached */
	}

	char mac_str[13];
	uint8_t type_val;
	format_mac_address(mac_str, sizeof(mac_str), &info->addr, &type_val);

	snprintf(data->bonds[data->count], sizeof(data->bonds[data->count]),
		 "BOND mac=%s,type=%u", mac_str, type_val);
	data->count++;
}

/* Work queue handler to process bond list */
static void process_bond_list_work(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Send summary if there are bonds */
	if (bond_list_result.count > 0) {
		char summary[32];
		snprintf(summary, sizeof(summary), "BONDLIST count=%u", bond_list_result.count);
		at_uart_send_line(summary);
	} else {
		at_uart_send_line("BONDLIST count=0");
	}

	/* Send each bond entry */
	for (uint8_t i = 0; i < bond_list_result.count; i++) {
		at_uart_send_line(bond_list_result.bonds[i]);
	}
}

/* Data structure for bond test callback */
struct bond_test_data {
	const bt_addr_le_t *target_addr;
	bool found;
};

/* Callback for bt_foreach_bond to check if a specific bond exists */
static void bond_test_callback(const struct bt_bond_info *info, void *user_data)
{
	struct bond_test_data *data = (struct bond_test_data *)user_data;

	if (bt_addr_le_cmp(&info->addr, data->target_addr) == 0) {
		data->found = true;
	}
}

int at_ble_bond_delete(const uint8_t *mac_addr)
{
	bt_addr_le_t addr;
	struct bond_test_data test_data;
	int err;

	if (mac_addr == NULL) {
		return -EINVAL;
	}

	/* Copy MAC address bytes (reverse order for bt_addr_le_t) */
	for (int i = 0; i < 6; i++) {
		addr.a.val[i] = mac_addr[5 - i];
	}

	/* First, check if bond exists with public address type */
	addr.type = BT_ADDR_LE_PUBLIC;
	test_data.target_addr = &addr;
	test_data.found = false;
	bt_foreach_bond(BT_ID_DEFAULT, bond_test_callback, &test_data);
	if (test_data.found) {
		/* Bond exists with public address type, delete it */
		err = bt_unpair(BT_ID_DEFAULT, &addr);
		return err;
	}

	/* Check if bond exists with random address type */
	addr.type = BT_ADDR_LE_RANDOM;
	test_data.target_addr = &addr;
	test_data.found = false;
	bt_foreach_bond(BT_ID_DEFAULT, bond_test_callback, &test_data);
	if (test_data.found) {
		/* Bond exists with random address type, delete it */
		err = bt_unpair(BT_ID_DEFAULT, &addr);
		return err;
	}

	/* Bond not found */
	return -ENOENT;
}

int at_ble_bond_delete_all(void)
{
	/* Delete all bonds by passing NULL as the address */
	return bt_unpair(BT_ID_DEFAULT, NULL);
}

int at_ble_bond_list(void)
{
	/* Clear previous results */
	memset(&bond_list_result, 0, sizeof(bond_list_result));

	/* Collect bond information (callback runs in stack context) */
	bt_foreach_bond(BT_ID_DEFAULT, bond_list_callback, &bond_list_result);

	/* Submit work to send results via UART (in work queue context) */
	k_work_submit(&bond_list_work);

	return 0;
}

int at_ble_bond_test(const uint8_t *mac_addr)
{
	bt_addr_le_t addr;
	struct bond_test_data test_data;

	if (mac_addr == NULL) {
		return -EINVAL;
	}

	/* Copy MAC address bytes (reverse order for bt_addr_le_t) */
	for (int i = 0; i < 6; i++) {
		addr.a.val[i] = mac_addr[5 - i];
	}

	/* Initialize test data */
	test_data.target_addr = &addr;
	test_data.found = false;

	/* Check both address types (public and random) */
	addr.type = BT_ADDR_LE_PUBLIC;
	test_data.found = false;
	bt_foreach_bond(BT_ID_DEFAULT, bond_test_callback, &test_data);
	if (test_data.found) {
		return 0; /* Found with public address type */
	}

	addr.type = BT_ADDR_LE_RANDOM;
	test_data.found = false;
	bt_foreach_bond(BT_ID_DEFAULT, bond_test_callback, &test_data);
	return test_data.found ? 0 : -ENOENT;
}

int at_ble_req_mtu(uint8_t slot_id)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	if (slot->conn == NULL) {
		return -ENOTCONN;
	}

	/* Check if MTU exchange is already in progress */
	if (slot->mtu_exchange_in_progress) {
		return -EBUSY;
	}

	/* Request MTU exchange */
	slot->exchange_params.func = mtu_exchange_cb;
	slot->mtu_exchange_in_progress = true;
	int ret = bt_gatt_exchange_mtu(slot->conn, &slot->exchange_params);
	if (ret < 0) {
		slot->mtu_exchange_in_progress = false;
		return ret;
	}

	return 0;
}

int at_ble_req_dle(uint8_t slot_id)
{
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL) {
		return -ENOTCONN;
	}

	if (slot->conn == NULL) {
		return -ENOTCONN;
	}

	/* Request data length extension to maximum (251 bytes) */
	/* BLE 5.0+ supports up to 251 bytes per packet (vs default 27 bytes) */
	int ret = bt_le_set_data_len(slot->conn, BT_GAP_DATA_LEN_MAX, BT_GAP_DATA_TIME_MAX);
	if (ret == -EALREADY) {
		/* DLE already at requested value - this is fine */
		return 0;
	}
	if (ret != 0) {
		/* Request failed - return error code for debugging */
		return ret;
	}

	/* Request was successfully initiated - negotiation will complete asynchronously */
	/* The le_data_len_updated callback will be called when negotiation completes */
	return 0;
#else
	ARG_UNUSED(slot_id);
	return -ENOTSUP;
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */
}

int at_ble_get_conn_param(uint8_t slot_id, const char *param_name, char *value_str, size_t value_str_len)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL || slot->conn == NULL) {
		return -ENOTCONN;
	}

	struct bt_conn_info info;
	int ret = bt_conn_get_info(slot->conn, &info);
	if (ret < 0) {
		return ret;
	}

	if (info.type != BT_CONN_TYPE_LE) {
		return -EINVAL;
	}

	const struct bt_conn_le_info *le_info = &info.le;

	/* Compare parameter name (case-insensitive) - aligned with ATS parameter names */
	if (strcasecmp(param_name, "mtu_size") == 0) {
		uint16_t mtu = bt_gatt_get_mtu(slot->conn);
		snprintf(value_str, value_str_len, "%u", mtu);
		return 0;
	} else if (strcasecmp(param_name, "conn_int") == 0) {
		/* Convert from microseconds to 1.25ms units (for backward compatibility) */
		/* interval_us is in microseconds, old interval was in units of 1.25ms */
		uint16_t interval_units = (uint16_t)(le_info->interval_us / 1250);
		snprintf(value_str, value_str_len, "%u", interval_units);
		return 0;
	} else if (strcasecmp(param_name, "slave_latency") == 0) {
		snprintf(value_str, value_str_len, "%u", le_info->latency);
		return 0;
	} else if (strcasecmp(param_name, "sup_timeout") == 0) {
		snprintf(value_str, value_str_len, "%u", le_info->timeout);
		return 0;
	}
#if defined(CONFIG_BT_USER_PHY_UPDATE)
	else if (strcasecmp(param_name, "phy_tx") == 0) {
		if (le_info->phy != NULL) {
			snprintf(value_str, value_str_len, "%s", phy_to_string(le_info->phy->tx_phy));
			return 0;
		}
		return -ENODATA;
	} else if (strcasecmp(param_name, "phy_rx") == 0) {
		if (le_info->phy != NULL) {
			snprintf(value_str, value_str_len, "%s", phy_to_string(le_info->phy->rx_phy));
			return 0;
		}
		return -ENODATA;
	}
#endif /* CONFIG_BT_USER_PHY_UPDATE */
#if defined(CONFIG_BT_USER_DATA_LEN_UPDATE)
	else if (strcasecmp(param_name, "data_len_tx") == 0) {
		if (le_info->data_len != NULL) {
			snprintf(value_str, value_str_len, "%u", le_info->data_len->tx_max_len);
			return 0;
		}
		return -ENODATA;
	} else if (strcasecmp(param_name, "data_len_rx") == 0) {
		if (le_info->data_len != NULL) {
			snprintf(value_str, value_str_len, "%u", le_info->data_len->rx_max_len);
			return 0;
		}
		return -ENODATA;
	}
#endif /* CONFIG_BT_USER_DATA_LEN_UPDATE */

	return -EINVAL;
}

int at_ble_req_phy(uint8_t slot_id, uint8_t phy)
{
	struct conn_slot *slot = conn_slot_find_active(slot_id);

	if (slot == NULL || slot->conn == NULL) {
		return -ENOTCONN;
	}

#if !defined(CONFIG_BT_USER_PHY_UPDATE)
	return -ENOTSUP;
#else
	/* Check if requested PHY is supported by hardware */
	uint8_t supported_phys = at_get_supported_phys();
	uint8_t phy_bit = 0;

	switch (phy) {
	case BT_GAP_LE_PHY_1M:
		phy_bit = BIT(0);
		break;
	case BT_GAP_LE_PHY_2M:
		phy_bit = BIT(1);
		break;
	case BT_GAP_LE_PHY_CODED:
		phy_bit = BIT(2);
		break;
	default:
		return -EINVAL;
	}

	if ((supported_phys & phy_bit) == 0) {
		return -ENOTSUP;
	}

	/* Request PHY update */
	struct bt_conn_le_phy_param phy_param = {
		.options = BT_CONN_LE_PHY_OPT_NONE,
		.pref_tx_phy = phy,
		.pref_rx_phy = phy,
	};

	int ret = bt_conn_le_phy_update(slot->conn, &phy_param);
	if (ret < 0) {
		return ret;
	}

	return 0;
#endif /* CONFIG_BT_USER_PHY_UPDATE */
}

int at_ble_adv_add(bool is_scan_response, uint8_t type, const char *fmt, const char *data_str, size_t *out_index)
{
	uint8_t data_buf[AT_BLE_MAX_ADV_ELEMENT_DATA_LEN];
	size_t data_len = 0;
	int err;

	if (data_str == NULL || out_index == NULL) {
		return -EINVAL;
	}

	/* Parse data based on format */
	if (fmt == NULL || strcmp(fmt, "hex") == 0) {
		err = parse_hex_string(data_str, data_buf, &data_len, sizeof(data_buf));
		if (err != 0) {
			return err;
		}
	} else if (strcmp(fmt, "asc") == 0) {
		err = parse_ascii_string(data_str, data_buf, &data_len, sizeof(data_buf));
		if (err != 0) {
			return err;
		}
	} else {
		return -EINVAL; /* Invalid format */
	}

	/* BLE advertising data requires UUIDs to be in little-endian byte order */
	/* AD types: 0x02=Incomplete 16-bit, 0x03=Complete 16-bit, 0x06=Incomplete 128-bit, 0x07=Complete 128-bit */
	if (type == 0x02 || type == 0x03) {
		/* 16-bit UUIDs: swap byte pairs (little-endian) */
		if (data_len % 2 != 0) {
			return -EINVAL; /* Must be multiple of 2 bytes */
		}
		for (size_t i = 0; i < data_len; i += 2) {
			uint8_t tmp = data_buf[i];
			data_buf[i] = data_buf[i + 1];
			data_buf[i + 1] = tmp;
		}
	} else if (type == 0x06 || type == 0x07) {
		/* 128-bit UUIDs: reverse entire 16-byte UUIDs (little-endian) */
		if (data_len % 16 != 0) {
			return -EINVAL; /* Must be multiple of 16 bytes */
		}
		for (size_t uuid_idx = 0; uuid_idx < data_len; uuid_idx += 16) {
			/* Reverse bytes within each 16-byte UUID */
			for (size_t i = 0; i < 8; i++) {
				uint8_t tmp = data_buf[uuid_idx + i];
				data_buf[uuid_idx + i] = data_buf[uuid_idx + 15 - i];
				data_buf[uuid_idx + 15 - i] = tmp;
			}
		}
	}

	/* Add element and get index */
	int index = adv_add_element(is_scan_response, type, data_buf, data_len);
	if (index < 0) {
		return index; /* Error */
	}

	*out_index = (size_t)index;
	return 0; /* Success */
}

/* Modify existing advertisement element by index */
static int adv_change_element(bool is_scan_response, size_t index, const uint8_t *data, size_t data_len)
{
	struct adv_element *elements;
	size_t *count;

	if (is_scan_response) {
		elements = scan_data;
		count = &scan_data_count;
	} else {
		elements = adv_data;
		count = &adv_data_count;
	}

	/* Validate index */
	if (index >= *count) {
		return -EINVAL; /* Index out of bounds */
	}

	/* Validate data length matches existing element */
	if (data_len != elements[index].data_len) {
		return -EINVAL; /* Data length mismatch */
	}

	/* Update data (type and length remain unchanged) */
	if (data_len > 0 && data != NULL) {
		memcpy(elements[index].data, data, data_len);
	}

	return 0;
}

int at_ble_adv_change(bool is_scan_response, size_t index, const char *fmt, const char *data_str)
{
	uint8_t data_buf[AT_BLE_MAX_ADV_ELEMENT_DATA_LEN];
	size_t data_len = 0;
	int err;
	struct adv_element *elements;
	size_t *count;

	if (data_str == NULL) {
		return -EINVAL;
	}

	/* Get element array to access type */
	if (is_scan_response) {
		elements = scan_data;
		count = &scan_data_count;
	} else {
		elements = adv_data;
		count = &adv_data_count;
	}

	/* Validate index */
	if (index >= *count) {
		return -EINVAL;
	}

	uint8_t type = elements[index].type;

	/* Parse data based on format */
	if (fmt == NULL || strcmp(fmt, "hex") == 0) {
		err = parse_hex_string(data_str, data_buf, &data_len, sizeof(data_buf));
		if (err != 0) {
			return err;
		}
	} else if (strcmp(fmt, "asc") == 0) {
		err = parse_ascii_string(data_str, data_buf, &data_len, sizeof(data_buf));
		if (err != 0) {
			return err;
		}
	} else {
		return -EINVAL; /* Invalid format */
	}

	/* BLE advertising data requires UUIDs to be in little-endian byte order */
	/* AD types: 0x02=Incomplete 16-bit, 0x03=Complete 16-bit, 0x06=Incomplete 128-bit, 0x07=Complete 128-bit */
	if (type == 0x02 || type == 0x03) {
		/* 16-bit UUIDs: swap byte pairs (little-endian) */
		if (data_len % 2 != 0) {
			return -EINVAL; /* Must be multiple of 2 bytes */
		}
		for (size_t i = 0; i < data_len; i += 2) {
			uint8_t tmp = data_buf[i];
			data_buf[i] = data_buf[i + 1];
			data_buf[i + 1] = tmp;
		}
	} else if (type == 0x06 || type == 0x07) {
		/* 128-bit UUIDs: reverse entire 16-byte UUIDs (little-endian) */
		if (data_len % 16 != 0) {
			return -EINVAL; /* Must be multiple of 16 bytes */
		}
		for (size_t uuid_idx = 0; uuid_idx < data_len; uuid_idx += 16) {
			/* Reverse bytes within each 16-byte UUID */
			for (size_t i = 0; i < 8; i++) {
				uint8_t tmp = data_buf[uuid_idx + i];
				data_buf[uuid_idx + i] = data_buf[uuid_idx + 15 - i];
				data_buf[uuid_idx + 15 - i] = tmp;
			}
		}
	}

	/* Change element */
	return adv_change_element(is_scan_response, index, data_buf, data_len);
}

int at_ble_adv_clear(bool is_scan_response, bool clear_both)
{
	if (clear_both) {
		/* Clear both advertisement and scan response data */
		adv_clear(false); /* Clear advertisement */
		adv_clear(true);  /* Clear scan response */
	} else {
		/* Clear only the specified report type */
		adv_clear(is_scan_response);
	}
	return 0;
}

int at_ble_adv_start(const char *adv_type_str, uint32_t interval_ms, uint8_t phy)
{
	/* Convert stored advertisement data to struct bt_data arrays */
	static struct bt_data ad_bt_data[AT_BLE_MAX_ADV_ELEMENTS];
	static struct bt_data sd_bt_data[AT_BLE_MAX_ADV_ELEMENTS];

	/* Convert advertisement data */
	for (size_t i = 0; i < adv_data_count; i++) {
		ad_bt_data[i].type = adv_data[i].type;
		ad_bt_data[i].data_len = adv_data[i].data_len;
		ad_bt_data[i].data = adv_data[i].data;
	}

	/* Convert scan response data */
	for (size_t i = 0; i < scan_data_count; i++) {
		sd_bt_data[i].type = scan_data[i].type;
		sd_bt_data[i].data_len = scan_data[i].data_len;
		sd_bt_data[i].data = scan_data[i].data;
	}

	/* Determine advertising type and options */
	struct bt_le_adv_param adv_param = {
		.id = BT_ID_DEFAULT,
		.options = 0,
	};

	/* Convert interval from milliseconds to 0.625ms units */
	/* Minimum: 20ms (32 units), Maximum: 10240ms (16384 units) */
	/* Clamp to valid range */
	uint32_t interval_units = (interval_ms * 8) / 5; /* Convert ms to 0.625ms units */
	if (interval_units < 32) {
		interval_units = 32; /* Minimum 20ms */
	}
	if (interval_units > 16384) {
		interval_units = 16384; /* Maximum 10240ms */
	}

	adv_param.interval_min = (uint16_t)interval_units;
	adv_param.interval_max = (uint16_t)interval_units;

	/* Apply TX power setting before starting advertising */
	(void)at_ble_apply_tx_power_setting(NULL);

	/* Map advertising type string to Zephyr options */
	/* Note: Zephyr uses bit flags in options field */
	if (strcmp(adv_type_str, "ADV_IND") == 0) {
		/* Connectable undirected advertising */
		adv_param.options = BT_LE_ADV_OPT_CONN;
	} else if (strcmp(adv_type_str, "ADV_DIRECT_IND") == 0) {
		/* Connectable directed advertising */
		/* Note: True directed advertising requires a peer address, but we'll use fast intervals */
		adv_param.options = BT_LE_ADV_OPT_CONN;
		/* Directed advertising uses shorter intervals */
		adv_param.interval_min = BT_GAP_ADV_FAST_INT_MIN_1;
		adv_param.interval_max = BT_GAP_ADV_FAST_INT_MAX_1;
	} else if (strcmp(adv_type_str, "ADV_SCAN_IND") == 0) {
		/* Scannable undirected advertising (non-connectable but scannable) */
		adv_param.options = BT_LE_ADV_OPT_SCANNABLE;
	} else if (strcmp(adv_type_str, "ADV_NONCONN_IND") == 0) {
		/* Non-connectable undirected advertising */
		adv_param.options = BT_LE_ADV_OPT_NONE;
	} else {
		return -EINVAL; /* Invalid advertising type */
	}

	/* Apply PHY selection and start advertising */
	if (phy == BT_GAP_LE_PHY_CODED) {
#if defined(CONFIG_BT_CTLR_PHY_CODED) && defined(CONFIG_BT_EXT_ADV) && defined(CONFIG_BT_CTLR_ADV_EXT)
		/* Coded PHY requires extended advertising and no scan response */
		if ((adv_param.options & BT_LE_ADV_OPT_CONN) && scan_data_count > 0) {
			return -EINVAL;
		}

		/* Delete previous ext adv if present */
		if (ext_adv != NULL) {
			bt_le_ext_adv_stop(ext_adv);
			bt_le_ext_adv_delete(ext_adv);
			ext_adv = NULL;
		}

		adv_param.options |= BT_LE_ADV_OPT_CODED | BT_LE_ADV_OPT_EXT_ADV;
		int err = bt_le_ext_adv_create(&adv_param, NULL, &ext_adv);
		if (err != 0) {
			return err;
		}

		err = bt_le_ext_adv_set_data(ext_adv, ad_bt_data, adv_data_count, NULL, 0);
		if (err != 0) {
			bt_le_ext_adv_delete(ext_adv);
			ext_adv = NULL;
			return err;
		}

		err = bt_le_ext_adv_start(ext_adv, NULL);
		if (err != 0) {
			bt_le_ext_adv_delete(ext_adv);
			ext_adv = NULL;
			return err;
		}
#else
		return -ENOTSUP;
#endif
	} else {
		/* 1M legacy path (allows scan response) */
		int err = bt_le_adv_start(&adv_param, ad_bt_data, adv_data_count,
					   sd_bt_data, scan_data_count);
		if (err != 0) {
			return err;
		}
	}

	/* Store parameters for restart */
	strncpy(last_adv_type, adv_type_str, sizeof(last_adv_type) - 1);
	last_adv_type[sizeof(last_adv_type) - 1] = '\0';
	last_adv_interval_ms = interval_ms;
	last_adv_phy = phy;

	return 0;
}

int at_ble_eadv_stop(void)
{
	if (ext_adv != NULL) {
		bt_le_ext_adv_stop(ext_adv);
		bt_le_ext_adv_delete(ext_adv);
		ext_adv = NULL;
	}
	return 0;
}

int at_ble_eadv_start(const char *adv_type_str, uint32_t interval_ms, uint8_t phy)
{
#if !(defined(CONFIG_BT_EXT_ADV) && defined(CONFIG_BT_CTLR_ADV_EXT))
	ARG_UNUSED(adv_type_str);
	ARG_UNUSED(interval_ms);
	ARG_UNUSED(phy);
	return -ENOTSUP;
#else
	/* Convert stored advertisement data to struct bt_data arrays */
	static struct bt_data ad_bt_data[AT_BLE_MAX_ADV_ELEMENTS];

	for (size_t i = 0; i < adv_data_count; i++) {
		ad_bt_data[i].type = adv_data[i].type;
		ad_bt_data[i].data_len = adv_data[i].data_len;
		ad_bt_data[i].data = adv_data[i].data;
	}

	/* Determine advertising type and options */
	struct bt_le_adv_param adv_param = {
		.id = BT_ID_DEFAULT,
		.options = BT_LE_ADV_OPT_EXT_ADV,
	};

	/* Convert interval from milliseconds to 0.625ms units */
	uint32_t interval_units = (interval_ms * 8) / 5;
	if (interval_units < 32) {
		interval_units = 32;
	}
	if (interval_units > 16384) {
		interval_units = 16384;
	}

	adv_param.interval_min = (uint16_t)interval_units;
	adv_param.interval_max = (uint16_t)interval_units;

	/* Map advertising type */
	if (strcmp(adv_type_str, "ADV_IND") == 0) {
		adv_param.options |= BT_LE_ADV_OPT_CONN;
	} else if (strcmp(adv_type_str, "ADV_DIRECT_IND") == 0) {
		/* Not supported without target address; reject */
		return -EINVAL;
	} else if (strcmp(adv_type_str, "ADV_SCAN_IND") == 0) {
		adv_param.options |= BT_LE_ADV_OPT_SCANNABLE;
	} else if (strcmp(adv_type_str, "ADV_NONCONN_IND") == 0) {
		/* No additional flags */
	} else {
		return -EINVAL;
	}

	/* Enforce no scan response on connectable extended adv */
	if ((adv_param.options & BT_LE_ADV_OPT_CONN) && scan_data_count > 0) {
		return -EINVAL;
	}

	/* Delete previous ext adv if present */
	if (ext_adv != NULL) {
		bt_le_ext_adv_stop(ext_adv);
		bt_le_ext_adv_delete(ext_adv);
		ext_adv = NULL;
	}

	if (phy == BT_GAP_LE_PHY_CODED) {
		adv_param.options |= BT_LE_ADV_OPT_CODED;
	} else if (phy == BT_GAP_LE_PHY_1M) {
		/* no extra flag */
	} else {
		return -EINVAL;
	}

	/* Apply TX power setting before starting extended advertising */
	(void)at_ble_apply_tx_power_setting(NULL);

	int err = bt_le_ext_adv_create(&adv_param, NULL, &ext_adv);
	if (err != 0) {
		return err;
	}

	err = bt_le_ext_adv_set_data(ext_adv, ad_bt_data, adv_data_count, NULL, 0);
	if (err != 0) {
		bt_le_ext_adv_delete(ext_adv);
		ext_adv = NULL;
		return err;
	}

	err = bt_le_ext_adv_start(ext_adv, NULL);
	if (err != 0) {
		bt_le_ext_adv_delete(ext_adv);
		ext_adv = NULL;
		return err;
	}

	strncpy(last_eadv_type, adv_type_str, sizeof(last_eadv_type) - 1);
	last_eadv_type[sizeof(last_eadv_type) - 1] = '\0';
	last_eadv_interval_ms = interval_ms;
	last_eadv_phy = phy;

	return 0;
#endif
}

int at_ble_adv_stop(void)
{
	int err = 0;
	/* Stop ext adv if active */
	if (ext_adv != NULL) {
		err = bt_le_ext_adv_stop(ext_adv);
		bt_le_ext_adv_delete(ext_adv);
		ext_adv = NULL;
	}

	/* Stop legacy adv (ignore if not running) */
	int legacy_err = bt_le_adv_stop();
	if (err == 0) {
		err = legacy_err;
	}
	return err;
}

int at_ble_adv_restart(void)
{
	/* Check if we have stored parameters */
	if (last_adv_type[0] == '\0' || last_adv_interval_ms == 0) {
		return -EINVAL; /* No previous advertising parameters */
	}

	/* Stop current advertising (if any) */
	int err = at_ble_adv_stop();
	if (err != 0 && err != -EALREADY) {
		/* Ignore stop failures and attempt restart anyway */
		printk("ADV: stop failed err=%d, continuing restart\n", err);
	}

	/* Restart with stored parameters */
	if (last_adv_phy == 0) {
		last_adv_phy = BT_GAP_LE_PHY_1M;
	}

	return at_ble_adv_start(last_adv_type, last_adv_interval_ms, last_adv_phy);
}

static void adv_autostart_restart_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	at_ble_apply_adv_autostart();
}

static void vsp_adv_restart_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Only attempt if VSP peripheral hosting is enabled */
	if (!vsp_periph.setting_enabled) {
		return;
	}

	char adv_autostart_str[32];
	int ret = at_settings_get_string("adv_autostart", adv_autostart_str, sizeof(adv_autostart_str));
	if (ret < 0 || adv_autostart_str[0] == 'n' || adv_autostart_str[0] == 'N') {
		return;
	}

	int adv_ret = at_ble_adv_restart();
	if (adv_ret != 0 && vsp_adv_restart_attempts < 1) {
		/* Retry once after a short delay */
		vsp_adv_restart_attempts++;
		k_work_schedule(&vsp_adv_restart_work, K_MSEC(300));
	} else {
		vsp_adv_restart_attempts = 0;
	}
}

/* Serialize advertisement data to binary format */
/* Format: [count:uint8][element0][element1]... where each element is [type:uint8][data_len:uint8][data:data_len bytes] */
static int adv_serialize(const struct adv_element *elements, size_t count, uint8_t *buffer, size_t buffer_size, size_t *out_len)
{
	if (elements == NULL || buffer == NULL || out_len == NULL) {
		return -EINVAL;
	}

	if (count > AT_BLE_MAX_ADV_ELEMENTS) {
		return -EINVAL;
	}

	size_t pos = 0;

	/* Write count */
	if (pos >= buffer_size) {
		return -ENOSPC;
	}
	buffer[pos++] = (uint8_t)count;

	/* Write each element */
	for (size_t i = 0; i < count; i++) {
		/* Check space for type and data_len */
		if (pos + 2 > buffer_size) {
			return -ENOSPC;
		}

		buffer[pos++] = elements[i].type;
		buffer[pos++] = elements[i].data_len;

		/* Check space for data */
		if (pos + elements[i].data_len > buffer_size) {
			return -ENOSPC;
		}

		/* Copy data */
		if (elements[i].data_len > 0) {
			memcpy(&buffer[pos], elements[i].data, elements[i].data_len);
			pos += elements[i].data_len;
		}
	}

	*out_len = pos;
	return 0;
}

/* Deserialize advertisement data from binary format */
static int adv_deserialize(const uint8_t *buffer, size_t buffer_len, struct adv_element *elements, size_t max_elements, size_t *out_count)
{
	if (buffer == NULL || elements == NULL || out_count == NULL) {
		return -EINVAL;
	}

	if (buffer_len == 0) {
		*out_count = 0;
		return 0;
	}

	size_t pos = 0;

	/* Read count */
	if (pos >= buffer_len) {
		return -EINVAL;
	}
	uint8_t count = buffer[pos++];

	if (count > max_elements) {
		return -EINVAL;
	}

	/* Read each element */
	for (size_t i = 0; i < count; i++) {
		/* Check space for type and data_len */
		if (pos + 2 > buffer_len) {
			return -EINVAL;
		}

		elements[i].type = buffer[pos++];
		elements[i].data_len = buffer[pos++];

		/* Validate data_len */
		if (elements[i].data_len > AT_BLE_MAX_ADV_ELEMENT_DATA_LEN) {
			return -EINVAL;
		}

		/* Check space for data */
		if (pos + elements[i].data_len > buffer_len) {
			return -EINVAL;
		}

		/* Copy data */
		if (elements[i].data_len > 0) {
			memcpy(elements[i].data, &buffer[pos], elements[i].data_len);
			pos += elements[i].data_len;
		} else {
			/* Zero-length data */
			memset(elements[i].data, 0, sizeof(elements[i].data));
		}
	}

	*out_count = count;
	return 0;
}

int at_ble_adv_save(bool is_scan_response, bool save_both)
{
	/* Buffer size: 1 (count) + 31 (max legacy AD data) + overhead = 48 bytes */
	/* Legacy advertising max: 31 bytes. Extended advertising (254 bytes) not yet supported. */
	uint8_t buffer[48];
	size_t buffer_len = 0;
	int err;
	char setting_name[32];

	if (save_both) {
		/* Save advertisement data */
		err = adv_serialize(adv_data, adv_data_count, buffer, sizeof(buffer), &buffer_len);
		if (err != 0) {
			return err;
		}

		snprintf(setting_name, sizeof(setting_name), "at/adv_data");
		err = settings_save_one(setting_name, buffer, buffer_len);
		if (err < 0) {
			return err;
		}

		/* Save scan response data */
		err = adv_serialize(scan_data, scan_data_count, buffer, sizeof(buffer), &buffer_len);
		if (err != 0) {
			return err;
		}

		snprintf(setting_name, sizeof(setting_name), "at/scan_data");
		err = settings_save_one(setting_name, buffer, buffer_len);
		if (err < 0) {
			return err;
		}
	} else {
		/* Save only the specified report type */
		const struct adv_element *elements;
		size_t count;

		if (is_scan_response) {
			elements = scan_data;
			count = scan_data_count;
			snprintf(setting_name, sizeof(setting_name), "at/scan_data");
		} else {
			elements = adv_data;
			count = adv_data_count;
			snprintf(setting_name, sizeof(setting_name), "at/adv_data");
		}

		err = adv_serialize(elements, count, buffer, sizeof(buffer), &buffer_len);
		if (err != 0) {
			return err;
		}

		err = settings_save_one(setting_name, buffer, buffer_len);
		if (err < 0) {
			return err;
		}
	}

	return 0;
}

int at_ble_adv_load(bool is_scan_response, bool load_both)
{
	/* Buffer size: 1 (count) + 254 (max extended AD data) + safety margin = 512 bytes */
	/* Legacy advertising max: 31 bytes, Extended advertising max: 254 bytes */
	uint8_t buffer[512];
	ssize_t len;
	int err;
	char setting_name[32];
	size_t count;

	if (load_both) {
		/* Load advertisement data */
		snprintf(setting_name, sizeof(setting_name), "at/adv_data");
		len = settings_load_one(setting_name, buffer, sizeof(buffer));
		if (len > 0) {
			err = adv_deserialize(buffer, (size_t)len, adv_data, AT_BLE_MAX_ADV_ELEMENTS, &count);
			if (err != 0) {
				return err;
			}
			adv_data_count = count;
		} else if (len < 0) {
			/* Error loading (not just not found) */
			return (int)len;
		} else {
			/* Not found - return error since adv report is required */
			return -ENOENT;
		}

		/* Load scan response data */
		snprintf(setting_name, sizeof(setting_name), "at/scan_data");
		len = settings_load_one(setting_name, buffer, sizeof(buffer));
		if (len > 0) {
			err = adv_deserialize(buffer, (size_t)len, scan_data, AT_BLE_MAX_ADV_ELEMENTS, &count);
			if (err != 0) {
				return err;
			}
			scan_data_count = count;
		} else if (len < 0) {
			/* Error loading (not just not found) */
			return (int)len;
		} else {
			/* Not found - clear data (scan response is optional when loading both) */
			scan_data_count = 0;
			memset(scan_data, 0, sizeof(scan_data));
		}
	} else {
		/* Load only the specified report type */
		struct adv_element *elements;
		size_t *count_ptr;

		if (is_scan_response) {
			elements = scan_data;
			count_ptr = &scan_data_count;
			snprintf(setting_name, sizeof(setting_name), "at/scan_data");
		} else {
			elements = adv_data;
			count_ptr = &adv_data_count;
			snprintf(setting_name, sizeof(setting_name), "at/adv_data");
		}

		len = settings_load_one(setting_name, buffer, sizeof(buffer));
		if (len > 0) {
			err = adv_deserialize(buffer, (size_t)len, elements, AT_BLE_MAX_ADV_ELEMENTS, &count);
			if (err != 0) {
				return err;
			}
			*count_ptr = count;
		} else if (len < 0) {
			/* Error loading (not just not found) */
			return (int)len;
		} else {
			/* Not found - return error since the requested report type is required */
			return -ENOENT;
		}
	}

	return 0;
}

int at_ble_adv_delete(bool is_scan_response, bool delete_both)
{
	int err;
	char setting_name[32];
	/* Empty buffer for deletion - writing 0-length data deletes the entry in NVS */
	uint8_t empty_buf[1] = {0};

	if (delete_both) {
		/* Delete advertisement data */
		snprintf(setting_name, sizeof(setting_name), "at/adv_data");
		/* Write empty buffer (0 length) to delete the entry */
		err = settings_save_one(setting_name, empty_buf, 0);
		if (err < 0 && err != -ENOENT) {
			/* Ignore ENOENT (entry doesn't exist) */
			return err;
		}

		/* Delete scan response data */
		snprintf(setting_name, sizeof(setting_name), "at/scan_data");
		/* Write empty buffer (0 length) to delete the entry */
		err = settings_save_one(setting_name, empty_buf, 0);
		if (err < 0 && err != -ENOENT) {
			/* Ignore ENOENT (entry doesn't exist) */
			return err;
		}
	} else {
		/* Delete only the specified report type */
		if (is_scan_response) {
			snprintf(setting_name, sizeof(setting_name), "at/scan_data");
		} else {
			snprintf(setting_name, sizeof(setting_name), "at/adv_data");
		}

		/* Write empty buffer (0 length) to delete the entry */
		err = settings_save_one(setting_name, empty_buf, 0);
		if (err < 0 && err != -ENOENT) {
			/* Ignore ENOENT (entry doesn't exist) */
			return err;
		}
	}

	return 0;
}

/* ============================================================================
 * GATT Server Functions
 * ============================================================================ */

/* Find a service by index */
static struct gatt_server_service *gatt_server_find_service(uint16_t svc_index)
{
	struct gatt_server_service *svc = gatt_server_services;
	while (svc != NULL) {
		if (svc->svc_index == svc_index) {
			return svc;
		}
		svc = svc->next;
	}
	return NULL;
}

/* Find a characteristic by service and characteristic index */
static struct gatt_server_char *gatt_server_find_char(struct gatt_server_service *svc, uint16_t char_index)
{
	if (svc == NULL) {
		return NULL;
	}
	struct gatt_server_char *ch = svc->characteristics;
	while (ch != NULL) {
		if (ch->char_index == char_index) {
			return ch;
		}
		ch = ch->next;
	}
	return NULL;
}

/* Update a characteristic value on the GATT server */
int at_ble_gatts_update_char(uint16_t svc_index, uint16_t char_index, const char *data_str, bool fmt_ascii)
{
	if (data_str == NULL) {
		return -EINVAL;
	}

	/* Find service */
	struct gatt_server_service *svc = gatt_server_find_service(svc_index);
	if (svc == NULL) {
		return -ENOENT;
	}

	/* Service must be registered */
	if (!svc->registered) {
		return -EINVAL;
	}

	/* Find characteristic */
	struct gatt_server_char *ch = gatt_server_find_char(svc, char_index);
	if (ch == NULL) {
		return -ENOENT;
	}

	/* Parse data */
	uint8_t data_buf[512];
	size_t data_len = 0;
	int err;

	if (fmt_ascii) {
		err = parse_ascii_string(data_str, data_buf, &data_len, sizeof(data_buf));
	} else {
		err = parse_hex_string(data_str, data_buf, &data_len, sizeof(data_buf));
	}

	if (err != 0) {
		return err;
	}

	/* Check if data length exceeds characteristic's max length */
	if (data_len > ch->value_len) {
		/* Reallocate if needed */
		uint8_t *new_data = realloc(ch->value_data, data_len);
		if (new_data == NULL) {
			return -ENOMEM;
		}
		ch->value_data = new_data;
		ch->value_len = data_len;
	}

	/* Update value */
	memcpy(ch->value_data, data_buf, data_len);
	if (data_len < ch->value_len) {
		/* If new data is shorter, update length */
		ch->value_len = data_len;
	}

	/* Find the characteristic value attribute for notifications/indications */
	const struct bt_gatt_attr *value_attr = NULL;
	if (svc->bt_service != NULL && svc->bt_service->attrs != NULL) {
		for (size_t i = 0; i < svc->bt_service->attr_count; i++) {
			if (svc->bt_service->attrs[i].user_data == ch) {
				value_attr = &svc->bt_service->attrs[i];
				break;
			}
		}
	}

	/* Send notifications/indications to all subscribed connections */
	if (value_attr != NULL && (ch->properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE))) {
		/* Find the CCCD attribute for this characteristic */
		struct bt_gatt_ccc_managed_user_data *ccc_data = NULL;
		if (svc->bt_service != NULL && svc->bt_service->attrs != NULL) {
			for (size_t i = 0; i < svc->bt_service->attr_count; i++) {
				if (svc->bt_service->attrs[i].uuid != NULL &&
				    bt_uuid_cmp(svc->bt_service->attrs[i].uuid, (const struct bt_uuid *)&gatt_ccc_uuid) == 0) {
					/* Check if this CCCD belongs to the characteristic we're updating */
					/* The CCCD is right after the characteristic value attribute */
					/* So we check if the previous attribute is our value attribute */
					if (i > 0 && &svc->bt_service->attrs[i - 1] == value_attr) {
						ccc_data = (struct bt_gatt_ccc_managed_user_data *)svc->bt_service->attrs[i].user_data;
						break;
					}
				}
			}
		}

		/* If CCCD found, send notifications/indications to all subscribed connections */
		if (ccc_data != NULL) {
			for (size_t i = 0; i < ARRAY_SIZE(conn_slots); i++) {
				struct conn_slot *slot = &conn_slots[i];
				if (!slot->in_use || slot->conn == NULL) {
					continue;
				}

				/* Check if this connection has a subscription in the CCCD cfg array */
				struct bt_conn_info info;
				if (bt_conn_get_info(slot->conn, &info) != 0) {
					continue;
				}
				uint8_t local_id = info.id;
				const bt_addr_le_t *conn_addr = bt_conn_get_dst(slot->conn);
				if (conn_addr == NULL) {
					continue;
				}
				uint16_t conn_value = 0;

				for (size_t j = 0; j < BT_GATT_CCC_MAX; j++) {
					if (ccc_data->cfg[j].id == local_id &&
					    bt_addr_le_cmp(&ccc_data->cfg[j].peer, conn_addr) == 0) {
						conn_value = ccc_data->cfg[j].value;
						break;
					}
				}

				/* Send notification/indication if subscribed */
				if (conn_value != 0) {
					if (ch->properties & BT_GATT_CHRC_NOTIFY && 
					    (conn_value & BT_GATT_CCC_NOTIFY)) {
						bt_gatt_notify(slot->conn, value_attr, ch->value_data, ch->value_len);
					}
					if (ch->properties & BT_GATT_CHRC_INDICATE && 
					    (conn_value & BT_GATT_CCC_INDICATE)) {
						/* bt_gatt_indicate requires a params structure */
						struct bt_gatt_indicate_params indicate_params;
						memset(&indicate_params, 0, sizeof(indicate_params));
						indicate_params.attr = value_attr;
						indicate_params.data = ch->value_data;
						indicate_params.len = ch->value_len;
						indicate_params.func = NULL; /* No callback needed */
						indicate_params.destroy = NULL; /* No cleanup needed */
						bt_gatt_indicate(slot->conn, &indicate_params);
					}
				}
			}
		}
	}

	return 0;
}

/* Parse UUID string (16-bit: 4 hex digits, 128-bit: 32 hex digits) */
static int gatt_server_parse_uuid(const char *uuid_str, struct at_ble_uuid *uuid)
{
	if (uuid_str == NULL || uuid == NULL) {
		return -EINVAL;
	}

	size_t len = strlen(uuid_str);
	
	/* Remove 0x prefix if present */
	if (len >= 2 && uuid_str[0] == '0' && (uuid_str[1] == 'x' || uuid_str[1] == 'X')) {
		uuid_str += 2;
		len -= 2;
	}

	if (len == 4) {
		/* 16-bit UUID */
		char *endptr;
		unsigned long val = strtoul(uuid_str, &endptr, 16);
		if (*endptr != '\0' || val > 0xFFFF) {
			return -EINVAL;
		}
		uuid->type = AT_BLE_UUID_TYPE_16;
		uuid->u16 = (uint16_t)val;
		return 0;
	} else if (len == 32) {
		/* 128-bit UUID */
		uuid->type = AT_BLE_UUID_TYPE_128;
		for (int i = 0; i < 16; i++) {
			char hex_str[3] = {uuid_str[i * 2], uuid_str[i * 2 + 1], '\0'};
			char *endptr;
			unsigned long val = strtoul(hex_str, &endptr, 16);
			if (*endptr != '\0' || val > 0xFF) {
				return -EINVAL;
			}
			uuid->u128[i] = (uint8_t)val;
		}
		return 0;
	}

	return -EINVAL;
}

/* Parse properties string (rd|wrc|wrr|not|ind) */
static int gatt_server_parse_properties_internal(const char *props_str, uint8_t *properties)
{
	if (props_str == NULL || properties == NULL) {
		return -EINVAL;
	}

	*properties = 0;
	const char *pos = props_str;
	const char *token_start;
	size_t token_len;

	/* Parse pipe-separated values */
	while (*pos != '\0') {
		/* Skip leading spaces */
		while (*pos == ' ' || *pos == '\t' || *pos == '|') {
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
			continue;
		}

		/* Check token and set corresponding property */
		if (strncasecmp(token_start, "rd", token_len) == 0 && token_len == 2) {
			*properties |= BT_GATT_CHRC_READ;
		} else if (strncasecmp(token_start, "wrc", token_len) == 0 && token_len == 3) {
			*properties |= BT_GATT_CHRC_WRITE;
		} else if (strncasecmp(token_start, "wrr", token_len) == 0 && token_len == 3) {
			*properties |= BT_GATT_CHRC_WRITE_WITHOUT_RESP;
		} else if (strncasecmp(token_start, "not", token_len) == 0 && token_len == 3) {
			*properties |= BT_GATT_CHRC_NOTIFY;
		} else if (strncasecmp(token_start, "ind", token_len) == 0 && token_len == 3) {
			*properties |= BT_GATT_CHRC_INDICATE;
		} else {
			return -EINVAL; /* Invalid property */
		}
	}

	if (*properties == 0) {
		return -EINVAL; /* At least one property must be specified */
	}

	return 0;
}

/* Public API: Parse properties string */
int at_ble_gatts_parse_properties(const char *props_str, uint8_t *properties)
{
	return gatt_server_parse_properties_internal(props_str, properties);
}

/* Parse permissions string (none|enc|auth) */
int at_ble_gatts_parse_permissions(const char *perm_str, uint8_t *perm_flags)
{
	if (perm_str == NULL || perm_flags == NULL) {
		return -EINVAL;
	}

	*perm_flags = 0;

	/* Case-insensitive comparison */
	if (strcasecmp(perm_str, "none") == 0) {
		*perm_flags = 0;
		return 0;
	} else if (strcasecmp(perm_str, "enc") == 0) {
		/* Encryption: requires encrypted connection */
		*perm_flags = BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT;
		return 0;
	} else if (strcasecmp(perm_str, "auth") == 0) {
		/* Authentication: requires authenticated pairing + encryption */
		*perm_flags = BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN;
		return 0;
	}

	return -EINVAL; /* Invalid permission value */
}

/* Free a descriptor and its data */
static void gatt_server_free_desc(struct gatt_server_desc *desc)
{
	if (desc == NULL) {
		return;
	}
	if (desc->value_data != NULL) {
		free(desc->value_data);
	}
	free(desc);
}

/* Free a characteristic and its descriptors */
static void gatt_server_free_char(struct gatt_server_char *ch)
{
	if (ch == NULL) {
		return;
	}
	/* Free all descriptors */
	struct gatt_server_desc *desc = ch->descriptors;
	while (desc != NULL) {
		struct gatt_server_desc *next = desc->next;
		gatt_server_free_desc(desc);
		desc = next;
	}
	if (ch->value_data != NULL) {
		free(ch->value_data);
	}
	free(ch);
}

/* Free a service and its characteristics */
static void gatt_server_free_service(struct gatt_server_service *svc)
{
	if (svc == NULL) {
		return;
	}
	/* Free all characteristics */
	struct gatt_server_char *ch = svc->characteristics;
	while (ch != NULL) {
		struct gatt_server_char *next = ch->next;
		gatt_server_free_char(ch);
		ch = next;
	}
	free(svc);
}

/* Free all composed GATT server data */
/* Note: This function is prepared for future use (unregister/cleanup) */
__attribute__((unused)) static void gatt_server_free_all(void)
{
	struct gatt_server_service *svc = gatt_server_services;
	while (svc != NULL) {
		struct gatt_server_service *next = svc->next;
		gatt_server_free_service(svc);
		svc = next;
	}
	gatt_server_services = NULL;
	gatt_server_svc_count = 0;
}

/* Public API: Add a service to GATT server composition */
int at_ble_gatts_add_service(const char *uuid_str, uint16_t *out_svc_index)
{
	struct at_ble_uuid uuid;
	int err;

	if (uuid_str == NULL || out_svc_index == NULL) {
		return -EINVAL;
	}

	/* Parse UUID */
	err = gatt_server_parse_uuid(uuid_str, &uuid);
	if (err != 0) {
		return err;
	}

	/* Allocate new service */
	struct gatt_server_service *svc = malloc(sizeof(struct gatt_server_service));
	if (svc == NULL) {
		return -ENOMEM;
	}

	memset(svc, 0, sizeof(struct gatt_server_service));
	svc->svc_index = gatt_server_svc_count++;
	svc->uuid = uuid;
	svc->registered = false;
	svc->bt_service = NULL;
	svc->characteristics = NULL;
	svc->char_count = 0;

	/* Add to linked list */
	svc->next = gatt_server_services;
	gatt_server_services = svc;

	*out_svc_index = svc->svc_index;
	return 0;
}

/* Public API: Add a characteristic to a service */
int at_ble_gatts_add_char(uint16_t svc_index, const char *uuid_str, uint8_t properties,
			  uint16_t value_len, uint8_t perm_flags, uint16_t *out_char_index)
{
	struct gatt_server_service *svc;
	struct at_ble_uuid uuid;
	int err;

	if (uuid_str == NULL || out_char_index == NULL || value_len == 0) {
		return -EINVAL;
	}

	/* Find service */
	svc = gatt_server_find_service(svc_index);
	if (svc == NULL) {
		return -ENOENT;
	}

	/* Service must not be registered yet */
	if (svc->registered) {
		return -EINVAL;
	}

	/* Parse UUID */
	err = gatt_server_parse_uuid(uuid_str, &uuid);
	if (err != 0) {
		return err;
	}

	/* Allocate new characteristic */
	struct gatt_server_char *ch = malloc(sizeof(struct gatt_server_char));
	if (ch == NULL) {
		return -ENOMEM;
	}

	memset(ch, 0, sizeof(struct gatt_server_char));
	ch->char_index = svc->char_count++;
	ch->properties = properties;
	ch->value_len = value_len;
	ch->uuid = uuid;
	ch->perm_flags = perm_flags;
	ch->descriptors = NULL;
	ch->desc_count = 0;

	/* Allocate value buffer */
	ch->value_data = malloc(value_len);
	if (ch->value_data == NULL) {
		free(ch);
		return -ENOMEM;
	}
	memset(ch->value_data, 0, value_len);

	/* Add to linked list */
	ch->next = svc->characteristics;
	svc->characteristics = ch;

	*out_char_index = ch->char_index;
	return 0;
}

/* Public API: Add a descriptor to a characteristic */
int at_ble_gatts_add_desc(uint16_t svc_index, uint16_t char_index, const char *uuid_str,
			  uint16_t value_len, uint16_t *out_desc_index)
{
	struct gatt_server_service *svc;
	struct gatt_server_char *ch;
	struct at_ble_uuid uuid;
	int err;

	if (uuid_str == NULL || out_desc_index == NULL || value_len == 0) {
		return -EINVAL;
	}

	/* Find service */
	svc = gatt_server_find_service(svc_index);
	if (svc == NULL) {
		return -ENOENT;
	}

	/* Service must not be registered yet */
	if (svc->registered) {
		return -EINVAL;
	}

	/* Find characteristic */
	ch = gatt_server_find_char(svc, char_index);
	if (ch == NULL) {
		return -ENOENT;
	}

	/* Parse UUID */
	err = gatt_server_parse_uuid(uuid_str, &uuid);
	if (err != 0) {
		return err;
	}

	/* Allocate new descriptor */
	struct gatt_server_desc *desc = malloc(sizeof(struct gatt_server_desc));
	if (desc == NULL) {
		return -ENOMEM;
	}

	memset(desc, 0, sizeof(struct gatt_server_desc));
	desc->desc_index = ch->desc_count++;
	desc->value_len = value_len;
	desc->uuid = uuid;

	/* Allocate value buffer */
	desc->value_data = malloc(value_len);
	if (desc->value_data == NULL) {
		free(desc);
		return -ENOMEM;
	}
	memset(desc->value_data, 0, value_len);

	/* Add to linked list */
	desc->next = ch->descriptors;
	ch->descriptors = desc;

	*out_desc_index = desc->desc_index;
	return 0;
}

/* ============================================================================
 * GATT Server Registration Functions
 * ============================================================================ */

/* Convert at_ble_uuid to bt_uuid and store in service structure */
static int gatt_server_convert_uuid(const struct at_ble_uuid *src, struct gatt_server_service *svc)
{
	if (src == NULL || svc == NULL) {
		return -EINVAL;
	}

	if (src->type == AT_BLE_UUID_TYPE_16) {
		/* Allocate 16-bit UUID */
		struct bt_uuid_16 *uuid = malloc(sizeof(struct bt_uuid_16));
		if (uuid == NULL) {
			return -ENOMEM;
		}
		/* Initialize 16-bit UUID */
		uuid->uuid.type = BT_UUID_TYPE_16;
		uuid->val = src->u16;
		svc->bt_uuid_storage.uuid_16 = uuid;
	} else if (src->type == AT_BLE_UUID_TYPE_128) {
		/* Allocate 128-bit UUID */
		struct bt_uuid_128 *uuid = malloc(sizeof(struct bt_uuid_128));
		if (uuid == NULL) {
			return -ENOMEM;
		}
		/* Initialize 128-bit UUID */
		uuid->uuid.type = BT_UUID_TYPE_128;
		/* Zephyr stores 128-bit UUIDs in little-endian format */
		/* gatt_server_parse_uuid() stores bytes in normal order (index 0 = first byte) */
		/* but Zephyr expects them in reverse order (like at_ble_uuid_parse_hex does) */
		/* So we need to reverse the byte order when copying */
		for (int i = 0; i < 16; i++) {
			uuid->val[i] = src->u128[15 - i];
		}
		svc->bt_uuid_storage.uuid_128 = uuid;
	} else {
		return -EINVAL;
	}

	return 0;
}

/* Get bt_uuid pointer from service */
static const struct bt_uuid *gatt_server_get_bt_uuid(const struct gatt_server_service *svc)
{
	if (svc == NULL) {
		return NULL;
	}
	if (svc->uuid.type == AT_BLE_UUID_TYPE_16) {
		return &svc->bt_uuid_storage.uuid_16->uuid;
	} else if (svc->uuid.type == AT_BLE_UUID_TYPE_128) {
		return &svc->bt_uuid_storage.uuid_128->uuid;
	}
	return NULL;
}

/* UUID storage for characteristics/descriptors (linked list) */
struct gatt_server_uuid_storage {
	struct gatt_server_uuid_storage *next;
	union {
		struct bt_uuid_16 uuid_16;
		struct bt_uuid_128 uuid_128;
	} u;
	enum at_ble_uuid_type type;
};

/* Convert at_ble_uuid to bt_uuid for characteristic/descriptor */
/* Note: UUIDs are stored in a linked list and must be freed after unregistration */
static int gatt_server_convert_char_uuid(const struct at_ble_uuid *src, const struct bt_uuid **dst,
					 struct gatt_server_uuid_storage **storage_list)
{
	if (src == NULL || dst == NULL || storage_list == NULL) {
		return -EINVAL;
	}

	struct gatt_server_uuid_storage *storage = malloc(sizeof(struct gatt_server_uuid_storage));
	if (storage == NULL) {
		return -ENOMEM;
	}

	if (src->type == AT_BLE_UUID_TYPE_16) {
		/* Initialize 16-bit UUID */
		storage->u.uuid_16.uuid.type = BT_UUID_TYPE_16;
		storage->u.uuid_16.val = src->u16;
		*dst = &storage->u.uuid_16.uuid;
		storage->type = AT_BLE_UUID_TYPE_16;
	} else if (src->type == AT_BLE_UUID_TYPE_128) {
		/* Initialize 128-bit UUID */
		storage->u.uuid_128.uuid.type = BT_UUID_TYPE_128;
		/* gatt_server_parse_uuid() stores bytes in normal order (index 0 = first byte) */
		/* but Zephyr expects them in reverse order (like at_ble_uuid_parse_hex does) */
		/* So we need to reverse the byte order when copying */
		for (int i = 0; i < 16; i++) {
			storage->u.uuid_128.val[i] = src->u128[15 - i];
		}
		*dst = &storage->u.uuid_128.uuid;
		storage->type = AT_BLE_UUID_TYPE_128;
	} else {
		free(storage);
		return -EINVAL;
	}

	/* Add to storage list */
	storage->next = *storage_list;
	*storage_list = storage;

	return 0;
}

/* Characteristic read callback */
static ssize_t gatt_char_read_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				  void *buf, uint16_t len, uint16_t offset)
{
	struct gatt_server_char *ch = (struct gatt_server_char *)attr->user_data;

	if (ch == NULL || ch->value_data == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}

	if (offset >= ch->value_len) {
		return 0; /* End of data */
	}

	size_t to_copy = len;
	if (offset + to_copy > ch->value_len) {
		to_copy = ch->value_len - offset;
	}

	memcpy(buf, &ch->value_data[offset], to_copy);

	/* Check if GATTSRD event is enabled (use cached value to avoid stack overflow) */
	if (gattsrd_event_enabled) {
		/* Only send event at start of read (offset == 0) to avoid multiple events for long reads */
		if (offset == 0) {
			/* Find connection slot */
			struct conn_slot *slot = conn_slot_find_by_conn(conn);
			if (slot != NULL) {
				/* Find service and characteristic indices */
				uint16_t svc_idx, char_idx;
				gatt_find_char_indices(ch, &svc_idx, &char_idx);

				if (svc_idx != 0xFFFF && char_idx != 0xFFFF) {
					/* Queue work to send GATTSRD event (defer to work queue to avoid stack overflow) */
					struct gatt_server_read_msg msg;
					msg.slot_id = slot->id;
					msg.svc_idx = svc_idx;
					msg.char_idx = char_idx;
					msg.desc_idx = 0;
					msg.has_desc = false;
					/* Include full characteristic value (up to buffer size limit) */
					msg.data_len = (ch->value_len > sizeof(msg.data)) ? sizeof(msg.data) : ch->value_len;
					memcpy(msg.data, ch->value_data, msg.data_len);

					/* Try to queue the message (non-blocking) */
					if (k_msgq_put(&gatt_server_read_msgq, &msg, K_NO_WAIT) == 0) {
						k_work_submit(&gatt_server_read_work);
					}
				}
			}
		}
	}

	return to_copy;
}

/* Helper function to find service and characteristic indices from gatt_server_char */
static void gatt_find_char_indices(struct gatt_server_char *ch, uint16_t *svc_idx, uint16_t *char_idx)
{
	*svc_idx = 0xFFFF;
	*char_idx = 0xFFFF;

	if (ch == NULL) {
		return;
	}

	/* Search through all services to find which one contains this characteristic */
	struct gatt_server_service *svc = gatt_server_services;
	uint16_t svc_index = 0;

	while (svc != NULL) {
		struct gatt_server_char *ch_iter = svc->characteristics;
		uint16_t char_index = 0;

		while (ch_iter != NULL) {
			if (ch_iter == ch) {
				*svc_idx = svc_index;
				*char_idx = char_index;
				return;
			}
			ch_iter = ch_iter->next;
			char_index++;
		}

		svc = svc->next;
		svc_index++;
	}
}

/* Helper function to find service, characteristic, and descriptor indices from gatt_server_desc */
static void gatt_find_desc_indices(struct gatt_server_desc *desc, uint16_t *svc_idx, uint16_t *char_idx, uint16_t *desc_idx)
{
	*svc_idx = 0xFFFF;
	*char_idx = 0xFFFF;
	*desc_idx = 0xFFFF;

	if (desc == NULL) {
		return;
	}

	/* Search through all services to find which one contains this descriptor */
	struct gatt_server_service *svc = gatt_server_services;
	uint16_t svc_index = 0;

	while (svc != NULL) {
		struct gatt_server_char *ch = svc->characteristics;
		uint16_t char_index = 0;

		while (ch != NULL) {
			struct gatt_server_desc *desc_iter = ch->descriptors;
			uint16_t desc_index = 0;

			while (desc_iter != NULL) {
				if (desc_iter == desc) {
					*svc_idx = svc_index;
					*char_idx = char_index;
					*desc_idx = desc_index;
					return;
				}
				desc_iter = desc_iter->next;
				desc_index++;
			}

			ch = ch->next;
			char_index++;
		}

		svc = svc->next;
		svc_index++;
	}
}

/* Characteristic write callback */
static ssize_t gatt_char_write_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				  const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	struct gatt_server_char *ch = (struct gatt_server_char *)attr->user_data;

	if (ch == NULL || ch->value_data == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}

	if (offset + len > ch->value_len) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	memcpy(&ch->value_data[offset], buf, len);

	/* Find connection slot */
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	if (slot != NULL) {
		/* Find service and characteristic indices */
		uint16_t svc_idx, char_idx;
		gatt_find_char_indices(ch, &svc_idx, &char_idx);

		if (svc_idx != 0xFFFF && char_idx != 0xFFFF) {
			/* Queue work to send GATTSWR event (defer to work queue to avoid stack overflow) */
			struct gatt_server_write_msg msg;
			msg.slot_id = slot->id;
			msg.svc_idx = svc_idx;
			msg.char_idx = char_idx;
			msg.desc_idx = 0;
			msg.has_desc = false;
			/* Check if this is a write without response (write command) */
			msg.is_write_without_response = (flags & BT_GATT_WRITE_FLAG_CMD) != 0;
			msg.uuid = ch->uuid;
			/* Limit data size to message buffer size */
			msg.data_len = (len > sizeof(msg.data)) ? sizeof(msg.data) : len;
			memcpy(msg.data, buf, msg.data_len);

			/* Try to queue the message (non-blocking) */
			if (k_msgq_put(&gatt_server_write_msgq, &msg, K_NO_WAIT) == 0) {
				k_work_submit(&gatt_server_write_work);
			}
		}
	}

	return len;
}

/* Descriptor read callback */
static ssize_t gatt_desc_read_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				  void *buf, uint16_t len, uint16_t offset)
{
	struct gatt_server_desc *desc = (struct gatt_server_desc *)attr->user_data;

	if (desc == NULL || desc->value_data == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}

	if (offset >= desc->value_len) {
		return 0; /* End of data */
	}

	size_t to_copy = len;
	if (offset + to_copy > desc->value_len) {
		to_copy = desc->value_len - offset;
	}

	memcpy(buf, &desc->value_data[offset], to_copy);

	/* Check if GATTSRD event is enabled (use cached value to avoid stack overflow) */
	if (gattsrd_event_enabled) {
		/* Only send event at start of read (offset == 0) to avoid multiple events for long reads */
		if (offset == 0) {
			/* Find connection slot */
			struct conn_slot *slot = conn_slot_find_by_conn(conn);
			if (slot != NULL) {
				/* Find service, characteristic, and descriptor indices */
				uint16_t svc_idx, char_idx, desc_idx;
				gatt_find_desc_indices(desc, &svc_idx, &char_idx, &desc_idx);

				if (svc_idx != 0xFFFF && char_idx != 0xFFFF && desc_idx != 0xFFFF) {
					/* Queue work to send GATTSRD event (defer to work queue to avoid stack overflow) */
					struct gatt_server_read_msg msg;
					msg.slot_id = slot->id;
					msg.svc_idx = svc_idx;
					msg.char_idx = char_idx;
					msg.desc_idx = desc_idx;
					msg.has_desc = true;
					/* Include full descriptor value (up to buffer size limit) */
					msg.data_len = (desc->value_len > sizeof(msg.data)) ? sizeof(msg.data) : desc->value_len;
					memcpy(msg.data, desc->value_data, msg.data_len);

					/* Try to queue the message (non-blocking) */
					if (k_msgq_put(&gatt_server_read_msgq, &msg, K_NO_WAIT) == 0) {
						k_work_submit(&gatt_server_read_work);
					}
				}
			}
		}
	}

	return to_copy;
}

/* Descriptor write callback */
static ssize_t gatt_desc_write_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				   const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	struct gatt_server_desc *desc = (struct gatt_server_desc *)attr->user_data;

	if (desc == NULL || desc->value_data == NULL) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}

	if (offset + len > desc->value_len) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	memcpy(&desc->value_data[offset], buf, len);

	/* Find connection slot */
	struct conn_slot *slot = conn_slot_find_by_conn(conn);
	if (slot != NULL) {
		/* Find service, characteristic, and descriptor indices */
		uint16_t svc_idx, char_idx, desc_idx;
		gatt_find_desc_indices(desc, &svc_idx, &char_idx, &desc_idx);

		if (svc_idx != 0xFFFF && char_idx != 0xFFFF && desc_idx != 0xFFFF) {
			/* Queue work to send GATTSWR event (defer to work queue to avoid stack overflow) */
			struct gatt_server_write_msg msg;
			msg.slot_id = slot->id;
			msg.svc_idx = svc_idx;
			msg.char_idx = char_idx;
			msg.desc_idx = desc_idx;
			msg.has_desc = true;
			/* Check if this is a write without response (write command) */
			msg.is_write_without_response = (flags & BT_GATT_WRITE_FLAG_CMD) != 0;
			msg.uuid = desc->uuid;
			/* Limit data size to message buffer size */
			msg.data_len = (len > sizeof(msg.data)) ? sizeof(msg.data) : len;
			memcpy(msg.data, buf, msg.data_len);

			/* Try to queue the message (non-blocking) */
			if (k_msgq_put(&gatt_server_write_msgq, &msg, K_NO_WAIT) == 0) {
				k_work_submit(&gatt_server_write_work);
			}
		}
	}

	return len;
}

/* CCCD changed callback */
static void gatt_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	if (attr == NULL || attr->user_data == NULL) {
		return;
	}

	/* Get the CCCD managed user data structure */
	struct bt_gatt_ccc_managed_user_data *ccc_data =
		(struct bt_gatt_ccc_managed_user_data *)attr->user_data;

	/* Find which characteristic this CCCD belongs to by searching through services */
	struct gatt_server_service *svc = gatt_server_services;
	uint16_t svc_idx = 0;
	struct gatt_server_char *found_ch = NULL;
	uint16_t found_svc_idx = 0xFFFF;
	uint16_t found_char_idx = 0xFFFF;

	while (svc != NULL && found_ch == NULL) {
		struct gatt_server_char *ch = svc->characteristics;
		uint16_t char_idx = 0;

		while (ch != NULL && found_ch == NULL) {
			/* Check if this characteristic has notify/indicate properties */
			if (ch->properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE)) {
				/* Check if this characteristic's CCCD matches the attribute */
				/* We need to check the registered service's attributes */
				if (svc->bt_service != NULL && svc->bt_service->attrs != NULL) {
					/* Search through attributes to find the CCCD */
					for (size_t i = 0; i < svc->bt_service->attr_count; i++) {
						if (svc->bt_service->attrs[i].user_data == ccc_data) {
							/* Found the characteristic */
							found_ch = ch;
							found_svc_idx = svc_idx;
							found_char_idx = char_idx;
							break;
						}
					}
				}
			}
			ch = ch->next;
			char_idx++;
		}
		svc = svc->next;
		svc_idx++;
	}

	if (found_ch == NULL) {
		/* Could not find the characteristic */
		return;
	}

	/* Iterate through all active connections to find which ones have subscriptions */
	for (size_t i = 0; i < ARRAY_SIZE(conn_slots); i++) {
		struct conn_slot *slot = &conn_slots[i];
		if (!slot->in_use || slot->conn == NULL) {
			continue;
		}

		/* Get connection info (local identity + peer) */
		struct bt_conn_info info;
		if (bt_conn_get_info(slot->conn, &info) != 0) {
			continue;
		}
		uint8_t local_id = info.id;
		const bt_addr_le_t *addr = bt_conn_get_dst(slot->conn);
		if (addr == NULL) {
			continue;
		}

		/* Check if this connection has a subscription in the CCCD cfg array */
		uint16_t conn_value = 0;
		bool found_cfg = false;
		for (size_t j = 0; j < BT_GATT_CCC_MAX; j++) {
			/* Check if this cfg entry matches the connection */
			/* Compare peer address and local identity */
			if (ccc_data->cfg[j].id == local_id &&
			    bt_addr_le_cmp(&ccc_data->cfg[j].peer, addr) == 0) {
				conn_value = ccc_data->cfg[j].value;
				found_cfg = true;
				break;
			}
		}

		/* Only send event if this connection has a subscription entry */
		if (!found_cfg) {
			continue;
		}

		/* Determine subscription state */
		bool subscribed = (conn_value != 0);
		uint8_t sub_type = 0;
		if (conn_value & BT_GATT_CCC_NOTIFY) {
			sub_type = 1; /* notifications */
		} else if (conn_value & BT_GATT_CCC_INDICATE) {
			sub_type = 2; /* indications */
		}

		/* Queue the subscription event */
		struct gatt_server_sub_msg msg;
		msg.slot_id = slot->id;
		msg.svc_idx = found_svc_idx;
		msg.char_idx = found_char_idx;
		msg.subscribed = subscribed;
		msg.type = sub_type;

		if (k_msgq_put(&gatt_server_sub_msgq, &msg, K_NO_WAIT) == 0) {
			k_work_submit(&gatt_server_sub_work);
		}
	}

	ARG_UNUSED(value); /* value is the highest value across all connections */
}

/* Clean up CCCD cfg entries for a disconnected connection */
static void gatt_server_cleanup_ccc_for_conn(struct bt_conn *conn)
{
	if (conn == NULL) {
		return;
	}

	/* Get connection info before it's invalidated */
	struct bt_conn_info info;
	if (bt_conn_get_info(conn, &info) != 0) {
		return;
	}
	uint8_t local_id = info.id;
	const bt_addr_le_t *conn_addr = bt_conn_get_dst(conn);
	if (conn_addr == NULL) {
		return;
	}

	/* Iterate through all registered services */
	struct gatt_server_service *svc = gatt_server_services;
	while (svc != NULL) {
		/* Check if this service is registered and has attributes */
		if (svc->bt_service != NULL && svc->bt_service->attrs != NULL) {
			/* Iterate through all attributes in this service */
			for (size_t i = 0; i < svc->bt_service->attr_count; i++) {
				const struct bt_gatt_attr *attr = &svc->bt_service->attrs[i];
				
				/* Check if this is a CCCD attribute */
				if (attr->uuid != NULL && 
				    bt_uuid_cmp(attr->uuid, (const struct bt_uuid *)&gatt_ccc_uuid) == 0) {
					/* Get the CCCD managed user data structure */
					struct bt_gatt_ccc_managed_user_data *ccc_data =
						(struct bt_gatt_ccc_managed_user_data *)attr->user_data;
					
					if (ccc_data != NULL) {
						/* Clear cfg entries that match this connection */
						for (size_t j = 0; j < BT_GATT_CCC_MAX; j++) {
							/* Match by local identity and peer address */
							if (ccc_data->cfg[j].id == local_id &&
							    (conn_addr != NULL &&
							     bt_addr_le_cmp(&ccc_data->cfg[j].peer, conn_addr) == 0)) {
								/* Clear this cfg entry */
								memset(&ccc_data->cfg[j], 0, sizeof(ccc_data->cfg[j]));
								ccc_data->cfg[j].id = BT_ID_DEFAULT;
							}
						}
						
						/* Recalculate the highest value across all remaining connections */
						uint16_t max_value = 0;
						for (size_t j = 0; j < BT_GATT_CCC_MAX; j++) {
							if (ccc_data->cfg[j].value > max_value) {
								max_value = ccc_data->cfg[j].value;
							}
						}
						ccc_data->value = max_value;
					}
				}
			}
		}
		svc = svc->next;
	}
}

/* Free CCCD structures from attribute array */
static void gatt_server_free_ccc_structures(struct bt_gatt_attr *attrs, size_t attr_count)
{
	if (attrs == NULL) {
		return;
	}

	for (size_t i = 0; i < attr_count; i++) {
		if (attrs[i].uuid != NULL && bt_uuid_cmp(attrs[i].uuid, (const struct bt_uuid *)&gatt_ccc_uuid) == 0) {
			/* This is a CCCD attribute, free its user_data structure */
			/* Note: cfg is an embedded array, not a pointer, so we only free the structure */
			struct bt_gatt_ccc_managed_user_data *ccc_data = 
				(struct bt_gatt_ccc_managed_user_data *)attrs[i].user_data;
			if (ccc_data != NULL) {
				free(ccc_data);
			}
		}
	}
}

/* Calculate total attribute count for a service */
static size_t gatt_server_calculate_attr_count(struct gatt_server_service *svc)
{
	if (svc == NULL) {
		return 0;
	}

	/* Primary service declaration: 1 attribute */
	size_t count = 1;

	/* For each characteristic */
	struct gatt_server_char *ch = svc->characteristics;
	while (ch != NULL) {
		/* BT_GATT_CHARACTERISTIC creates 2 attributes: declaration + value */
		count += 2;
		/* CCCD descriptor: 1 attribute (if notify or indicate) */
		if (ch->properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE)) {
			count++;
		}
		/* Custom descriptors */
		struct gatt_server_desc *desc = ch->descriptors;
		while (desc != NULL) {
			count++;
			desc = desc->next;
		}
		ch = ch->next;
	}

	return count;
}

/* Build attribute array for a service */
static int gatt_server_build_attr_array(struct gatt_server_service *svc, struct bt_gatt_attr **attrs_out, size_t *attr_count_out)
{
	if (svc == NULL || attrs_out == NULL || attr_count_out == NULL) {
		return -EINVAL;
	}

	/* Calculate attribute count */
	size_t attr_count = gatt_server_calculate_attr_count(svc);
	if (attr_count == 0) {
		return -EINVAL;
	}

	/* Allocate attribute array */
	struct bt_gatt_attr *attrs = malloc(sizeof(struct bt_gatt_attr) * attr_count);
	if (attrs == NULL) {
		return -ENOMEM;
	}

	memset(attrs, 0, sizeof(struct bt_gatt_attr) * attr_count);

	size_t attr_idx = 0;
	const struct bt_uuid *svc_uuid = gatt_server_get_bt_uuid(svc);
	if (svc_uuid == NULL) {
		free(attrs);
		return -EINVAL;
	}

	/* Initialize UUID storage list */
	svc->char_uuid_storage = NULL;

	/* Primary service declaration */
	/* bt_gatt_attr_read_service expects user_data to be a pointer to const struct bt_uuid */
	/* (not a bt_gatt_service_val pointer) */
	attrs[attr_idx].uuid = (const struct bt_uuid *)&gatt_primary_uuid;
	attrs[attr_idx].perm = BT_GATT_PERM_READ;
	/* Primary service declaration must use bt_gatt_attr_read_service */
	attrs[attr_idx].read = bt_gatt_attr_read_service;
	attrs[attr_idx].write = NULL;
	/* user_data must point directly to the service UUID, not to a bt_gatt_service_val */
	attrs[attr_idx].user_data = (void *)svc_uuid;
	attrs[attr_idx].handle = 0; /* Will be assigned by stack */
	attr_idx++;

	/* For each characteristic */
	struct gatt_server_char *ch = svc->characteristics;
	while (ch != NULL) {
		/* Convert characteristic UUID */
		const struct bt_uuid *char_uuid;
		int err = gatt_server_convert_char_uuid(&ch->uuid, &char_uuid, &svc->char_uuid_storage);
		if (err != 0) {
			/* Free already allocated UUIDs and attributes */
			free(attrs);
			return err;
		}

		/* Determine base permissions based on properties */
		uint8_t perm = 0;
		if (ch->properties & BT_GATT_CHRC_READ) {
			perm |= BT_GATT_PERM_READ;
		}
		if (ch->properties & BT_GATT_CHRC_WRITE) {
			perm |= BT_GATT_PERM_WRITE;
		}
		if (ch->properties & BT_GATT_CHRC_WRITE_WITHOUT_RESP) {
			perm |= BT_GATT_PERM_WRITE;
		}
		/* Apply security permission flags (encryption/authentication) */
		/* Note: ch->perm_flags contains READ_ENCRYPT/WRITE_ENCRYPT or READ_AUTHEN/WRITE_AUTHEN */
		/* These are applied in addition to the base READ/WRITE permissions */
		/* If perm_flags has encryption/auth, it replaces the base permissions for that operation */
		if (ch->perm_flags != 0) {
			/* If security flags are set, use them instead of base permissions */
			/* But we need to preserve the base permission type (READ vs WRITE) */
			uint8_t security_perm = 0;
			if (ch->properties & BT_GATT_CHRC_READ) {
				/* For read: use READ_ENCRYPT or READ_AUTHEN if perm_flags has them */
				if (ch->perm_flags & (BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_READ_AUTHEN)) {
					security_perm |= (ch->perm_flags & (BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_READ_AUTHEN));
				} else {
					security_perm |= BT_GATT_PERM_READ;
				}
			}
			if ((ch->properties & BT_GATT_CHRC_WRITE) || (ch->properties & BT_GATT_CHRC_WRITE_WITHOUT_RESP)) {
				/* For write: use WRITE_ENCRYPT or WRITE_AUTHEN if perm_flags has them */
				if (ch->perm_flags & (BT_GATT_PERM_WRITE_ENCRYPT | BT_GATT_PERM_WRITE_AUTHEN)) {
					security_perm |= (ch->perm_flags & (BT_GATT_PERM_WRITE_ENCRYPT | BT_GATT_PERM_WRITE_AUTHEN));
				} else {
					security_perm |= BT_GATT_PERM_WRITE;
				}
			}
			perm = security_perm;
		}

		/* Characteristic declaration */
		/* Allocate bt_gatt_chrc structure */
		struct bt_gatt_chrc *chrc = malloc(sizeof(struct bt_gatt_chrc));
		if (chrc == NULL) {
			free(attrs);
			return -ENOMEM;
		}
		memset(chrc, 0, sizeof(struct bt_gatt_chrc));
		chrc->uuid = char_uuid;
		chrc->value_handle = 0; /* Will be set by stack */
		chrc->properties = ch->properties;

		attrs[attr_idx].uuid = (const struct bt_uuid *)&gatt_chrc_uuid;
		attrs[attr_idx].perm = BT_GATT_PERM_READ;
		/* Characteristic declaration must use bt_gatt_attr_read_chrc */
		attrs[attr_idx].read = bt_gatt_attr_read_chrc;
		attrs[attr_idx].write = NULL;
		attrs[attr_idx].user_data = chrc;
		attrs[attr_idx].handle = 0;
		attr_idx++;

		/* Characteristic value */
		attrs[attr_idx].uuid = char_uuid;
		attrs[attr_idx].perm = perm;
		attrs[attr_idx].read = (ch->properties & BT_GATT_CHRC_READ) ? gatt_char_read_cb : NULL;
		attrs[attr_idx].write = ((ch->properties & BT_GATT_CHRC_WRITE) || (ch->properties & BT_GATT_CHRC_WRITE_WITHOUT_RESP)) ? gatt_char_write_cb : NULL;
		attrs[attr_idx].user_data = ch;
		attrs[attr_idx].handle = 0;
		attr_idx++;

		/* CCCD descriptor (if notify or indicate) */
		if (ch->properties & (BT_GATT_CHRC_NOTIFY | BT_GATT_CHRC_INDICATE)) {
			/* Allocate CCCD managed user data structure */
			/* Note: cfg is an embedded array in the structure, not a pointer */
			struct bt_gatt_ccc_managed_user_data *ccc_data = malloc(sizeof(struct bt_gatt_ccc_managed_user_data));
			if (ccc_data == NULL) {
				free(attrs);
				return -ENOMEM;
			}
			memset(ccc_data, 0, sizeof(struct bt_gatt_ccc_managed_user_data));

			/* Initialize CCCD structure */
			/* cfg is already part of the structure as an array, just initialize it */
			ccc_data->value = 0;
			ccc_data->cfg_changed = gatt_ccc_cfg_changed;
			ccc_data->cfg_write = NULL; /* Optional, not needed */
			ccc_data->cfg_match = NULL; /* Optional, not needed */

			attrs[attr_idx].uuid = (const struct bt_uuid *)&gatt_ccc_uuid;
			attrs[attr_idx].perm = BT_GATT_PERM_READ | BT_GATT_PERM_WRITE;
			/* CCCD attributes must use bt_gatt_attr_read_ccc and bt_gatt_attr_write_ccc */
			/* These are the standard Zephyr callbacks for managed CCCD attributes */
			attrs[attr_idx].read = bt_gatt_attr_read_ccc;
			attrs[attr_idx].write = bt_gatt_attr_write_ccc;
			/* CCCD user_data points to managed user data structure */
			attrs[attr_idx].user_data = ccc_data;
			attrs[attr_idx].handle = 0;
			attr_idx++;
		}

		/* Custom descriptors */
		struct gatt_server_desc *desc = ch->descriptors;
		while (desc != NULL) {
		/* Convert descriptor UUID */
		const struct bt_uuid *desc_uuid;
		err = gatt_server_convert_char_uuid(&desc->uuid, &desc_uuid, &svc->char_uuid_storage);
		if (err != 0) {
			/* Free already allocated UUIDs and attributes */
			/* Free CCCD structures before freeing attribute array */
			gatt_server_free_ccc_structures(attrs, attr_idx);
			free(attrs);
			return err;
		}

			/* Descriptor */
			attrs[attr_idx].uuid = desc_uuid;
			attrs[attr_idx].perm = BT_GATT_PERM_READ | BT_GATT_PERM_WRITE;
			attrs[attr_idx].read = gatt_desc_read_cb;
			attrs[attr_idx].write = gatt_desc_write_cb;
			attrs[attr_idx].user_data = desc;
			attrs[attr_idx].handle = 0;
			attr_idx++;

			desc = desc->next;
		}

		ch = ch->next;
	}

	*attrs_out = attrs;
	*attr_count_out = attr_idx;
	return 0;
}

/* Free UUID storage for a service */
static void gatt_server_free_uuid_storage(struct gatt_server_service *svc)
{
	if (svc == NULL) {
		return;
	}

	/* Free service UUID */
	if (svc->uuid.type == AT_BLE_UUID_TYPE_16 && svc->bt_uuid_storage.uuid_16 != NULL) {
		free(svc->bt_uuid_storage.uuid_16);
		svc->bt_uuid_storage.uuid_16 = NULL;
	} else if (svc->uuid.type == AT_BLE_UUID_TYPE_128 && svc->bt_uuid_storage.uuid_128 != NULL) {
		free(svc->bt_uuid_storage.uuid_128);
		svc->bt_uuid_storage.uuid_128 = NULL;
	}

	/* Free characteristic/descriptor UUID storage */
	struct gatt_server_uuid_storage *storage = svc->char_uuid_storage;
	while (storage != NULL) {
		struct gatt_server_uuid_storage *next = storage->next;
		free(storage);
		storage = next;
	}
	svc->char_uuid_storage = NULL;
}

/* Public API: Register all composed GATT services */
int at_ble_gatts_register(void)
{
	struct gatt_server_service *svc = gatt_server_services;
	int first_err = 0;
	int registered_count = 0;

	/* Check if there are any services to register */
	if (svc == NULL) {
		return -ENOENT;
	}

	/* Check if any service is already registered */
	while (svc != NULL) {
		if (svc->registered) {
			return -EALREADY;
		}
		svc = svc->next;
	}

	/* Convert UUIDs and build attribute arrays for all services */
	svc = gatt_server_services;
	while (svc != NULL) {
		/* Convert service UUID */
		int err = gatt_server_convert_uuid(&svc->uuid, svc);
		if (err != 0) {
			first_err = err;
			goto cleanup;
		}

		/* Build attribute array */
		struct bt_gatt_attr *attrs = NULL;
		size_t attr_count = 0;
		err = gatt_server_build_attr_array(svc, &attrs, &attr_count);
		if (err != 0) {
			first_err = err;
			gatt_server_free_uuid_storage(svc);
			goto cleanup;
		}

		/* Allocate bt_gatt_service structure */
		struct bt_gatt_service *bt_svc = malloc(sizeof(struct bt_gatt_service));
		if (bt_svc == NULL) {
			/* Free CCCD structures before freeing attribute array */
			gatt_server_free_ccc_structures(attrs, attr_count);
			free(attrs);
			first_err = -ENOMEM;
			gatt_server_free_uuid_storage(svc);
			goto cleanup;
		}

		/* Zero the structure to initialize internal fields (especially sys_snode_t node) */
		memset(bt_svc, 0, sizeof(struct bt_gatt_service));
		bt_svc->attrs = attrs;
		bt_svc->attr_count = attr_count;

		/* Register service */
		err = bt_gatt_service_register(bt_svc);
		if (err != 0) {
			/* Free CCCD structures before freeing attribute array */
			gatt_server_free_ccc_structures(attrs, attr_count);
			free(attrs);
			free(bt_svc);
			first_err = err;
			gatt_server_free_uuid_storage(svc);
			goto cleanup;
		}

		/* Mark as registered */
		svc->registered = true;
		svc->bt_service = bt_svc;
		registered_count++;

		svc = svc->next;
	}

	return 0;

cleanup:
	/* Unregister all services that were successfully registered */
	svc = gatt_server_services;
	while (svc != NULL) {
		if (svc->registered && svc->bt_service != NULL) {
			bt_gatt_service_unregister(svc->bt_service);
			/* Free CCCD structures before freeing attribute array */
			if (svc->bt_service->attrs != NULL) {
				gatt_server_free_ccc_structures(svc->bt_service->attrs, svc->bt_service->attr_count);
				free(svc->bt_service->attrs);
			}
			free(svc->bt_service);
			svc->bt_service = NULL;
			svc->registered = false;
		}
		gatt_server_free_uuid_storage(svc);
		svc = svc->next;
	}

	return first_err;
}

int at_ble_set_device_name(const char *name_str, bool fmt_ascii)
{
#if defined(CONFIG_BT_DEVICE_NAME_DYNAMIC)
	if (name_str == NULL) {
		return -EINVAL;
	}

	/* BLE spec allows up to 248 bytes for device name, but use a reasonable limit */
	/* CONFIG_BT_DEVICE_NAME_MAX may not be defined, so use a fixed size */
#define MAX_DEVICE_NAME_LEN 248
	char device_name[MAX_DEVICE_NAME_LEN + 1];
	size_t name_len = 0;

	if (fmt_ascii) {
		/* ASCII format: copy directly, but check length */
		size_t len = strlen(name_str);
		if (len > MAX_DEVICE_NAME_LEN) {
			return -ERANGE;
		}
		memcpy(device_name, name_str, len);
		device_name[len] = '\0';
		name_len = len;
	} else {
		/* Hex format: convert hex string to bytes */
		size_t hex_len = strlen(name_str);
		if (hex_len == 0 || hex_len % 2 != 0) {
			return -EINVAL;
		}
		if (hex_len / 2 > MAX_DEVICE_NAME_LEN) {
			return -ERANGE;
		}

		/* Convert hex string to bytes */
		for (size_t i = 0; i < hex_len; i += 2) {
			char hex_byte[3] = {name_str[i], name_str[i + 1], '\0'};
			char *endptr;
			unsigned long value = strtoul(hex_byte, &endptr, 16);
			if (endptr != hex_byte + 2 || value > 255) {
				return -EINVAL;
			}
			device_name[name_len++] = (uint8_t)value;
		}
		device_name[name_len] = '\0';
	}

	/* Set the device name using Zephyr API */
	int err = bt_set_name(device_name);
	if (err != 0) {
		return err;
	}

	return 0;
#undef MAX_DEVICE_NAME_LEN
#else
	/* CONFIG_BT_DEVICE_NAME_DYNAMIC not enabled - device name cannot be changed at runtime */
	ARG_UNUSED(name_str);
	ARG_UNUSED(fmt_ascii);
	return -ENOTSUP;
#endif /* CONFIG_BT_DEVICE_NAME_DYNAMIC */
}

