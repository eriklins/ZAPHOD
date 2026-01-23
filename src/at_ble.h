/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * BLE API header
 *
 * This header defines the public API for BLE operations including scanning,
 * connections, GATT client/server operations, VSP mode, and security.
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

#ifndef AT_BLE_H__
#define AT_BLE_H__

#include <zephyr/kernel.h>
#include <stdint.h>
#include <stdbool.h>
#include <zephyr/bluetooth/conn.h>

#define AT_BLE_CONN_INDEX_ANY 0xFF

enum at_ble_output_format {
	AT_BLE_OUTPUT_FORMAT_COMPACT = 0,
	AT_BLE_OUTPUT_FORMAT_FULL,
};

enum at_gatt_write_mode {
	AT_GATT_WRITE_MODE_AUTO = 0,
	AT_GATT_WRITE_MODE_REQUEST,
	AT_GATT_WRITE_MODE_COMMAND,
};

enum at_gatt_subscribe_type {
	AT_GATT_SUBSCRIBE_TYPE_NOTIFY = 0,
	AT_GATT_SUBSCRIBE_TYPE_INDICATE,
	AT_GATT_SUBSCRIBE_TYPE_BOTH,
};

enum at_pairing_method {
	AT_PAIRING_METHOD_NONE = 0,
	AT_PAIRING_METHOD_JUSTWORKS,
	AT_PAIRING_METHOD_PASSKEY_ENTRY,
	AT_PAIRING_METHOD_PASSKEY_DISPLAY,
	AT_PAIRING_METHOD_PASSKEY_CONFIRM,
	AT_PAIRING_METHOD_OOB,
};

int at_ble_init(void);
int at_ble_scan_start(uint32_t timeout_sec);
int at_ble_scan_stop(void);
bool at_ble_is_scanning(void);
int at_ble_scan_set_phy(uint8_t phy);
int at_ble_filter_set_rssi(int8_t rssi_threshold);
int at_ble_filter_set_mac(const uint8_t *mac_addr);
int at_ble_filter_clear_mac(void);
int at_ble_filter_set_name(const char *name);
int at_ble_filter_clear_name(void);
int at_ble_filter_set_dups(bool show_dups);
int at_ble_set_output_format(enum at_ble_output_format format);
int at_ble_filter_clear_all(void);
int at_ble_connect(const uint8_t *mac_addr, uint8_t phy, uint8_t addr_type);
int at_ble_connect_vsp(const uint8_t *mac_addr, uint8_t phy, uint8_t addr_type);
int at_ble_disconnect(uint8_t slot_id);
int at_ble_disconnect_vsp(void);
int at_ble_gattquery(uint8_t slot_id);
int at_ble_gattread(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx, uint16_t desc_idx,
		    bool desc_idx_valid, bool fmt_ascii);
int at_ble_gattwrite(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx, uint16_t desc_idx,
		     bool desc_idx_valid, const uint8_t *data, uint16_t data_len,
		     enum at_gatt_write_mode mode);
int at_ble_gattsubscribe(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx,
			 enum at_gatt_subscribe_type type, bool fmt_ascii);
int at_ble_gattunsubscribe(uint8_t slot_id, uint16_t svc_idx, uint16_t char_idx);
bool at_ble_is_vsp_mode_active(void);
void at_ble_vsp_trigger_uart_forward(void);
int at_ble_pairing_start(uint8_t slot_id, bt_security_t level);
int at_ble_pairing_respond(uint8_t slot_id, const char *action, unsigned int passkey,
			   const uint8_t *oob_local, const uint8_t *oob_remote);
int at_ble_pairing_query(uint8_t slot_id, bt_security_t *out_level, bool *out_bonded);
/* Apply default PHY preference (ATS default_phy) */
void at_ble_apply_default_phy_setting(void);
/* Re-register auth callbacks based on current iocap setting */
void at_ble_reregister_auth_callbacks(void);
/* Apply bondable setting from ATS configuration */
void at_ble_apply_bondable_setting(void);
/* Apply gattsrd_event setting from ATS configuration */
void at_ble_apply_gattsrd_event_setting(void);
/* Apply VSP peripheral settings */
void at_ble_apply_vsp_periph_setting(void);
/* Apply gpio_conn setting from ATS configuration */
void at_ble_apply_gpio_conn_setting(void);
/* Apply gpio_ovfl setting from ATS configuration */
void at_ble_apply_gpio_ovfl_setting(void);
/* Apply vsp_discon setting from ATS configuration */
void at_ble_apply_vsp_discon_setting(void);
/* Apply passkey setting from ATS configuration */
void at_ble_apply_passkey_setting(void);
/* Apply TX power setting from ATS configuration
 * Returns the actual TX power set by the controller (may differ from requested)
 * Returns error code on failure
 */
int at_ble_apply_tx_power_setting(int8_t *actual_tx_power_out);
#if defined(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL)
/* Get current TX power from controller (returns actual TX power in dBm) */
int at_ble_get_tx_power(int8_t *tx_power_out);
#endif /* CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL */
/* Trigger GPIO overflow indicator (called from UART overflow detection) */
void at_ble_trigger_gpio_ovfl(void);
/* Apply vsp_autoconnect setting from ATS configuration */
void at_ble_apply_vsp_autoconnect(void);
/* Check if vsp_autoconnect is enabled */
bool at_ble_is_vsp_autoconnect_enabled(void);
/* Check if there are active non-VSP connections */
bool at_ble_has_active_non_vsp_connections(void);
uint8_t at_get_supported_phys(void);
int at_ble_bond_delete(const uint8_t *mac_addr);
int at_ble_bond_delete_all(void);
int at_ble_bond_list(void);
int at_ble_bond_test(const uint8_t *mac_addr);
int at_ble_req_mtu(uint8_t slot_id);
int at_ble_req_dle(uint8_t slot_id);
int at_ble_get_conn_param(uint8_t slot_id, const char *param_name, char *value_str, size_t value_str_len);
int at_ble_req_phy(uint8_t slot_id, uint8_t phy);
int at_ble_adv_add(bool is_scan_response, uint8_t type, const char *fmt, const char *data_str, size_t *out_index);
int at_ble_adv_change(bool is_scan_response, size_t index, const char *fmt, const char *data_str);
int at_ble_adv_clear(bool is_scan_response, bool clear_both);
int at_ble_adv_start(const char *adv_type_str, uint32_t interval_ms, uint8_t phy);
int at_ble_adv_stop(void);
int at_ble_adv_restart(void);
int at_ble_eadv_start(const char *adv_type_str, uint32_t interval_ms, uint8_t phy);
int at_ble_eadv_stop(void);
int at_ble_adv_save(bool is_scan_response, bool save_both);
int at_ble_adv_load(bool is_scan_response, bool load_both);
int at_ble_adv_delete(bool is_scan_response, bool delete_both);
int at_ble_gatts_add_service(const char *uuid_str, uint16_t *out_svc_index);
int at_ble_gatts_add_char(uint16_t svc_index, const char *uuid_str, uint8_t properties,
			  uint16_t value_len, uint8_t perm_flags, uint16_t *out_char_index);
int at_ble_gatts_add_desc(uint16_t svc_index, uint16_t char_index, const char *uuid_str,
			  uint16_t value_len, uint16_t *out_desc_index);
int at_ble_gatts_parse_properties(const char *props_str, uint8_t *properties);
int at_ble_gatts_parse_permissions(const char *perm_str, uint8_t *perm_flags);
int at_ble_gatts_register(void);
int at_ble_gatts_update_char(uint16_t svc_index, uint16_t char_index, const char *data_str, bool fmt_ascii);
int at_ble_set_device_name(const char *name_str, bool fmt_ascii);

#endif /* AT_BLE_H__ */

