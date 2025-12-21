# ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices

A Zephyr-based AT command interface application for BLE modules.

Version: 0.4.0, Author: Erik Lins  <!-- Auto-updated by build_all.sh from src/version.h -->

**Quick Start Guide**: See the [ZAPHOD Quick Start Guide](https://github.com/eriklins/ZAPHOD/blob/main/QSG.md) for a comprehensive introduction with command sequences for common use-cases.

# Table of Contents

- [Overview](#overview)
- [AT Commands](#at-commands)
  - [Basic Commands](#basic-commands)
     - [Get System Information](#get-system-information)
     - [Set Configration Parameters](#set-configration-parameters)
        - [Configuration Parameters](#configuration-parameters)
  - [BLE Central Role Commands](#ble-central-role-commands)
     - [Scan Commands](#scan-commands)
     - [Connect Commands](#connect-commands)
     - [GATT Client Commands](#gatt-client-commands)
     - [Virtual Serial Port (VSP) Commands](#virtual-serial-port-vsp-commands)
  - [BLE Peripheral Role Commands](#ble-peripheral-role-commands)
     - [Advertising Commands](#advertising-commands)
     - [Extended Advertising Commands](#extended-advertising-commands)
     - [GATT Server Commands](#gatt-server-commands)
  - [BLE Central or Peripheral Role Commands](#ble-central-or-peripheral-role-commands)
     - [Connection Parameter Commands](#connection-parameter-commands)
     - [Pairing Commands](#pairing-commands)
     - [Bonding Commands](#bonding-commands)
  - [NFC Tag Emulation Commands](#nfc-tag-emulation-commands)
  - [GPIO Runtime Commands (non-persistent)](#gpio-runtime-commands-non-persistent)
  - [Asynchronous Events](#asynchronous-events)
     - [Connection Events](#connection-events)
     - [GATT Client Events](#gatt-client-events)
     - [GATT Server Events](#gatt-server-events)
     - [Pairing/Bonding Events](#pairingbonding-events)
     - [Virtual Serial Port (VSP) Events](#virtual-serial-port-vsp-events)
     - [GPIO Pin Events](#gpio-pin-events)
     - [NFC Events](#nfc-events)
- [Command Format](#command-format)
- [Usage Example](#usage-example)
- [Hardware](#hardware)
  - [Tested Platforms and Boards](#tested-platforms-and-boards)
     - [Ezurio BL54L15 DVK](#ezurio-bl54l15-dvk)
     - [Ezurio BL652 DVK](#ezurio-bl652-dvk)
     - [Ezurio BL653 DVK](#ezurio-bl653-dvk)
     - [Ezurio BL654 DVK](#ezurio-bl654-dvk)
     - [Ezurio BL654 USB Dongle](#ezurio-bl654-usb-dongle)
- [Project Structure](#project-structure)
- [Configuration](#configuration)
- [Building and Flashing](#building-and-flashing)
  - [Prerequisites](#prerequisites)
  - [Build](#build)
  - [Flash](#flash)
     - [BL654 USB Dongle Special Flashing Instructions](#bl654-usb-dongle-special-flashing-instructions)
- [Architecture](#architecture)
  - [Interrupt-Driven UART/USB CDC ACM Reception](#interrupt-driven-uartusb-cdc-acm-reception)
  - [Work Queue Processing](#work-queue-processing)
  - [Callback-Based API](#callback-based-api)
- [License](#license)

# Overview

This project implements a Zephyr-based BLE firmware with two primary operating modes:

- **AT Command Mode (default):** A rich AT command interface over UART for configuration, control, and event reporting. Commands cover scanning/connecting, GATT client/server operations, advertising data management, bonding and security, PHY requests, GPIO-driven connection indicator, and more. The design is interrupt-driven with work queues to keep the UART responsive even while BLE procedures run.
- **VSP (Virtual Serial Port) Mode:** A transparent UART-over-BLE data path using a configurable VSP service/characteristics. VSP works in both roles:
  - **Central VSP:** The device connects to a peer hosting the VSP service; UART data is bridged to/from the peer’s VSP RX/TX characteristics (notifications/indications for TX, writes for RX).
  - **Peripheral VSP:** The device hosts the VSP service itself (UUIDs configurable via ATS). Peers subscribe to TX (notify/indicate/read) and write to RX; UART traffic is bridged both directions.

**Key capabilities:**

- BLE central & peripheral roles with concurrent connections.
- GATT client: discover, read, write, subscribe (notify/indicate), MTU exchange.
- GATT server: dynamic services/characteristics, CCC handling, read/write events, configurable VSP hosting, configurable TX properties (`rd|not|ind`) and write mode preference.
- ATS settings: persistent configuration for advertising, scanning, PHY, security, VSP UUIDs/props, GPIO connection indicator, and more.
- VSP autoconnect: automatically scan and connect to a configured VSP server on boot, with automatic reconnection after disconnects.
- Asynchronous events: connection/disconnection, subscriptions, reads/writes, PHY changes, VSP mode activity, etc.
- UART: interrupt-driven RX/TX with break detection to exit VSP and drop the link.
- GPIO: persistent `ATS gpio_conn` for connection-driven output, `ATS gpio_ovfl` for UART RX/TX buffer overflow indication, plus runtime `AT+GPIOCFG/GET/SET` for configuring digital inputs/outputs (with optional pull-up/down/none) on available controllers. PWM/ADC are placeholders and return `ERROR` on this platform.
- NFC Type 2 Tag emulation on supported Nordic targets (e.g., BL54L15 DVK, BL653 DVK, BL654 DVK): configurable NDEF payload via AT commands (multiple TEXT/URI records with optional per-record language code) and optional NFC FIELD/DATA events on the AT UART.

Modes at a glance
- AT Command Mode: issue commands over UART, receive responses/events, use ATS for persistent config.
- VSP Mode (central/peripheral): transparent UART tunneling over BLE using the configured VSP service/characteristics.

# AT Commands

## Basic Commands

Core AT control and settings commands for general device management.

- `AT` - Test command, returns `OK`
- `AT Z` or `ATZ` - Software reset of the module

### Get System Information

Query runtime/device info and supported capabilities.

- `AT I ?` or `ATI ?` - List all available info keys (comma-separated)
- `AT I <name>` or `ATI<name>` - Get information/configuration (parameter required, case-insensitive; use `?` to list keys)
  - General information:
     - `name` - Returns identifier string
     - `board` - Returns board identifier
     - `app_ver` - Returns application version (major.minor.patch)
     - `zep_ver` - Returns Zephyr kernel version
  - BLE-related information:
     - `ble_mac` - Returns BLE MAC address (XXXXXXXXXXXX format, no colons)
     - `phys` - Returns supported PHYs as pipe-separated list (e.g., `1mphy|2mphy|lecoded`)
     - `max_conn` - Returns maximum simultaneous connections (`CONFIG_BT_MAX_CONN`)
     - `max_paired` - Returns bonding database size (`CONFIG_BT_MAX_PAIRED`)
     - `max_mtu` - Returns maximum MTU size that will be requested during MTU exchange (in bytes)
     - `dle_supported` - Returns `1` if Data Length Extension (DLE) is supported, `0` otherwise (only available if `CONFIG_BT_USER_DATA_LEN_UPDATE` is enabled)
     - `max_dle` - Returns maximum Data Length Extension (DLE) size that will be requested (in bytes, from `CONFIG_BT_CTLR_DATA_LENGTH_MAX`). Returns `0` if DLE is not supported (config not set)

### Set Configration Parameters

Set or query persistent configuration values (ATS).

- `AT S <name>=<value>` or `ATS <name>=<value>` - Set configuration parameter (non-volatile storage)
  - `<name>` - Configuration parameter name (lowercase, e.g., `scan_interval`, `scan_window`)
  - `<value>` - Value to set
  - Returns `OK` on success
  - Example: `AT S scan_interval=96` sets scan interval to 96
- `AT S <name>=?` or `ATS <name>=?` - Query configuration parameter value
  - `<name>` - Configuration parameter name (lowercase, e.g., `scan_interval`, `scan_window`)
  - Returns the current value (no "OK" prefix)
  - Example: `AT S scan_interval=?` returns the current scan interval value
- `AT S <name>?` or `ATS <name>?` - Query configuration parameter range (min/default/max)
  - `<name>` - Configuration parameter name (lowercase, e.g., `scan_interval`, `scan_window`)
  - Returns the min, default, and max values in the format `<min>...<default>...<max>` (no "OK" prefix)
  - Example: `AT S scan_interval?` returns `0...96...16384` (min...default...max)
- `AT S ?` or `ATS ?` - List all available configuration parameter names
  - Returns a comma-separated list of all available configuration keys (no "OK" prefix)
  - Example: `AT S ?` returns `scan_interval, scan_window, scan_interval_coded, scan_window_coded, tx_power, slave_latency, ...`
- `AT S restore` or `ATS restore` - Restore all configuration parameters to their default values
  - Resets all settings to their default values and saves them to non-volatile storage
  - Returns `OK` on success
  - Example: `AT S restore` restores all settings to defaults

#### Configuration Parameters

- **BLE Connection Parameters:**
  - `scan_interval` - BLE scan interval (in units of 0.625ms, default: 96 = 60ms, range: 4-16384)
  - `scan_window` - BLE scan window (in units of 0.625ms, default: 48 = 30ms, range: 4-16384, must be <= scan_interval)
  - `scan_interval_coded` - BLE scan interval for coded PHY (in units of 0.625ms, default: 96 = 60ms, range: 4-16384)
  - `scan_window_coded` - BLE scan window for coded PHY (in units of 0.625ms, default: 48 = 30ms, range: 4-16384, must be <= scan_interval_coded)
  - `tx_power` - BLE TX power (in dBm, default: 0, range: -20 to +8)
  - `slave_latency` - BLE connection slave latency (default: 0, range: 0-499)
  - `conn_timeout` - BLE connection creation timeout (in seconds, default: 30, range: 1-655)
  - `sup_timeout` - BLE connection supervision timeout (in units of 10ms, default: 400 = 4000ms, range: 10-3200)
  - `conn_int_min` - BLE connection interval minimum (in units of 1.25ms, default: 24 = 30ms, range: 6-3200, must be <= conn_int_max)
  - `conn_int_max` - BLE connection interval maximum (in units of 1.25ms, default: 40 = 50ms, range: 6-3200, must be >= conn_int_min)
  - `default_phy` (string) - Default preferred PHY mask for new connections
     - Values: any combination of `1mphy`, `2mphy`, `lecoded` separated by `|` (e.g., `1mphy|lecoded`)
     - Default: `1mphy|2mphy|lecoded` (no preference)
- **BLE Pairing/Bonding Parameters:**
  - `iocap` - BLE I/O capability for pairing (string setting, default: `justworks`, values: `justworks`, `passkey_entry`, `passkey_display`, `passkey_compare`, `out-of-band`, multiple values can be separated by `|`)
     - `justworks` - No input/output capability (Just Works pairing)
     - `passkey_entry` - Keyboard-only capability (enter passkey on this device)
     - `passkey_display` - Display-only capability (display passkey on this device)
     - `passkey_compare` - Display Yes/No capability (numeric comparison - display and confirm passkey)
     - `out-of-band` - Out-of-band pairing support
     - Multiple values can be specified pipe-separated (e.g., `ATS iocap=justworks|passkey_entry|passkey_display`)
     - Example: `ATS iocap=?` returns the current I/O capability setting
     - Example: `ATS iocap=justworks|passkey_entry` sets multiple I/O capabilities
  - `bondable` - Enable/disable bonding support (string setting, default: `n`, values: `y|Y|n|N`)
     - `y` or `Y` - Enable bonding
     - `n` or `N` - Disable bonding (default)
     - When bonding is disabled, pairing will not create bonds even if both devices support it
     - Example: `ATS bondable=?` returns the current bondable setting
     - Example: `ATS bondable=n` disables bonding
     - Example: `ATS bondable=y` enables bonding
  - `passkey` - Fixed passkey for pairing (string setting, default: `random`, values: `random` or 6-digit number `000000-999999`)
     - `random` - Use random passkeys for each pairing session (default)
     - `000000-999999` - Use a fixed 6-digit passkey for all pairing sessions
     - When a fixed passkey is set, it will be used for all pairing sessions instead of generating random passkeys
     - The passkey is only used when `iocap` includes `passkey_display` or `passkey_entry`
     - **Security Note**: Using a fixed passkey reduces security as it can be guessed by unauthorized devices. Use random passkeys (default) for better security.
     - Example: `ATS passkey=?` returns the current passkey setting
     - Example: `ATS passkey=random` uses random passkeys (default)
     - Example: `ATS passkey=123456` sets a fixed passkey of 123456
     - Example: `ATS passkey=000000` sets a fixed passkey of 000000
- **BLE Advertising Parameters:**
  - `adv_autostart` - Automatically load saved advertisement data and start advertising on boot and after disconnect (string setting, default: `n`, values: `n|N|<adv_type>|<adv_int>`)
     - `n` or `N` - Disable autostart (default)
     - `<adv_type>|<adv_int>` - Enable autostart with specified advertising type and interval
       - `adv_type` - Advertising type: `ADV_IND`, `ADV_DIRECT_IND`, `ADV_SCAN_IND`, or `ADV_NONCONN_IND`
       - `adv_int` - Advertising interval in milliseconds (positive integer, typically 20-10240)
     - On startup, if not `n` or `N`, the system will:
       1. Load saved advertisement and scan response data (using `AT+ADVLOAD`)
       2. Start advertising with the specified type and interval (using `AT+ADVSTART`)
     - After a disconnect, if not `n` or `N`, the system will automatically restart advertising using the same procedure
     - If loading fails (e.g., no saved data), autostart is skipped (logged but non-fatal)
     - If starting advertising fails, autostart is skipped (logged but non-fatal)
     - Example: `ATS adv_autostart=?` returns the current autostart setting
     - Example: `ATS adv_autostart=n` disables autostart
     - Example: `ATS adv_autostart=ADV_IND|250` enables autostart with connectable undirected advertising at 250ms interval
- **BLE GATT Server Parameters:**
  - `gattsrd_event` - Enable/disable GATTSRD (GATT Server Read) events (string setting, default: `n`, values: `y|Y|n|N`)
     - `y` or `Y` - Enable GATTSRD events (sent when a GATT client reads a characteristic or descriptor)
     - `n` or `N` - Disable GATTSRD events (default)
     - When enabled, a `GATTSRD` event is sent asynchronously whenever a GATT client reads a characteristic or descriptor value
     - Example: `ATS gattsrd_event=?` returns the current setting
     - Example: `ATS gattsrd_event=y` enables GATTSRD events
     - Example: `ATS gattsrd_event=n` disables GATTSRD events
- **VSP Mode Parameters:**
  - `vsp_svc_uuid` - VSP (Virtual Serial Port) service UUID (string setting, default: Laird/Ezurio VSP Service `569a1101b87f490c92cb11ba5ea5167c`, format: 32 hex characters for 128-bit UUID)
     - Example: `ATS vsp_svc_uuid=?` returns the current VSP service UUID
     - Example: `ATS vsp_svc_uuid=569a1101b87f490c92cb11ba5ea5167c` sets the VSP service UUID
  - `vsp_tx_uuid` - VSP TX characteristic UUID for receiving data from BLE (string setting, default: Laird/Ezurio VSP TX FIFO `569a2000b87f490c92cb11ba5ea5167c`, format: 32 hex characters for 128-bit UUID)
     - This characteristic should support notifications or indications
     - Example: `ATS vsp_tx_uuid=?` returns the current VSP TX UUID
     - Example: `ATS vsp_tx_uuid=569a2000b87f490c92cb11ba5ea5167c` sets the VSP TX UUID
  - `vsp_rx_uuid` - VSP RX characteristic UUID for sending data to BLE (string setting, default: Laird/Ezurio VSP RX FIFO `569a2001b87f490c92cb11ba5ea5167c`, format: 32 hex characters for 128-bit UUID)
     - This characteristic should support write with response or write without response
     - Example: `ATS vsp_rx_uuid=?` returns the current VSP RX UUID
     - Example: `ATS vsp_rx_uuid=569a2001b87f490c92cb11ba5ea5167c` sets the VSP RX UUID
  - `vsp_wr_mode` - VSP write mode preference on the GATT client when RX characteristic on the GATT server supports both write types (string setting, default: `command`, values: `command|response`)
     - `command` - Use write without response (faster, lower latency, default)
     - `response` - Use write with response (more reliable, with acknowledgment)
     - This setting only applies when the RX characteristic on the server supports both write with response and write without response
     - If the characteristic only supports one type, that type is used regardless of this setting
     - Note: in `command` (write-without-response) mode, writes are fire-and-forget; on transient link/buffer errors, data may be dropped. Use `response` mode when reliability is required.
     - Example: `ATS vsp_wr_mode=?` returns the current VSP write mode (`command` or `response`)
     - Example: `ATS vsp_wr_mode=command` sets write mode to command (write without response)
     - Example: `ATS vsp_wr_mode=response` sets write mode to response (write with response)
  - `vsp_mode` - Enable peripheral-hosted VSP transparent UART service (string setting, default: `n`, values: `y|Y|n|N`)
     - `y` or `Y` - Register and host the VSP service/characteristics on this device as a peripheral; UART is bridged to VSP TX/RX when a peer subscribes and writes
     - `n` or `N` - Disable hosting the VSP service (default)
     - Example: `ATS vsp_mode=y` enables VSP peripheral mode
  - `vsp_tx_props` - TX characteristic properties for peripheral VSP (string setting, default: `not`, values: `rd|not|ind` in any combination)
     - `rd` - Enable read on TX characteristic
     - `not` - Enable notifications on TX characteristic
     - `ind` - Enable indications on TX characteristic
     - Combinations allowed, e.g., `rd|not|ind`, `rd|ind`, `not`, etc.
     - Example: `ATS vsp_tx_props=rd|not|ind`
  - `vsp_rx_props` - RX characteristic properties for peripheral VSP (string setting, default: `wrr`, values: `wrc|wrr` in any combination)
     - `wrc` - Enable write with response
     - `wrr` - Enable write without response
     - Combinations allowed: `wrc` (write with response only), `wrr` (write without response only), or `wrc|wrr` (both, client chooses via `vsp_wr_mode`)
     - Example: `ATS vsp_rx_props=?` returns `wrc|wrr`
     - Example: `ATS vsp_rx_props=wrr` sets RX to write-without-response only
     - Example: `ATS vsp_rx_props=wrc|wrr` enables both write types
  - `vsp_autoconnect` - Automatically scan and connect to a VSP server on boot (string setting, default: `n`, values: `n|N|<mac>[,timeout=<sec>][,type=<0|1>]`)
     - `n` or `N` - Disabled (default)
     - `<mac>` - 12-digit hex MAC address of the target VSP server (e.g., `001122334455`)
     - `timeout=<sec>` - Optional timeout in seconds (0-655, default: 30). If the target is not found within this time, scanning stops and a timeout event is sent. Use `timeout=0` for infinite scanning (scan until target is found or manually stopped with `AT+SCANX`).
     - `type=<0|1>` - Optional address type: `0` for public address, `1` for random address (default: `1`)
     - When enabled, the device automatically starts scanning on boot. When the target MAC is found, it connects and enters VSP mode (equivalent to `AT+VSPCON`).
     - If the target is already connected, autoconnect does not start scanning.
     - Scanning can be manually stopped with `AT+SCANX`, which will disable autoconnect (but the setting persists, so it will resume after reset).
     - **Note:** If `ATS vsp_discon` is configured and the GPIO is at its active level, autoconnect is inhibited (disabled and scanning stops). When the GPIO returns to inactive level, autoconnect is automatically re-enabled if it was configured.
     - Example: `ATS vsp_autoconnect=?` returns `n|N|<mac>[,timeout=<sec>][,type=<0|1>]`
     - Example: `ATS vsp_autoconnect=n` disables autoconnect
     - Example: `ATS vsp_autoconnect=001122334455` enables autoconnect with default timeout (30s) and random address type
     - Example: `ATS vsp_autoconnect=001122334455,timeout=60,type=0` enables autoconnect with 60-second timeout and public address type
     - Example: `ATS vsp_autoconnect=001122334455,timeout=0` enables autoconnect with infinite scanning (no timeout)
  - `vsp_discon` - GPIO pin to trigger VSP disconnection and inhibit autoconnect (string setting, default: `none`, values: `none|n|<controller>.<pin>|hi|lo[,pull=up|down|none]`)
     - `none` or `n` - Disabled (default)
     - `<controller>.<pin>` - GPIO controller number and pin number (e.g., `1.13` for GPIO controller 1, pin 13)
     - `hi` - Active level is high (pin goes high)
     - `lo` - Active level is low (pin goes low)
     - `pull=up|down|none` - Optional internal pull resistor configuration (default: `none`)
       - `pull=up` - Enable internal pull-up resistor
       - `pull=down` - Enable internal pull-down resistor
       - `pull=none` - No pull resistor (default)
     - When the configured GPIO pin reaches the active level:
       - Any active VSP connection is automatically disconnected
       - VSP autoconnect is disabled (if enabled) and scanning stops
     - When the GPIO pin returns to inactive level:
       - VSP autoconnect is automatically re-enabled (if it was disabled by the GPIO)
     - The GPIO interrupt detects both active and inactive transitions (both edges)
     - This is useful when UART break detection is not available (e.g., USB CDC ACM or certain USB UART adapters)
     - The GPIO functionality is always active (not just when VSP mode is active) to allow inhibiting autoconnect
     - Example: `ATS vsp_discon=?` returns `none|n|<controller>.<pin>|hi|lo[,pull=up|down|none]`
     - Example: `ATS vsp_discon=none` disables GPIO-based disconnection and autoconnect inhibition
     - Example: `ATS vsp_discon=1.13|lo` configures GPIO 1.13 with active level low (falling edge) and no pull resistor
     - Example: `ATS vsp_discon=1.13|lo,pull=up` configures GPIO 1.13 with active level low and pull-up resistor
     - Example: `ATS vsp_discon=9.0|hi,pull=down` configures GPIO 9.0 with active level high (rising edge) and pull-down resistor
- **NFC Parameters:**
  - `nfc_event` - Enable/disable NFC asynchronous events on the AT UART (string setting, default: `n`, values: `y|Y|n|N`)
     - `y` or `Y` - Enable NFC events (sent when an NFC reader field is detected, removed, or the NDEF payload is read)
     - `n` or `N` - Disable NFC events (default)
     - When enabled, `NFC FIELD_ON`, `NFC DATA_READ`, `NFC FIELD_OFF`, and `NFC STOPPED` events are emitted as the NFC field and tag interactions occur
     - Example: `ATS nfc_event=?` returns the current setting
     - Example: `ATS nfc_event=y` enables NFC events
     - Example: `ATS nfc_event=n` disables NFC events
- **GPIO Parameters:**
  - `gpio_conn` - Drive a GPIO based on connection activity (string setting, default: `none`, values: `none|<controller>.<pin>|hi|lo`)
     - `none` - Disabled (no GPIO driven, default)
     - `<controller>.<pin>|hi` - Configure GPIO `<controller>.<pin>` as output, drive high while at least one BLE connection is active (central or peripheral role), drive low when no connections are active
     - `<controller>.<pin>|lo` - Configure GPIO `<controller>.<pin>` as output, drive low while at least one BLE connection is active, drive high when no connections are active
     - The GPIO controller number corresponds to the devicetree node label (e.g., `gpio0`, `gpio1`, `gpio9`)
     - Example: `ATS gpio_conn=?` returns the current setting
     - Example: `ATS gpio_conn=1.14|hi` drives GPIO controller 1, pin 14 high when any BLE connection exists, low otherwise
     - Example: `ATS gpio_conn=9.0|lo` drives GPIO controller 9, pin 0 low when any BLE connection exists, high otherwise
     - Example: `ATS gpio_conn=none` disables the GPIO connection indicator
  - `gpio_ovfl` - Drive a GPIO when UART RX or TX buffer overflow is detected (string setting, default: `none`, values: `none|<controller>.<pin>|hi|lo`)
     - `none` - Disabled (no GPIO driven, default)
     - `<controller>.<pin>|hi` - Configure GPIO `<controller>.<pin>` as output, drive high when UART RX buffer overflow is detected
     - `<controller>.<pin>|lo` - Configure GPIO `<controller>.<pin>` as output, drive low when UART RX buffer overflow is detected
     - The GPIO is driven to the active state when overflow is detected and remains active for at least 1 second
     - If another overflow occurs within 1 second, the timer resets and the GPIO stays active for another 1 second
     - After 1 second with no new overflows, the GPIO returns to the inactive state
     - Useful for monitoring data loss in VSP mode or high-speed UART transfers
     - The GPIO controller number corresponds to the devicetree node label (e.g., `gpio0`, `gpio1`, `gpio9`)
     - Example: `ATS gpio_ovfl=?` returns the current setting
     - Example: `ATS gpio_ovfl=1.15|hi` drives GPIO controller 1, pin 15 high when RX or TX overflow is detected, returns to low after 1 second of no overflows
     - Example: `ATS gpio_ovfl=9.1|lo` drives GPIO controller 9, pin 1 low when RX or TX overflow is detected, returns to high after 1 second of no overflows
     - Example: `ATS gpio_ovfl=none` disables the GPIO overflow indicator
- **UART Parameters:**
  - `uart_baud` - UART baud rate for the AT interface (int setting, default: 115200, range: 1200-2000000). On change, the module replies `OK` at the old baud, flushes, and then switches to the new baud.
  - `uart_flow` - Enable/disable UART hardware flow control (RTS/CTS) (string setting, default: `n`, values: `y|Y|n|N`). When enabled, RTS is automatically controlled based on the RX ring buffer fill level to prevent buffer overflow. Requires RTS/CTS pins to be configured in the devicetree overlay.
  - `uart_rts_level` - RTS deassertion level as buffer fill percentage (int setting, default: 10, range: 1-100). RTS deasserts (not ready) when the buffer fill level reaches or exceeds this percentage. Lower values deassert RTS earlier, providing more headroom but potentially reducing throughput. Higher values allow more data to accumulate before deasserting RTS. Example: `ATS uart_rts_level=10` deasserts RTS when buffer is 10% full (default), `ATS uart_rts_level=50` deasserts when buffer is 50% full.

# BLE Central Role Commands

Commands for the central role, where ZAPHOD initiates discovery and connections to other peripherals.

## Scan Commands

Scanning listens for nearby advertisement packets to discover devices; filters let you restrict what is reported.

- `AT+SCAN [t=<n>][,phy=1mphy|lecoded|both][,fmt=short|ext]` - Start BLE scanning for advertisements
  - `t=<n>` - Timeout in seconds (optional, default: 0 = scan indefinitely if not specified)
  - `phy=1mphy|lecoded|both` - Select PHY for scanning (optional, default: `1mphy` if not specified)
    - `1mphy` - Use 1M PHY (1 Mbps data rate)
    - `lecoded` - Use LE Coded PHY (extended range with FEC)
    - `both` - Scan on both 1M PHY and LE Coded PHY
  - `fmt=short|ext` - Control advertisement output verbosity (`short` suppresses the metadata trailer, `ext` includes PHY/DS/C/S/D/SR/E/INT/SID details; default: `short`)
  - Multiple parameters can be combined with commas (e.g., `t=10,phy=lecoded,fmt=ext`)
  - Returns `OK` on success
  - Automatically stops after timeout if specified
- `AT+SCANX` - Stop BLE scanning
  - Returns `OK` on success
- `AT+SCANFILTER rssi=<n>[,mac=<addr>][,name=<name>][,dups=yes|no]` - Set scan filter
  - `rssi=<n>` - Filter advertisements by RSSI (only show RSSI >= -n dBm)
  - `mac=<addr>` - Filter advertisements by MAC address (12-digit hex, e.g., `AABBCCDDEEFF`)
  - `name=<name>` - Filter advertisements by device name (substring match, case-insensitive)
    - Matches any device name that contains the specified string (e.g., `name="ZAPHOD"` matches "ZAPHOD", "ZAPHOD-1", "MyZAPHODDevice", etc.)
    - The match is case-insensitive (e.g., `name="zaphod"` matches "ZAPHOD", "Zaphod", etc.)
  - `dups=yes|no` - Control duplicate advertisement filtering (`yes` = show duplicates, `no` = suppress duplicates, default: `yes`)
  - Multiple filters can be combined with commas (e.g., `rssi=50,mac=AABBCCDDEEFF,name="MyDevice",dups=no`)
  - Example: `AT+SCANFILTER rssi=50` filters to show only advertisements with RSSI >= -50 dBm
  - Example: `AT+SCANFILTER mac=AABBCCDDEEFF` filters to show only advertisements from the specified MAC address
  - Example: `AT+SCANFILTER name="ZAPHOD"` filters to show only advertisements with device names containing "ZAPHOD" (case-insensitive)
  - Example: `AT+SCANFILTER dups=no` suppresses duplicate advertisements
  - Returns `OK` on success
- `AT+SCANFILTERX` - Clear all scan filters (RSSI, MAC address, name, and duplicate setting)
  - Returns `OK` on success

## Connect Commands

Establish and tear down connections to discovered peripherals.

- `AT+CONNECT mac=<addr>[,phy=1mphy|lecoded][,type=0|1]` - Connect to a BLE peripheral (multiple simultaneous connections supported up to `CONFIG_BT_MAX_CONN`)
  - `mac=<addr>` - MAC address of the peripheral to connect to (12-digit hex, e.g., `00112233445566`, mandatory)
  - `phy=1mphy|lecoded` - Select PHY for connection (optional, default: `1mphy` if not specified)
    - `1mphy` - Use 1M PHY (1 Mbps data rate)
    - `lecoded` - Use LE Coded PHY (extended range with FEC)
  - `type=0|1` - Address type (optional, default: `1`)
    - `0` - Public device address (`BT_ADDR_LE_PUBLIC`)
    - `1` - Random device address (`BT_ADDR_LE_RANDOM`, default)
  - Returns `OK` immediately if the command is properly formatted (connection is attempted asynchronously)
  - On successful connection, sends `CONNECTED id=<slot>,mac=<addr>` asynchronously
  - On connection failure, sends `Could not connect to <addr> (id=<slot> err=<errorcode>)` asynchronously
- `AT+CONNECTX [id=<slot>]` - Disconnect an active BLE connection
  - `id=<slot>` - Optional connection slot index; if omitted, the first active connection is disconnected
  - Returns `OK` if a disconnect was initiated, `ERROR` if the requested connection does not exist
  - On successful disconnect, sends `DISCONNECTED id=<slot>,reason=0x<reason>` asynchronously

## GATT Client Commands

Discover services/characteristics on peers and perform read/write/subscribe operations.

- `AT+GATTQUERY id=<slot>` - Discover and print the peer's GATT table on the specified connection slot
  - `id=<slot>` - Connection slot index to query (mandatory)
  - Returns `OK` immediately if discovery started
  - On success prints `GATT id=<slot>,status=OK,services=<count>,chars=<count>,descs=<count>` followed by the hierarchy `svc[i]`, `char[i]`, `desc[i]` with handles and UUIDs that can be referenced in later commands
  - On error prints `GATT id=<slot>,status=ERROR,err=<code>`
- `AT+GATTREAD id=<slot>,svc=<n>,char=<n>[,desc=<n>][,fmt=hex|asc]` - Read a characteristic or descriptor value
  - `id=<slot>` - Connection slot index (mandatory)
  - `svc=<n>` - Service index from GATT table (mandatory)
  - `char=<n>` - Characteristic index within the service (mandatory)
  - `desc=<n>` - Optional descriptor index within the characteristic; if omitted, reads the characteristic value
  - `fmt=hex|asc` - Optional format specifier (default: `hex`)
    - `fmt=hex` - Data is returned as an ASCII hex string (e.g., `data=010203`)
    - `fmt=asc` - Data is returned as an ASCII string in double quotes (e.g., `data="Hello"`)
  - Multiple parameters are separated by commas (e.g., `id=0,svc=0,char=1` or `id=0,svc=0,char=1,desc=0,fmt=asc`)
  - Returns `OK` immediately if read started
  - On success sends `GATTRD id=<slot>,status=OK,data=<hex>|"<ascii>"` asynchronously with the read data
  - On error sends `GATTRD id=<slot>,status=ERROR,err=<code>` asynchronously
  - Example: `AT+GATTREAD id=0,svc=0,char=1` reads characteristic value at service 0, characteristic 1 (returns hex format)
  - Example: `AT+GATTREAD id=0,svc=0,char=1,fmt=asc` reads characteristic value at service 0, characteristic 1 (returns ASCII format)
  - Example: `AT+GATTREAD id=0,svc=0,char=1,desc=0` reads descriptor 0 of characteristic 1 in service 0
- `AT+GATTWRITE id=<slot>,svc=<n>,char=<n>[,desc=<n>][,wr=r|c],data=<hex>|"<ascii>"` - Write to a characteristic or descriptor value
  - `id=<slot>` - Connection slot index (mandatory)
  - `svc=<n>` - Service index from GATT table (mandatory)
  - `char=<n>` - Characteristic index within the service (mandatory)
  - `desc=<n>` - Optional descriptor index within the characteristic; if omitted, writes to the characteristic value
  - `wr=r|c` - Optional write behavior override (only valid for characteristics that support both `wrr` and `wrc`; default: automatic selection)
    - `wr=r` - Force write with request/response (`wrr`)
    - `wr=c` - Force write command (`wrc`)
    - Using `wr=` on descriptors or on characteristics lacking either property returns `ERROR`
  - `data=<hex>` or `data="<ascii>"` - Data to write (mandatory)
    - Unquoted: ASCII hex string (e.g., `data=010203` for bytes 0x01, 0x02, 0x03`)
    - Quoted: ASCII string in double quotes, can contain spaces (e.g., `data="Hello World"`)
  - Multiple parameters are separated by commas (e.g., `id=0,svc=0,char=1,data=010203` or `id=0,svc=0,char=1,data="Hello"`)
  - Returns `OK` immediately if write started
  - On success sends `GATTWR id=<slot>,status=OK` asynchronously
  - On error sends `GATTWR id=<slot>,status=ERROR,err=<code>` asynchronously
  - The write method (with response vs. without response) is automatically selected based on the characteristic's properties
  - Example: `AT+GATTWRITE id=0,svc=0,char=1,data=010203` writes bytes 0x01, 0x02, 0x03 to characteristic value at service 0, characteristic 1
  - Example: `AT+GATTWRITE id=0,svc=0,char=1,data="Hello"` writes the ASCII string "Hello" to characteristic value at service 0, characteristic 1
  - Example: `AT+GATTWRITE id=0,svc=0,char=1,wr=c,data=01` forces a write command on a characteristic that supports both `wrr` and `wrc`
  - Example: `AT+GATTWRITE id=0,svc=0,char=1,desc=0,data=FF` writes byte 0xFF to descriptor 0 of characteristic 1 in service 0
- `AT+GATTSUB id=<slot>,svc=<n>,char=<n>[,type=not|ind|both][,fmt=hex|asc]` - Subscribe to notifications/indications for a characteristic value
  - `id=<slot>` - Connection slot index (mandatory)
  - `svc=<n>` - Service index from GATT table (mandatory)
  - `char=<n>` - Characteristic index within the service (mandatory)
  - `type=not|ind|both` - Optional selector for the CCC bits to enable (default: `not`)
    - `not` - Enable notifications (requires characteristic `props` to include `not`)
    - `ind` - Enable indications (requires characteristic `props` to include `ind`)
    - `both` - Enables both notifications and indications when supported
    - Using `type=ind` or `type=both` on a characteristic without the respective property returns `ERROR`
  - `fmt=hex|asc` - Optional output format for asynchronous `GATTN` events (default: `hex`)
    - `hex` - Notification payloads are emitted as hex strings (`data=<hex>`)
    - `asc` - Notification payloads are emitted as ASCII strings with quotes (`data="<ascii>"`), escaping non-printable bytes as `\xXX`
  - Requires the characteristic to expose a Client Characteristic Configuration descriptor (`0x2902`)
  - Returns `OK` immediately if the subscription is queued
  - On success sends `GATTSUB id=<slot>,svc=<n>,char=<n>,status=SUB,type=<mode>` asynchronously
  - On subscription failure sends `GATTSUB id=<slot>,svc=<n>,char=<n>,status=ERROR,err=<code>`
  - Incoming notifications/indications are reported asynchronously as `GATTN ...` events (see below)
- `AT+GATTSUBX id=<slot>,svc=<n>,char=<n>` - Unsubscribe from notifications/indications for a characteristic value
  - `id=<slot>` - Connection slot index (mandatory)
  - `svc=<n>` - Service index from GATT table (mandatory)
  - `char=<n>` - Characteristic index within the service (mandatory)
  - Returns `OK` immediately if the unsubscribe request was queued
  - When the controller confirms removal, a `GATTN id=<slot>,svc=<n>,char=<n>,status=UNSUB` event is emitted

## Virtual Serial Port (VSP) Commands

Control the UART-over-BLE virtual serial service behavior in central role.

- `AT+VSPCON mac=<addr>[,phy=1mphy|lecoded][,type=0|1]` - Connect to a BLE peripheral and activate VSP (Virtual Serial Port) mode
  - Note: To automatically scan and connect to a VSP server on boot, use `ATS vsp_autoconnect=<mac>[,timeout=<sec>][,type=<0|1>]` instead
  - `mac=<addr>` - MAC address of the peripheral to connect to (12-digit hex, e.g., `00112233445566`, mandatory)
  - `phy=1mphy|lecoded` - Select PHY for connection (optional, default: `1mphy` if not specified)
    - `1mphy` - Use 1M PHY (1 Mbps data rate)
    - `lecoded` - Use LE Coded PHY (extended range with FEC)
  - `type=0|1` - Address type (optional, default: `1`)
    - `0` - Public device address (`BT_ADDR_LE_PUBLIC`)
    - `1` - Random device address (`BT_ADDR_LE_RANDOM`, default)
  - Returns `OK` immediately if the command is properly formatted (connection is attempted asynchronously)
  - On successful connection, automatically:
    - Requests MTU exchange
    - Requests Data Length Extension (DLE) to maximize throughput (if supported)
    - Queries the GATT table
    - Checks for VSP service UUID (configured via `ATS vsp_svc_uuid`)
    - Checks for VSP TX characteristic UUID (configured via `ATS vsp_tx_uuid`)
    - Checks for VSP RX characteristic UUID (configured via `ATS vsp_rx_uuid`)
    - Subscribes to TX characteristic for notifications/indications
    - Activates transparent VSP mode
  - On successful VSP mode activation, sends `VSP_MODE_ACTIVE id=<slot>` asynchronously
  - On connection failure, sends `Could not connect to <addr> (id=<slot> err=<errorcode>)` asynchronously
  - On VSP service/characteristic not found, sends error messages (e.g., `VSP_SVC_NOT_FOUND`, `VSP_TX_NOT_FOUND`, `VSP_RX_NOT_FOUND`)
  - Example: `AT+VSPCON mac=00112233445566` connects and activates VSP mode if all required characteristics are found
  - **VSP Mode Behavior:**
     - Once active, the UART becomes a transparent link to the BLE characteristics
     - Data received from the TX characteristic is forwarded directly to UART as raw bytes (no formatting)
     - Data received from UART is forwarded directly to the RX characteristic as raw bytes (no AT command parsing)
     - AT command parsing is disabled while VSP mode is active
     - Normal GATT messages (e.g., `GATTWR`, `GATTSUB`) are suppressed in VSP mode
     - Only error messages are shown if something goes wrong
     - VSP mode remains active until the connection is disconnected or the subscription is removed
     - On disconnect or subscription removal, sends `VSP_MODE_INACTIVE id=<slot>,reason=<reason>` asynchronously
    - **UART Break Detection:** If a UART break condition is detected while VSP mode is active, the active VSP connection is automatically disconnected. This provides a way to exit VSP mode by sending a break signal on the UART line.

# BLE Peripheral Role Commands

Commands for acting as a peripheral: compose advertising data, host services, and manage server-side behavior.

## Advertising Commands

Build, save, load, and start/stop legacy (1M) advertising with optional scan response data.

**Note on Flags AD Element**: The underlying BLE stack does **not** automatically add the Flags AD element (0x01) to advertisement data. If you need the Flags element (recommended for connectable advertising types like `ADV_IND` and `ADV_DIRECT_IND`), you must explicitly add it using `AT+ADVADD`. The Flags element indicates device discoverability and capabilities. For example, `AT+ADVADD ad=0x01,data=06` adds flags indicating general discoverable mode with no BR/EDR support. This is especially important for compatibility with Android devices and other platforms that expect the Flags element in connectable advertisements.

- `AT+ADVADD [rpt=<adv|scn>][,ad=0x<hex>],data=<hex>|"<ascii>"` - Add an element to advertisement or scan response data
  - `rpt=<adv|scn>` - Report type (optional, default: `adv`)
    - `adv` - Add to advertisement data (default)
    - `scn` - Add to scan response data
  - `ad=0x<hex>` - Advertisement data type as a hex byte (mandatory, e.g., `ad=0x09` for complete local name)
    - Common AD types:
       - `0x01` - Flags
       - `0x09` - Complete local name
       - `0x0A` - TX power level
       - `0x07` - Complete 128-bit UUIDs
       - `0xFF` - Manufacturer-specific data
  - `data=<hex>` or `data="<ascii>"` - Data payload (mandatory)
    - Format is automatically detected based on whether the data is quoted:
      - Unquoted: ASCII hex string (e.g., `data=30313233` for bytes 0x30, 0x31, 0x32, 0x33)
      - Quoted: ASCII string in double quotes (e.g., `data="MyDevice"`)
  - Multiple parameters are separated by commas
  - Returns `OK,idx=<n>` if the element was successfully added, where `<n>` is the 0-based index of the added element
  - Returns `ERROR` on invalid parameters, data too long, or buffer full
  - Can be called multiple times to build up advertisement and scan response data
  - Maximum 10 elements per report type (advertisement or scan response)
  - Maximum 253 bytes per element (extended advertising support)
  - The returned index can be used with `AT+ADVCHANGE` to modify the element later
  - Example: `AT+ADVADD rpt=adv,ad=0x09,data="MyDevice"` adds complete local name "MyDevice" to advertisement data and returns `OK,idx=0`
  - Example: `AT+ADVADD ad=0x01,data=06` adds flags (0x06 = general discoverable, no BR/EDR) to advertisement data and returns `OK,idx=1`
  - Example: `AT+ADVADD rpt=scn,ad=0x09,data="More Info"` adds complete local name "More Info" to scan response data and returns `OK,idx=0`
- `AT+ADVCHANGE rpt=<adv|scn>,idx=<n>,data=<hex>|"<ascii>"` - Modify an existing advertisement or scan response element by index
  - `rpt=<adv|scn>` - Report type (mandatory)
    - `adv` - Modify element in advertisement data
    - `scn` - Modify element in scan response data
  - `idx=<n>` - Element index (mandatory, 0-based, returned by `AT+ADVADD`)
  - `data=<hex>` or `data="<ascii>"` - New data payload (mandatory)
    - Format is automatically detected based on whether the data is quoted:
      - Unquoted: ASCII hex string (e.g., `data=30313233`)
      - Quoted: ASCII string in double quotes (e.g., `data="NewName"`)
    - **Important**: The data length must exactly match the original data length from `AT+ADVADD`
    - The AD type and data length cannot be changed, only the data bytes
  - Returns `OK` if the element was successfully modified
  - Returns `ERROR` on invalid parameters, index out of bounds, or data length mismatch
  - The index becomes invalid if `AT+ADVCLR` is called for the respective report type
  - Example: `AT+ADVCHANGE rpt=adv,idx=0,data="NewName"` modifies the element at index 0 in advertisement data (must be same length as original)
  - Example: `AT+ADVCHANGE rpt=adv,idx=1,data=07` modifies the element at index 1 in advertisement data (must be same length as original)
- `AT+ADVCLR [rpt=<adv|scn>]` - Clear advertisement and/or scan response data
  - `rpt=<adv|scn>` - Optional report type to clear (if omitted, clears both)
     - `adv` - Clear only advertisement data
     - `scn` - Clear only scan response data
     - If omitted, clears both advertisement and scan response data
  - Returns `OK` if the data was successfully cleared
  - Returns `ERROR` on invalid parameters
  - Example: `AT+ADVCLR` clears both advertisement and scan response data
  - Example: `AT+ADVCLR rpt=adv` clears only advertisement data
  - Example: `AT+ADVCLR rpt=scn` clears only scan response data
- `AT+ADVSTART type=<ADV_IND|ADV_DIRECT_IND|ADV_SCAN_IND|ADV_NONCONN_IND>,int=<n>` - Start BLE legacy advertising (1M) with composed data
  - `type=<ADV_IND|ADV_DIRECT_IND|ADV_SCAN_IND|ADV_NONCONN_IND>` - Advertising type (mandatory)
     - `ADV_IND` - Connectable undirected advertising (general discoverable, connectable)
     - `ADV_DIRECT_IND` - Connectable directed advertising (directed to specific device, uses fast interval)
     - `ADV_SCAN_IND` - Scannable undirected advertising (scannable but not connectable)
     - `ADV_NONCONN_IND` - Non-connectable undirected advertising (neither connectable nor scannable)
  - `int=<n>` - Advertising interval in milliseconds (mandatory, range: 20-10240ms)
    - The interval is converted to BLE units (0.625ms) internally
    - Values below 20ms are clamped to 20ms
    - Values above 10240ms are clamped to 10240ms
    - For `ADV_DIRECT_IND`, the interval is automatically set to fast advertising values
  - Returns `OK` if advertising started successfully
  - Returns `ERROR` on invalid parameters, missing data, or if advertising fails to start
  - Uses the advertisement and scan response data previously composed with `AT+ADVADD`
  - If no advertisement data has been added, advertising will start with empty data
  - Example: `AT+ADVSTART type=ADV_IND,int=100` starts connectable undirected advertising with 100ms interval on 1M PHY
  - Example: `AT+ADVSTART type=ADV_NONCONN_IND,int=500,phy=lecoded` starts non-connectable advertising on LE Coded PHY (if supported)
- `AT+ADVSTOP` - Stop BLE advertising
  - No parameters required
  - Returns `OK` if advertising was stopped successfully
  - Returns `ERROR` if advertising was not active or if stopping failed
  - Example: `AT+ADVSTOP` stops the currently active advertising
  - Stops both legacy and any active extended advertising instances (acts as a global stop)
- `AT+ADVRESTART` - Stop and restart BLE advertising with previous parameters
  - No parameters required
  - Uses the last `type` and `int` values from the most recent `AT+ADVSTART` command
  - Returns `OK` if advertising was successfully restarted
  - Returns `ERROR` if no previous advertising parameters are available (e.g., if `AT+ADVSTART` was never called)
  - This command is useful after modifying advertisement data with `AT+ADVCHANGE` to apply the changes without needing to remember the previous type and interval
  - Example: `AT+ADVRESTART` stops and restarts advertising with the previous type and interval
- `AT+ADVSAVE [rpt=<adv|scn>]` - Save advertisement and/or scan response data to non-volatile storage
  - `rpt=<adv|scn>` - Optional report type to save (if omitted, saves both)
     - `adv` - Save only advertisement data
     - `scn` - Save only scan response data
     - If omitted, saves both advertisement and scan response data
  - Returns `OK` if the data was successfully saved
  - Returns `ERROR` on failure (e.g., storage error, data too large)
  - The saved data persists across power cycles and can be loaded with `AT+ADVLOAD`
  - Data is stored in binary format for efficiency
  - Example: `AT+ADVSAVE` saves both advertisement and scan response data
  - Example: `AT+ADVSAVE rpt=adv` saves only advertisement data
  - Example: `AT+ADVSAVE rpt=scn` saves only scan response data
- `AT+ADVLOAD [rpt=<adv|scn>]` - Load advertisement and/or scan response data from non-volatile storage
  - `rpt=<adv|scn>` - Optional report type to load (if omitted, loads both)
     - `adv` - Load only advertisement data
     - `scn` - Load only scan response data
     - If omitted, loads both advertisement and scan response data
  - Returns `OK` if the data was successfully loaded
  - Returns `ERROR` if the saved data was not found or if deserialization failed
  - Loaded data replaces the current in-memory advertisement/scan response data
  - Returns `ERROR` if the requested report type is not found in storage
  - When loading both (`rpt` omitted), returns `ERROR` if advertisement data is not found (scan response is optional)
  - Example: `AT+ADVLOAD` loads both advertisement and scan response data
  - Example: `AT+ADVLOAD rpt=adv` loads only advertisement data
  - Example: `AT+ADVLOAD rpt=scn` loads only scan response data
- `AT+ADVDEL [rpt=<adv|scn>]` - Delete saved advertisement and/or scan response data from non-volatile storage
  - `rpt=<adv|scn>` - Optional report type to delete (if omitted, deletes both)
     - `adv` - Delete only advertisement data
     - `scn` - Delete only scan response data
     - If omitted, deletes both advertisement and scan response data
  - Returns `OK` if the data was successfully deleted (or if it didn't exist)
  - This command removes the saved data from non-volatile storage
  - The currently composed advertisement/scan response data in memory is not affected
  - Example: `AT+ADVDEL` deletes both saved advertisement and scan response data
  - Example: `AT+ADVDEL rpt=adv` deletes only saved advertisement data
  - Example: `AT+ADVDEL rpt=scn` deletes only saved scan response data

# Extended Advertising Commands

Dedicated commands for extended advertising sets (coded/1M) without scan response support.

- `AT+EADVCLR` - Clear extended advertisement data
- `AT+EADVADD ad=0x<hex>,data=<hex|"ascii">` - Add an AD element (no scan response supported in connectable ext adv)
- `AT+EADVCHANGE idx=<n>,data=<hex|"ascii">` - Modify an AD element by index
- `AT+EADVSTART type=<ADV_IND|ADV_SCAN_IND|ADV_NONCONN_IND>,int=<n>[,phy=1mphy|lecoded]` - Start extended advertising (no scan response when connectable)
- `AT+EADVSTOP` - Stop extended advertising
  - Only stops the extended advertising set; legacy advertising (if any) continues
  - Note: starting extended advertising requires stopping any active legacy advertising first (e.g., via `AT+ADVSTOP`); otherwise `AT+EADVSTART` may return `ERROR,err=-12` (`-ENOMEM`) because the controller only supports one advertising set at a time
- ATS `default_phy` (string) - Default preferred PHY mask for new connections
  - Values: any combination of `1mphy`, `2mphy`, `lecoded` separated by `|` (e.g., `1mphy|lecoded`)
  - Default: `1mphy|2mphy|lecoded` (no preference)
  - `id=<slot>` - Connection slot index (mandatory)
  - `phy=<1mphy|2mphy|lecoded>` - PHY to request (mandatory)
    - `1mphy` - 1M PHY (1 Mbps data rate)
    - `2mphy` - 2M PHY (2 Mbps data rate, requires `CONFIG_BT_CTLR_PHY_2M`)
    - `lecoded` - LE Coded PHY (extended range with FEC, requires `CONFIG_BT_CTLR_PHY_CODED`)
  - Only accepts PHYs that are supported by the hardware (check with `AT I phys` to see supported PHYs)
  - Returns `OK` immediately if the request was initiated, `ERROR` if the connection doesn't exist, PHY is invalid, or PHY is not supported by hardware
  - PHY update is asynchronous; the actual negotiated PHY may differ if the peer doesn't support the requested PHY
  - When the update completes, a `PHY_CHANGED id=<slot>,tx_phy=<phy>,rx_phy=<phy>` event is sent with the negotiated PHY values (`1mphy`, `2mphy`, or `lecoded`)
  - The actual PHY can also be queried using `AT+CONPARM id=<slot>,phy_tx` and `AT+CONPARM id=<slot>,phy_rx` after the update completes
  - Example: `AT+REQPHY id=0,phy=2mphy` requests 2M PHY update; if the peer supports 2M, you'll receive `PHY_CHANGED id=0,tx_phy=2,rx_phy=2`

## GATT Server Commands

Compose and register services/characteristics/descriptors hosted by ZAPHOD, and update values/CCCs.

- `AT+GATTSADD type=<svc|char|desc>,[svc=<n>,[char=<m>]],uuid=<uuid>,len=<n>[,props=<rd|wrc|wrr|not|ind>][,perm=<none|enc|auth>]` - Add a service, characteristic, or descriptor to the GATT server composition
  - **Two-phase approach**: Services are first composed in memory, then registered with `AT+GATTSREG`
  - `type=<svc|char|desc>` - Type of GATT element to add (mandatory)
    - `svc` - Add a primary service
    - `char` - Add a characteristic to a service
    - `desc` - Add a descriptor to a characteristic
  - `svc=<n>` - Service index (required for `char` and `desc` types)
    - Must reference an existing service that was previously added
    - Service must not be registered yet (must call `AT+GATTSREG` after composition is complete)
  - `char=<m>` - Characteristic index (required for `desc` type)
    - Must reference an existing characteristic within the specified service
  - `uuid=<uuid>` - UUID of the element (mandatory)
    - 16-bit UUID: 4 hex digits (e.g., `1800` or `0x1800`)
    - 128-bit UUID: 32 hex digits (e.g., `569a1101b87f490c92cb11ba5ea5167c`)
  - `len=<n>` - Value length in bytes (mandatory for `char` and `desc` types)
    - Must be greater than 0
    - Maximum value depends on MTU (typically 20-512 bytes)
  - `props=<rd|wrc|wrr|not|ind>` - Characteristic properties (required for `char` type, pipe-separated)
    - `rd` - Readable (BT_GATT_CHRC_READ)
    - `wrc` - Write with response (BT_GATT_CHRC_WRITE)
    - `wrr` - Write without response (BT_GATT_CHRC_WRITE_WITHOUT_RESP)
    - `not` - Notifications (BT_GATT_CHRC_NOTIFY) - automatically adds CCCD descriptor
    - `ind` - Indications (BT_GATT_CHRC_INDICATE) - automatically adds CCCD descriptor
    - Multiple properties can be combined (e.g., `rd|wrc|not`)
    - At least one property must be specified
  - `perm=<none|enc|auth>` - Security permissions for characteristic (optional, default: `none`, only applies to `char` type)
    - `none` - No security requirements (default) - characteristic is accessible without encryption or authentication
    - `enc` - Encryption required - requires an encrypted connection for read/write operations (BT_GATT_PERM_READ_ENCRYPT / BT_GATT_PERM_WRITE_ENCRYPT)
    - `auth` - Authentication required - requires authenticated pairing (MITM protection) and encryption for read/write operations (BT_GATT_PERM_READ_AUTHEN / BT_GATT_PERM_WRITE_AUTHEN)
    - Security permissions apply to both read and write operations based on the characteristic properties
    - Example: `perm=enc` requires encryption for both reading and writing (if the characteristic supports both)
    - Example: `perm=auth` requires authentication and encryption for both reading and writing (if the characteristic supports both)
  - **Returns**:
    - For service: `OK,svc=<n>` where `<n>` is the service index (0-based)
    - For characteristic: `OK,svc=<n>,char=<m>` where `<m>` is the characteristic index within the service (0-based)
    - For descriptor: `OK,svc=<n>,char=<m>,desc=<k>` where `<k>` is the descriptor index within the characteristic (0-based)
  - **Sanity checks**:
    - Characteristic can only be added if the specified service exists
    - Descriptor can only be added if the specified service and characteristic exist
    - Service must not be registered yet (cannot modify registered services)
  - **Memory**: Uses dynamic memory allocation - no predefined limits
  - **Examples**:
    - `AT+GATTSADD type=svc,uuid=1800` - Add a service with UUID 0x1800 (Generic Access Service), returns `OK,svc=0`
    - `AT+GATTSADD type=char,svc=0,uuid=2A00,len=20,props=rd|not` - Add a readable characteristic with notifications to service 0, returns `OK,svc=0,char=0`
    - `AT+GATTSADD type=char,svc=0,uuid=2A01,len=10,props=rd|wrc` - Add a readable/writable characteristic to service 0, returns `OK,svc=0,char=1`
    - `AT+GATTSADD type=desc,svc=0,char=0,uuid=2902,len=2` - Add a descriptor to characteristic 0 in service 0, returns `OK,svc=0,char=0,desc=0`
    - `AT+GATTSADD type=svc,uuid=569a1101b87f490c92cb11ba5ea5167c` - Add a service with 128-bit UUID
- `AT+GATTSREG` - Register all composed GATT services with the BLE stack
  - Registers all services, characteristics, and descriptors that were added with `AT+GATTSADD`
  - Services become immediately available to connected BLE clients
  - Returns `OK` if all services were successfully registered
  - Returns `ERROR` if registration fails (e.g., invalid composition, memory error)
  - **Note**: Once registered, services cannot be modified. To change the GATT table, services must be unregistered first (feature to be implemented)
  - **Example**: `AT+GATTSREG` registers all composed services
- `AT+GATTSUPD svc=<n>,char=<n>,data=<hex|"ASCII">` - Update a characteristic value on the GATT server
  - `svc=<n>` - Service index (from GATT table, mandatory)
  - `char=<n>` - Characteristic index within the service (mandatory)
  - `data=<hex>` or `data="<ASCII>"` - Data to update (mandatory)
    - If quoted (e.g., `data="Hello World"`), the format is automatically treated as ASCII
    - If not quoted (e.g., `data=010203`), the format is automatically treated as hex
  - The service must be registered (via `AT+GATTSREG`) before updating characteristic values
  - If the characteristic supports notifications or indications, subscribed clients will automatically receive the updated value
  - Returns `OK` on success, `ERROR` if the service/characteristic is not found, not registered, or if data parsing fails
  - Example: `AT+GATTSUPD svc=0,char=0,data=010203` - Update characteristic 0 in service 0 with hex data
  - Example: `AT+GATTSUPD svc=0,char=0,data="Hello"` - Update characteristic 0 in service 0 with ASCII string
- `AT+GATTSDEVNAME <name>|"<name>"` - Set the BLE device name (GAP service Device Name characteristic)
  - `<name>` or `"<name>"` - Device name to set (mandatory)
    - If quoted (e.g., `"MyDevice"`), the format is automatically treated as ASCII
    - If not quoted (e.g., `5A6570687972`), the format is automatically treated as hex
  - This command modifies the Device Name characteristic (UUID 0x2A00) in the Generic Access Profile (GAP) service (UUID 0x1800)
  - The device name is used in BLE advertisements and is visible to scanning devices
  - Requires `CONFIG_BT_DEVICE_NAME_DYNAMIC=y` to be enabled in the build configuration
  - Returns `OK` on success, `ERROR` if the name is invalid, too long, or if dynamic device name is not supported
  - The maximum device name length is 248 bytes (BLE specification limit)
  - Example: `AT+GATTSDEVNAME "MyDevice"` - Set device name to "MyDevice" (ASCII format)
  - Example: `AT+GATTSDEVNAME 5A6570687972` - Set device name to "Zephyr" (hex format)

# BLE Central or Peripheral Role Commands

Role-agnostic BLE commands which can be used in both central and peripheral role.

## Connection Parameter Commands

Request updates to connection MTU/PHY and inspect current link parameters.

- `AT+REQMTU id=<slot>` - Request MTU exchange for an active BLE connection
  - `id=<slot>` - Connection slot index (mandatory)
  - Requests MTU exchange using the stack's configured maximum MTU (see `AT I max_mtu` to query the configured value)
  - Returns `OK` immediately if the request was initiated, `ERROR` if the connection does not exist
  - MTU exchange is asynchronous; the actual negotiated MTU is the **minimum** of what both devices support
  - When the exchange completes, a `MTU_CHANGED id=<slot>,mtu=<size>` event is sent with the negotiated MTU
  - Example: `AT+REQMTU id=0` requests MTU exchange; if the peer supports 65 bytes and your stack requests 517, the negotiated MTU will be 65 bytes
- `AT+REQDLE id=<slot>` - Request Data Length Extension (DLE) for an active BLE connection
  - `id=<slot>` - Connection slot index (mandatory)
  - Requests data length extension to maximum (see `AT I max_dle` to query the configured maximum value, typically 251 bytes) to increase BLE packet payload size beyond the default 27 bytes
  - Returns `OK` immediately if the request was initiated, `ERROR` if the connection does not exist, or `ERROR: data length extension not supported` if DLE is not supported by the hardware (check `AT I dle_supported` to verify support, or `AT I max_dle` to see the maximum supported value)
  - DLE request is asynchronous; the actual negotiated data length is the **minimum** of what both devices support
  - When the negotiation completes, a `DLE_CHANGED id=<slot>,tx_len=<size>,rx_len=<size>` event is sent with the negotiated data lengths
  - DLE significantly improves throughput for data-intensive applications (e.g., VSP mode)
  - **Note:** VSP connections automatically request DLE on connection (if supported); this command is useful for non-VSP connections
  - Example: `AT+REQDLE id=0` requests data length extension; if the peer supports 251 bytes and your stack requests 251, you'll receive `DLE_CHANGED id=0,tx_len=251,rx_len=251`
- `AT+REQPHY id=<slot>,phy=<1mphy|2mphy|lecoded>` - Request PHY update for an active BLE connection
- `AT+CONPARM id=<slot>,<param>` - Get actual connection parameter value for an active BLE connection
  - `id=<slot>` - Connection slot index (mandatory)
  - `<param>` - Parameter name (mandatory, case-insensitive)
  - Returns the actual negotiated/current value of the specified parameter (not the configured value)
  - Available parameters (names aligned with ATS settings):
    - `mtu_size` - Current MTU size (in bytes, default: 23 if not exchanged)
    - `conn_int` - Connection interval (in units of 1.25ms)
    - `slave_latency` - Slave latency (number of connection events that can be skipped)
    - `sup_timeout` - Supervision timeout (in units of 10ms)
    - `phy_tx` - TX PHY (`1mphy`, `2mphy`, or `lecoded`) - only available if `CONFIG_BT_USER_PHY_UPDATE` is enabled
    - `phy_rx` - RX PHY (`1mphy`, `2mphy`, or `lecoded`) - only available if `CONFIG_BT_USER_PHY_UPDATE` is enabled
    - `data_len_tx` - TX data length (in bytes) - only available if `CONFIG_BT_USER_DATA_LEN_UPDATE` is enabled
    - `data_len_rx` - RX data length (in bytes) - only available if `CONFIG_BT_USER_DATA_LEN_UPDATE` is enabled
  - Returns the parameter value as a string, or `ERROR` if the connection doesn't exist or the parameter is invalid/not available
  - Example: `AT+CONPARM id=0,mtu_size` returns the current MTU (e.g., `65` or `517`)
  - Example: `AT+CONPARM id=0,conn_int` returns the connection interval (e.g., `24` = 30ms)
  - Example: `AT+CONPARM id=0,slave_latency` returns the slave latency (e.g., `0`)
  - Example: `AT+CONPARM id=0,sup_timeout` returns the supervision timeout (e.g., `400` = 4000ms)

## Pairing Commands

Initiate or respond to security pairing procedures.

- `AT+PAIR id=<slot>[,level=2|3|4]` - Initiate BLE pairing
  - `id=<slot>` - Connection slot index (mandatory)
  - `level=2|3|4` - Optional security level (default: `2` if not specified)
    - `2` - Encryption only (`BT_SECURITY_L2`), requires `justworks` in `iocap` setting
    - `3` - Encryption with authentication/MITM (`BT_SECURITY_L3`), requires `passkey_entry`, `passkey_display`, `passkey_compare`, or `out-of-band` in `iocap` setting
    - `4` - Secure Connections with 128-bit key (`BT_SECURITY_L4`), requires `passkey_entry`, `passkey_display`, `passkey_compare`, or `out-of-band` in `iocap` setting
    - The requested security level must be compatible with the current `iocap` setting; otherwise returns `ERROR: Security level not compatible with iocap setting`
  - Returns `OK` immediately if pairing is initiated
  - Pairing events are sent asynchronously (see Asynchronous Events section below)
  - Example: `AT+PAIR id=0` - Start pairing with default security level (L2)
  - Example: `AT+PAIR id=0,level=3` - Start pairing with authentication (L3)
- `AT+PAIRRESP id=<slot>,<response>` - Respond to a pairing request
  - `id=<slot>` - Connection slot index (mandatory)
  - `<response>` - One of the following response types:
    - `passkey=<n>` - Provide a passkey for passkey entry pairing (6-digit number, 0-999999)
    - `y` or `Y` - Accept/confirm pairing (works for Just Works, passkey display, and passkey confirm)
    - `n` or `N` - Reject pairing
    - `<32hex>` - 32-digit hex string (16 bytes) for out-of-band pairing data (used for both local and remote OOB)
  - Returns `OK` immediately if response is sent
  - Example: `AT+PAIRRESP id=0,y` - Accept a Just Works pairing confirmation
  - Example: `AT+PAIRRESP id=0,passkey=123456` - Provide passkey for passkey entry pairing
  - Example: `AT+PAIRRESP id=0,n` - Reject a pairing request
  - Example: `AT+PAIRRESP id=0,00112233445566778899AABBCCDDEEFF` - Provide OOB data for out-of-band pairing
- `AT+PAIRED id=<slot>` - Query pairing status and security level of an active connection
  - `id=<slot>` - Connection slot index (mandatory)
  - Returns `OK,level=<n>,bonded=<yes|no>` where:
    - `level=<n>` - Current security level (0-4, where 0=L0, 1=L1, 2=L2, 3=L3, 4=L4)
    - `bonded=<yes|no>` - Whether the connection is bonded (`yes` if bonded, `no` if not bonded)
  - Returns `ERROR: Not connected` if the slot ID is invalid or the connection is not active
  - This command works for both central and peripheral roles
  - Example: `AT+PAIRED id=0` - Query pairing status for connection slot 0
    - Response: `OK,level=2,bonded=yes` (connection is at security level 2 and is bonded)
    - Response: `OK,level=0,bonded=no` (connection is unencrypted and not bonded)

## Bonding Commands

Manage bonded devices (list, check, and remove bonds).

- `AT+BONDTEST mac=<addr>` - Test if bonding information exists for a given MAC address
  - `mac=<addr>` - MAC address to test (12-digit hex, e.g., `00112233445566`, mandatory)
  - Returns `BOND_EXISTS` if a bond exists for the given address (checks both public and random address types), `BOND_NOT_FOUND` if no bond exists, or `ERROR` on invalid parameters
  - Example: `AT+BONDTEST mac=00112233445566` - Test if bond exists for device
- `AT+BONDLIST` - List all bonded devices
  - Returns `OK` immediately
  - Sends `BOND mac=<addr>,type=<n>` for each bonded device (asynchronously)
  - Sends `BONDLIST count=<n>` as the final line with the total number of bonds
  - Example output:
    ```
    OK
    BONDLIST count=2
    BOND mac=00112233445566,type=1
    BOND mac=AABBCCDDEEFF,type=0
    ```
  - If no bonds exist, only `BONDLIST count=0` is sent
- `AT+BONDDEL mac=<addr>` or `AT+BONDDEL all` - Delete a bonded device from the bond database
  - `mac=<addr>` - MAC address of the bonded device to delete (12-digit hex, e.g., `00112233445566`)
  - `all` - Delete all bonded devices from the bond database
  - Either `mac=<addr>` or `all` must be specified (but not both)
  - Returns `OK` on success, `ERROR` if the bond was not found (for `mac=<addr>`) or on error (for `all`)
  - Example: `AT+BONDDEL mac=00112233445566` - Delete bond for specific device
  - Example: `AT+BONDDEL all` - Delete all bonds from the database

**Note:** Bonding happens automatically during pairing when both devices support it. The `PAIRING_COMPLETE` event indicates whether bonding occurred (`bonded=yes` or `bonded=no`). Bonded devices store the Long Term Key (LTK), Identity Resolving Key (IRK) if privacy is used, and the device address, allowing secure reconnection without re-pairing (though re-authentication may still be required for MITM-protected connections).

**Bond Database Management:** When the bond database reaches its maximum capacity (`CONFIG_BT_MAX_PAIRED`), the system automatically overwrites the oldest bond to make room for new pairings. This ensures that new devices can always pair without manual intervention. To preserve specific bonds, use `AT+BONDDEL` to remove unwanted bonds before the database fills up, or increase `CONFIG_BT_MAX_PAIRED` if more capacity is needed.

# NFC Tag Emulation Commands

Configure and control a simple NFC Type 2 Tag that exposes a single NDEF Text record.

These commands are only available on builds with `CONFIG_ZAPHOD_NFC_T2T=y` and `CONFIG_NFC_T2T_NRFXLIB=y`, on boards that have an NFCT peripheral enabled (e.g., **BL54L15 DVK**, **BL653 DVK**, **BL654 DVK** in this project).

- `AT+NFCADD <text>`
- `AT+NFCADD "text with spaces"`
- `AT+NFCADD type=<text|uri>[,lang="<cc>"],<payload>`
  - Append a new NFC record to the internal NDEF message.
  - If `<payload>` contains spaces, wrap it in double quotes, for example: `AT+NFCADD "Test Hello Universe"` or `AT+NFCADD type=uri,"https://example.com"`.
  - `type=text` (default if omitted) creates a well-known TEXT record; `type=uri` creates a well-known URI record.
  - For TEXT records, an optional `lang="<cc>"` parameter can be supplied (only when `type=text` is used) to set a two-character language code (for example, `lang="en"`, `lang="de"`). If `lang=` is omitted, `"en"` is used by default.
  - The string is copied into an internal buffer and truncated if it exceeds the maximum supported length (currently 128 bytes per record).
  - Returns `OK,id=<n>` where `<n>` is the 0-based index of the added record; this index can be used with `AT+NFCCHANGE`.
  - This command only updates the pending records; you must run `AT+NFCREG` to encode and register them with the NFC library before starting emulation.

- `AT+NFCCHANGE id=<n>,<payload>`
- `AT+NFCCHANGE id=<n>,type=<text|uri>,<payload>`
  - Modify an existing NFC record by index (0-based index as returned by `AT+NFCADD`).
  - If `type=` is provided, the record type is updated to `text` or `uri`; otherwise the existing type is preserved and only the payload is replaced.
  - The `<payload>` syntax is the same as for `AT+NFCADD` (quoted or unquoted string).
  - Returns `OK` on success, `ERROR` if the index is out of range or invalid.

- `AT+NFCCLR`
  - Clear all current NFC records and payload configuration.
  - After this, no NDEF records are configured until you call `AT+NFCADD` (optionally multiple times) and `AT+NFCREG` again.

- `AT+NFCREG`
  - Encode the currently configured record set (one or more TEXT/URI records) into an NDEF message and register it with the NFC Type 2 Tag library.
  - Returns `OK` on success, `ERROR` if no records are configured or encoding/registration fails.

- `AT+NFCSTART`
  - Start NFC Type 2 Tag emulation.
  - If a payload has not yet been registered, this command will first attempt to register the current record set (equivalent to `AT+NFCREG`).
  - Once started, bringing a phone or NFC reader into range should trigger the NFC events and the configured records should be visible to the reader.

- `AT+NFCSTOP`
  - Stop NFC Type 2 Tag emulation.
  - Does not clear the registered payload; you can call `AT+NFCSTART` again without re-running `AT+NFCREG` as long as the records have not been cleared.

# GPIO Runtime Commands (non-persistent)

Configure and query GPIOs at runtime without touching persistent ATS settings.

- `AT+GPIOCFG <ctrl>.<pin>=din|dout|ain|pwm[,pull=up|down|none][,int=hi|lo|both|off][,freq=<hz>]`
  - Configure a pin on GPIO controller `<ctrl>` (e.g., `gpio1.10`).
  - Supported now: `din` (input) with optional `pull=up|down|none` and optional edge interrupt `int=hi|lo|both|off`; `dout` (output). `ain` and `pwm` return `ERROR` on this platform.
- `AT+GPIOGET <ctrl>.<pin>`
  - For `din`/`dout`, returns `0` or `1`. Other modes return `ERROR`.
- `AT+GPIOSET <ctrl>.<pin>=0|1`
  - For `dout`, sets the level and returns `OK`. Other modes return `ERROR`.
Notes:
- Not stored in NVS; lost on reset.
- Available controllers depend on the board devicetree:
- **BL54L15 DVK**: gpio0/gpio1/gpio2/gpio9
- **BL652 DVK**: gpio0/gpio1
- **BL653 DVK**: gpio0/gpio1
- **BL654 DVK**: gpio0/gpio1

# Asynchronous Events

Unsolicited notifications emitted by the firmware to report link, GATT, VSP, and other status changes.

## Connection Events

Events about connection lifecycle, updates, and disconnect reasons.

- `CONNECTED id=<slot>,mac=<addr>` - Sent when a connection attempt succeeds
- `DISCONNECTED id=<slot>,reason=0x<reason>` - Sent when a connection is terminated
- `MTU_CHANGED id=<slot>,mtu=<size>` - Sent when MTU exchange completes successfully, indicating the negotiated MTU size (the minimum of what both devices support)
- `PHY_CHANGED id=<slot>,tx_phy=<phy>,rx_phy=<phy>` - Sent when the PHY (Physical Layer) changes for a connection
  - `id=<slot>` - Connection slot index
  - `tx_phy=<phy>` - Transmit PHY: `1mphy` (1 Mbps), `2mphy` (2 Mbps), or `lecoded` (Coded PHY)
  - `rx_phy=<phy>` - Receive PHY: `1mphy` (1 Mbps), `2mphy` (2 Mbps), or `lecoded` (Coded PHY)
  - Example: `PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy` - PHY updated to 2 Mbps for both transmit and receive
- `DLE_CHANGED id=<slot>,tx_len=<size>,rx_len=<size>` - Sent when Data Length Extension (DLE) negotiation completes successfully
  - `id=<slot>` - Connection slot index
  - `tx_len=<size>` - Negotiated TX data length in bytes (typically 27-251)
  - `rx_len=<size>` - Negotiated RX data length in bytes (typically 27-251)
  - The negotiated data length is the **minimum** of what both devices support
  - This event is suppressed for VSP connections (only shown for non-VSP connections)
  - The actual data length can also be queried using `AT+CONPARM id=<slot>,data_len_tx` and `AT+CONPARM id=<slot>,data_len_rx` after the update completes
  - Example: `DLE_CHANGED id=0,tx_len=251,rx_len=251` - Data length updated to maximum (251 bytes) for both transmit and receive
- `Could not initiate connection to <addr> (id=<slot> err=<errorcode>)` - Sent when `bt_conn_le_create()` fails immediately
- `Could not connect to <addr> (id=<slot> err=<errorcode>)` - Sent when the controller reports a failed connection attempt

## GATT Client Events

Notifications about remote GATT changes relevant to our client role (discoveries, reads, writes, subscriptions).

- `GATT id=<slot>,status=OK,services=<count>,chars=<count>,descs=<count>` (plus the printed GATT table hierarchy and an `ENDGATT` marker) - Sent when `AT+GATTQUERY` completes successfully
- `GATT id=<slot>,status=ERROR,err=<code>` - Sent when `AT+GATTQUERY` fails or is aborted
- `GATTRD id=<slot>,status=OK,data=<hex>|"<ascii>"` - Sent when `AT+GATTREAD` completes successfully, contains the read data as a hex string or ASCII string in double quotes (depending on `fmt` parameter)
- `GATTRD id=<slot>,status=ERROR,err=<code>` - Sent when `AT+GATTREAD` fails
- `GATTWR id=<slot>,status=OK` - Sent when `AT+GATTWRITE` completes successfully
- `GATTWR id=<slot>,status=ERROR,err=<code>` - Sent when `AT+GATTWRITE` fails
- `GATTSUB id=<slot>,svc=<n>,char=<n>,status=SUB,type=<mode>` - Sent when `AT+GATTSUB` enables notifications/indications
- `GATTSUB id=<slot>,svc=<n>,char=<n>,status=ERROR,err=<code>` - Sent when a subscription attempt fails
- `GATTN id=<slot>,svc=<n>,char=<n>,type=<mode>,data=<hex|"ascii">` - Sent when a subscribed characteristic produces a notification or indication (format depends on `fmt` when subscribing)
- `GATTN id=<slot>,svc=<n>,char=<n>,status=UNSUB` - Sent when a subscription is removed (either locally or by the peer)

## GATT Server Events

Notifications when peers interact with our hosted attributes (reads/writes/CCCs).

- `GATTSWR id=<slot>,svc=<n>,char=<n>[,desc=<n>],wr=<wrc|wrr>,data=<hex>` - Sent when a GATT client writes to a characteristic or descriptor on the GATT server
  - `id=<slot>` - Connection slot index where the write occurred
  - `svc=<n>` - Service index (from GATT table)
  - `char=<n>` - Characteristic index within the service
  - `desc=<n>` - Optional descriptor index within the characteristic (only present for descriptor writes)
  - `wr=<wrc|wrr>` - Write type: `wrc` for write command (write without response), `wrr` for write request (write with response)
  - `data=<hex>` - The written data as a hexadecimal string
  - Example: `GATTSWR id=0,svc=0,char=1,wr=wrr,data=010203` - Write request to characteristic 1 in service 0
  - Example: `GATTSWR id=0,svc=0,char=1,desc=0,wr=wrc,data=FF00` - Write command to descriptor 0 of characteristic 1 in service 0

- `GATTSRD id=<slot>,svc=<n>,char=<n>[,desc=<n>],data=<hex>` - Sent when a GATT client reads a characteristic or descriptor on the GATT server (only if `gattsrd_event` setting is enabled)
  - `id=<slot>` - Connection slot index where the read occurred
  - `svc=<n>` - Service index (from GATT table)
  - `char=<n>` - Characteristic index within the service
  - `desc=<n>` - Optional descriptor index within the characteristic (only present for descriptor reads)
  - `data=<hex>` - The data that was read, in hex format (full characteristic/descriptor value, up to 512 bytes)
  - Example: `GATTSRD id=0,svc=0,char=1,data=010203` - Read from characteristic 1 in service 0
  - Example: `GATTSRD id=0,svc=0,char=1,desc=0,data=FF00` - Read from descriptor 0 of characteristic 1 in service 0

- `GATTSN id=<slot>,svc=<n>,char=<n>,action=<sub|unsub>,type=<none|not|ind>` - Sent when a GATT client subscribes to or unsubscribes from notifications or indications for a characteristic
  - `id=<slot>` - Connection slot index
  - `svc=<n>` - Service index (from GATT table)
  - `char=<n>` - Characteristic index within the service
  - `action=<sub|unsub>` - Action: `sub` for subscribe, `unsub` for unsubscribe
  - `type=<none|not|ind>` - Subscription type: `none` for disabled, `not` for notifications, `ind` for indications
  - Example: `GATTSN id=0,svc=0,char=0,action=sub,type=not` - Client subscribed to notifications for characteristic 0 in service 0
  - Example: `GATTSN id=0,svc=0,char=0,action=unsub,type=ind` - Client unsubscribed from indications for characteristic 0 in service 0

## Pairing/Bonding Events

Status of pairing security procedures and bond storage actions.

- `PAIRING_SECURITY_CHANGED id=<slot>,mac=<addr>,level=<n>` - Sent when security level changes successfully during pairing
- `PAIRING_SECURITY_CHANGED id=<slot>,mac=<addr>,level=<n>,err=<code>` - Sent when security level change fails during pairing
- `PAIRING_CANCELLED id=<slot>,mac=<addr>` - Sent when pairing is cancelled
- `PAIRING_CONFIRM id=<slot>,mac=<addr>` - Sent when Just Works pairing confirmation is required (respond with `AT+PAIRRESP id=<slot>,y` or `AT+PAIRRESP id=<slot>,n`)
- `PAIRING_PASSKEY_DISPLAY id=<slot>,mac=<addr>,passkey=<n>` - Sent when a passkey needs to be displayed (6-digit passkey shown, respond with `AT+PAIRRESP id=<slot>,y` or `AT+PAIRRESP id=<slot>,n`)
- `PAIRING_PASSKEY_ENTRY id=<slot>,mac=<addr>` - Sent when a passkey needs to be entered (respond with `AT+PAIRRESP id=<slot>,passkey=<n>`)
- `PAIRING_PASSKEY_CONFIRM id=<slot>,mac=<addr>,passkey=<n>` - Sent when numeric comparison pairing requires confirmation (respond with `AT+PAIRRESP id=<slot>,y` or `AT+PAIRRESP id=<slot>,n`)
- `PAIRING_OOB_REQUEST id=<slot>,mac=<addr>[,oob_type=local|remote|both]` - Sent when out-of-band pairing data is required (respond with `AT+PAIRRESP id=<slot>,<32hex>`)
- `PAIRING_COMPLETE id=<slot>,mac=<addr>,bonded=yes|no` - Sent when pairing completes successfully
- `PAIRING_FAILED id=<slot>,mac=<addr>,reason=<code>` - Sent when pairing fails

## Virtual Serial Port (VSP) Events

Indications of VSP mode changes and data-path activity.

- `VSP_MODE_ACTIVE id=<slot>` - Sent when VSP mode is successfully activated after `AT+VSPCON`
- `VSP_MODE_INACTIVE id=<slot>,reason=<reason>` - Sent when VSP mode is deactivated (reasons: `disconnected`, `unsubscribed`)
- `VSP_SVC_NOT_FOUND id=<slot>,expected_uuid=<uuid>` - Sent when VSP service UUID is not found in the GATT table
- `VSP_TX_NOT_FOUND id=<slot>,expected_uuid=<uuid>` - Sent when VSP TX characteristic UUID is not found in the VSP service
- `VSP_RX_NOT_FOUND id=<slot>,expected_uuid=<uuid>` - Sent when VSP RX characteristic UUID is not found in the VSP service
- `VSP_MODE_ERROR id=<slot>,err=<error>` - Sent when VSP mode activation fails (e.g., `tx_char_no_notify`, `subscribe_failed`)
- `VSP_AUTOCONNECT_FOUND` - Sent when the target MAC address is found during autoconnect scanning (before connection is initiated)
- `VSP_AUTOCONNECT_TIMEOUT` - Sent when autoconnect timeout expires without finding the target MAC address

## GPIO Pin Events

Interrupts based on GPIO pin change.

- `GPIOINT <ctrl>.<pin>=hi|lo` - GPIO input interrupt event triggered on configured edge(s)

## NFC Events

NFC tag field and read activity when NFC Type 2 Tag emulation is enabled.

- `NFC FIELD_ON` - NFC polling device field detected and the tag has been selected
- `NFC DATA_READ` - The polling device has read the registered NDEF payload
- `NFC FIELD_OFF` - External NFC field has been removed
- `NFC STOPPED` - NFC emulation has been stopped

These events are only emitted when the `nfc_event` setting is enabled (`ATS nfc_event=y`); by default they are suppressed.

# Command Format

Syntax rules and conventions for composing AT commands and parsing responses.

- Commands are terminated with `\r` (<CR> or carriage return)
- Responses are also terminated with `\r`
- Empty lines are ignored
- Commands are case-insensitive (automatically converted to uppercase)
- Spaces after "AT" are optional (e.g., `AT Z` and `ATZ` are equivalent)
- Spaces after "AT" in extended commands are also optional (e.g., `AT+HELP` and `AT +HELP` are equivalent)
- **A space is required between the command name and any parameters** (e.g., `ATI name` is valid, but `ATIname` is not; `AT+SCANFILTER rssi=50` is valid, but `AT+SCANFILTERrssi=50` is not)
- Commands that return data (e.g., `ATI <name>`) do not include an "OK" prefix
  - During BLE scanning, advertisement data is output in real-time:
  - `fmt=short` (default) emits `ADV/SCN: MAC=<address> TYPE=<n> RSSI=<rssi> LEN=<len> [NAME="<name>"] [DATA=<ad_data>]`
  - `fmt=ext` extends the line with `DS=<status> C:<0/1> S:<0/1> D:<0/1> SR:<0/1> E:<0/1> PHY=<primary>/<secondary> INT=<n> SID=<id>`
  - `TYPE` corresponds to the Bluetooth LE address type: `0` public, `1` random, `2` public identity, `3` random identity

# Usage Example

1. Connect to the UART at 115200 baud
2. Send commands terminated with `\r`:

```
AT
OK

AT I name
ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices

AT I board
BL54L15_DVK

AT I app_ver
1.0

AT I zep_ver
4.3.99

AT I ble_mac
XXXXXXXXXXXX

AT I phys
1mphy|2mphy|lecoded

AT I max_conn
8

AT I max_paired
16

AT I max_mtu
517

AT+SCAN t=10
OK
ADV: MAC=AABBCCDDEEFF RSSI=-45 NAME="Device Name" DATA=[01:06] [03:10] [09:FF]
SCN: MAC=AABBCCDDEEFF RSSI=-45 NAME="Device Name" DATA=[01:06]

AT+SCAN phy=lecoded
OK

AT+SCAN t=10,phy=both
OK

AT+SCAN t=5,fmt=ext
OK
ADV: MAC=112233445566 RSSI=-58 LEN=12 NAME="Beacon" DATA=[09:42] DS=0 C:1 S:1 D:0 SR:0 E:0 PHY=1M/- INT=16 SID=0

AT+SCANX
OK

AT+CONNECT mac=00112233445566
OK

AT+CONNECT mac=00112233445566,phy=lecoded
OK

AT+SCANFILTER rssi=50
OK

AT+SCANFILTER mac=AABBCCDDEEFF
OK

AT+SCANFILTER rssi=50,mac=AABBCCDDEEFF
OK

AT+SCANFILTER name="MyDevice"
OK

AT+SCANFILTER rssi=50,name="MyDevice"
OK

AT+SCANFILTER dups=no
OK

AT+SCANFILTERX
OK

AT S scan_interval=?
96

AT S scan_interval=120
OK

AT S scan_window=?
48

AT S scan_window=60
OK

AT I max_mtu
517

AT S iocap=?
justworks

AT S iocap=justworks|passkey_entry|passkey_display
OK

AT S vsp_svc_uuid=?
569a1101b87f490c92cb11ba5ea5167c

AT S vsp_tx_uuid=?
569a2000b87f490c92cb11ba5ea5167c

AT S vsp_rx_uuid=?
569a2001b87f490c92cb11ba5ea5167c

AT+CONNECT mac=00112233445566
OK
CONNECTED id=0,mac=00112233445566

AT+VSPCON mac=00112233445566
OK
CONNECTED id=0,mac=00112233445566
VSP_MODE_ACTIVE id=0
[VSP mode active - UART is now transparent link to BLE characteristics]

AT+REQMTU id=0
OK

AT+PAIR id=0
OK
PAIRING_SECURITY_CHANGED id=0,mac=00112233445566,level=2
PAIRING_COMPLETE id=0,mac=00112233445566,bonded=yes

AT S iocap=passkey_entry
OK

AT+PAIR id=0,level=3
OK
PAIRING_PASSKEY_ENTRY id=0,mac=00112233445566
AT+PAIRRESP id=0,passkey=123456
OK
PAIRING_COMPLETE id=0,mac=00112233445566,bonded=yes

AT+BONDLIST
OK
BOND mac=00112233445566,type=1
BONDLIST count=1

AT+BONDDEL mac=00112233445566
OK

AT+BONDLIST
OK
BONDLIST count=0

AT+PAIR id=0
OK
PAIRING_CONFIRM id=0,mac=00112233445566
AT+PAIRRESP id=0,y
OK
PAIRING_COMPLETE id=0,mac=00112233445566,bonded=yes

AT+HELP
OK
Supported commands:
  AT
  AT Z
  AT I <name>
  AT+SCAN [t=<n>][,phy=1mphy|lecoded|both][,fmt=short|ext]
  AT+SCANX
  AT+SCANFILTER rssi=<n>[,mac=<addr>][,name=<name>][,dups=yes|no]
  AT+SCANFILTERX
  AT+CONNECT mac=<addr>[,phy=1mphy|lecoded][,type=0|1]
  AT+CONNECTX [id=<n>]
  AT+VSPCON mac=<addr>[,phy=1mphy|lecoded][,type=0|1]
  AT+PAIR id=<n>[,level=2|3|4]
  AT+PAIRED id=<n>
  AT+PAIRRESP id=<n>,passkey=<n>|y|Y|n|N|<32hex>
  AT+BONDDEL mac=<addr>[,type=0|1]
  AT+BONDLIST
  AT+GATTQUERY id=<n>
  AT+GATTREAD id=<n>,svc=<n>,char=<n>[,desc=<n>][,fmt=hex|asc]
  AT+GATTWRITE id=<n>,svc=<n>,char=<n>[,desc=<n>][,wr=r|c][,fmt=hex|asc],data=<hex>|\"<ascii>\"
  AT+GATTSUB id=<n>,svc=<n>,char=<n>[,type=not|ind|both][,fmt=hex|asc]
  AT+GATTSUBX id=<n>,svc=<n>,char=<n>
  AT+GATTSADD type=<svc|char|desc>,[svc=<n>,[char=<m>]],uuid=<uuid>,len=<n>[,props=<rd|wrc|wrr|not|ind>][,perm=<none|enc|auth>]
  AT+GATTSREG
  AT+HELP

AT Z
[Module resets]
```

Note: Commands can be entered with or without spaces after "AT":
- `ATZ` and `AT Z` are equivalent
- `ATI name` and `AT I name` are equivalent
- `AT+HELP` and `AT +HELP` are equivalent

# Hardware

## Tested Platforms and Boards

Boards on which ZAPHOD has been built and exercised.

### Ezurio BL54L15 DVK

Nordic nRF54L15-based DVK; supports coded/2M PHY and extended advertising.

- **Board**: Ezurio BL54L15 DVK (bl54l15_dvk)
- **Hex file name**: `zaphod_vX.Y.Z_bl54l15_dvk.hex`
- **SoC**: Nordic nRF54L15 (Application MCU)
- **UART**: UART0 (mapped to UART30 in devicetree)
  - **TX**: P0.00 (pin 17)
  - **RX**: P0.01 (pin 18)
  - **RTS**: P0.02 (pin 19)
  - **CTS**: P0.03 (pin 36)
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 12 conn, 16 svc, 48 chars, 48 descs, 8 subs

### Ezurio BL652 DVK

Nordic nRF52832-based DVK; constrained RAM, no coded/2M PHY support.

- **Board**: Ezurio BL652 DVK (bl652_dvk)
- **Hex file name**: `zaphod_vX.Y.Z_bl652_dvk.hex`
- **SoC**: Nordic nRF52832
- **UART**: UART0
  - **TX**: P0.06
  - **RX**: P0.08
  - **RTS**: P0.05
  - **CTS**: P0.07
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 1 conn, 3 svc, 8 chars, 8 descs, 2 subs
- **Note**: Very low-RAM board (64 KB) with minimal configuration (1 connection, very conservative GATT cache). Coded PHY and 2M PHY are not supported by nRF52832 and are disabled.

### Ezurio BL653 DVK

Nordic nRF52833-based DVK; supports coded/2M PHY.

- **Board**: Ezurio BL653 DVK (bl653_dvk)
- **Hex file name**: `zaphod_vX.Y.Z_bl653_dvk.hex`
- **SoC**: Nordic nRF52833
- **UART**: UART0
  - **TX**: P0.06
  - **RX**: P0.08
  - **RTS**: P0.05
  - **CTS**: P0.07
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 6 conn, 8 svc, 16 chars, 16 descs, 4 subs
- **Note**: Low-RAM board with reduced configuration (6 connections, smaller GATT cache)

### Ezurio BL654 DVK

Nordic nRF52840-based DVK; supports coded/2M PHY with more resources.

- **Board**: Ezurio BL654 DVK (bl654_dvk)
- **Hex file name**: `zaphod_vX.Y.Z_bl654_dvk.hex`
- **SoC**: Nordic nRF52840
- **UART**: UART0
  - **TX**: P0.06
  - **RX**: P0.08
  - **RTS**: P0.05
  - **CTS**: P0.07
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 16 conn, 16 svc, 48 chars, 48 descs, 8 subs

### Ezurio BL654 USB Dongle

Nordic nRF52840-based USB dongle; supports coded/2M PHY with USB CDC ACM interface.

- **Board**: Ezurio BL654 USB (bl654_usb)
- **Hex file name**: `zaphod_vX.Y.Z_bl654_usb.hex`
- **SoC**: Nordic nRF52840
- **Interface**: USB CDC ACM (virtual serial port)
  - Uses native USB interface (no hardware UART for AT commands)
  - Enumerates as USB CDC ACM device
  - VID: 0x2fe3 (Ezurio), PID: 0x0100
  - Product: "ZAPHOD USB CDC ACM"
- **Limits**: 16 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: This board uses USB CDC ACM for the AT command interface instead of hardware UART. The USB device enumerates automatically when connected to a host, and DCD/DSR signals are automatically managed.

# Project Structure

```
ZAPHOD/
├── boards/
│   ├── bl54l15_dvk_nrf54l15_cpuapp.overlay  # Devicetree overlay for BL54L15 DVK
│   ├── bl652_dvk_nrf52832.overlay            # Devicetree overlay for BL652 DVK
│   ├── bl653_dvk_nrf52833.overlay            # Devicetree overlay for BL653 DVK
│   ├── bl654_dvk_nrf52840.overlay            # Devicetree overlay for BL654 DVK
│   ├── bl654_usb_nrf52840.conf               # Board config for BL654 USB
│   └── bl654_usb_nrf52840.overlay             # Devicetree overlay for BL654 USB
├── src/
│   ├── main.c          # Main application and command processing
│   ├── at_uart.c       # UART driver with interrupt handling
│   ├── at_uart.h       # UART API header
│   ├── at_ble.c        # BLE scanning implementation
│   ├── at_ble.h        # BLE API header
│   ├── at_settings.c   # Settings storage implementation
│   └── at_settings.h   # Settings API header
├── CMakeLists.txt      # Build configuration
├── prj.conf            # Kconfig options
└── README.md           # This file
```

# Configuration

Key Kconfig options in `prj.conf`:

- `CONFIG_SERIAL=y` - Serial driver support
- `CONFIG_UART_INTERRUPT_DRIVEN=y` - Interrupt-driven UART
- `CONFIG_RING_BUFFER=y` - Ring buffer support
- `CONFIG_LOG=y` - Logging support
- `CONFIG_REBOOT=y` - Reboot subsystem support (required for ATZ command)
- `CONFIG_BOOT_BANNER=n` - Disable Zephyr boot banner message
- `CONFIG_BT=y` - Bluetooth support
- `CONFIG_BT_OBSERVER=y` - BLE observer/scanning support
- `CONFIG_BT_EXT_ADV=y` - Enabled for extended advertising support
- `CONFIG_BT_SCAN_WITH_IDENTITY=n` - Disable scan with identity (not needed for this app)
- `CONFIG_BT_CTLR_PHY_CODED=y` - Enable LE Coded PHY support
- `CONFIG_BT_CTLR_PHY_2M=y` - Enable 2M PHY support
- `CONFIG_BT_MAX_CONN=2` - Maximum number of simultaneous BLE connections handled via AT commands
- `CONFIG_SETTINGS=y` - Settings subsystem for non-volatile storage
- `CONFIG_SETTINGS_NVS=y` - Use NVS (Non-Volatile Storage) backend for settings
- `CONFIG_NVS=y` - NVS driver support

# Building and Flashing

## Prerequisites

Tools and environment needed before building/flashing ZAPHOD.

- Zephyr RTOS development environment
- West tool
- Python virtual environment (if using venv)

## Build

Commands and options to configure and compile the firmware for supported boards.

For NFC-enabled builds (e.g. BL54L15 DVK, BL653 DVK, BL654 DVK), you must point Zephyr to Nordic's nrfxlib NFC module before building:
```bash
export NRF_NCS_BASE=/opt/nordic/ncs/v3.1.1
export ZEPHYR_EXTRA_MODULES="$NRF_NCS_BASE/nrfxlib"
export ZEPHYR_NRFXLIB_CMAKE_DIR="$NRF_NCS_BASE/nrfxlib"
```

For BL54L15 DVK:
```bash
cd /path/to/zephyrproject
source .venv/bin/activate  # If using venv
west build -p always -b bl54l15_dvk/nrf54l15/cpuapp myprojects/ZAPHOD
```

For BL652 DVK:
```bash
cd /path/to/zephyrproject
source .venv/bin/activate  # If using venv
west build -p always -b bl652_dvk myprojects/ZAPHOD
```

For BL653 DVK:
```bash
cd /path/to/zephyrproject
source .venv/bin/activate  # If using venv
west build -p always -b bl653_dvk myprojects/ZAPHOD
```

For BL654 DVK:
```bash
cd /path/to/zephyrproject
source .venv/bin/activate  # If using venv
west build -p always -b bl654_dvk myprojects/ZAPHOD
```

For BL654 USB Dongle:
```bash
cd /path/to/zephyrproject
source .venv/bin/activate  # If using venv
west build -p always -b bl654_usb myprojects/ZAPHOD
```

## Flash

How to program the built image onto target hardware.

For most boards (BL54L15 DVK, BL652 DVK, BL653 DVK, BL654 DVK):
```bash
west flash
```

### BL654 USB Dongle Special Flashing Instructions

The BL654 USB dongle does not have a built-in SWD debugger and uses a preloaded bootloader instead. Flashing requires `nrfutil` commands rather than `west flash`.

**Prerequisites:**
- `nrfutil` must be installed
- The `nrf5sdk-tools` command must be installed within `nrfutil`

**Flashing Steps:**

1. **Build the application** (if not already built):
   ```bash
   west build -p always -b bl654_usb myprojects/ZAPHOD
   ```

2. **Enter bootloader mode:**
   - Press the RESET button (located in a tiny hole on the logo side of the USB adapter)
   - The blue LED will start a fade pattern, indicating the bootloader is active

3. **Create a ZIP package for the bootloader:**
   ```bash
   nrfutil nrf5sdk-tools pkg generate \
     --hw-version 52 \
     --sd-req=0x00 \
     --application build/zephyr/zephyr.hex \
     --application-version 1 \
     zaphod.zip
   ```

4. **Flash the package via USB serial:**
   ```bash
   nrfutil nrf5sdk-tools dfu usb-serial -pkg zaphod.zip -p /dev/tty.usbmodemCD1898E5E1A11
   ```
   **Note:** Replace `/dev/tty.usbmodemCD1898E5E1A11` with the actual serial port device for your system:
   - Linux: `/dev/ttyACM0` (or similar)
   - Windows: `COMx` (e.g., `COM3`)
   - macOS: `/dev/tty.usbmodem*` (check with `ls /dev/tty.usbmodem*`)

For more detailed information, see the [Zephyr BL654 USB board documentation](https://docs.zephyrproject.org/latest/boards/ezurio/bl654_usb/doc/bl654_usb.html).

# Architecture

## Interrupt-Driven UART/USB CDC ACM Reception

Notes on UART/USB CDC ACM RX design to keep AT parsing responsive under load.

- **Hardware UART** (default for most boards): UART interrupts receive incoming bytes
- **USB CDC ACM** (alternative interface on certain platforms, e.g., BL654 USB dongle): USB CDC ACM interrupts receive incoming bytes via virtual serial port
- Data is buffered in a ring buffer (512 bytes) for both interfaces
- Work queue is triggered when data arrives
- The interface type (UART vs USB CDC ACM) is automatically detected at compile time based on the board configuration

## Work Queue Processing

Background work offloaded from ISRs to maintain responsiveness.

- Line processing runs in thread context (not ISR)
- Complete lines are detected (terminated by `\r`)
- Empty lines are automatically skipped
- Commands are processed asynchronously

## Callback-Based API

Key callbacks and flow used by the application to handle BLE and UART events.

- Commands trigger registered callbacks immediately
- Main loop remains free for other tasks
- Non-blocking operation

# License

SPDX-License-Identifier: Apache-2.0
