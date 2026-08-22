# ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices

A Zephyr-based AT command interface application for BLE modules.

Version: 0.6.2, Author: Erik Lins  <!-- Auto-updated by build_all.sh from src/version.h -->

**See the new fork [ZAPHOD-NCS](https://github.com/eriklins/ZAPHOD_NCS) which moves from upstream Zephyr to nRF Connect SDK. It drops support for Lyra targets but adds DFU FOTA and DFU UART bootloader functionality to certain target platforms.**

# Table of Contents

- [Overview](#overview)
- [Documentation](#documentation)
- [Hardware](#hardware)
  - [Tested Platforms and Boards](#tested-platforms-and-boards)
     - [Ezurio BL54L15 DVK](#ezurio-bl54l15-dvk)
     - [Ezurio BL54L15µ DVK](#ezurio-bl54l15u-dvk)
     - [Ezurio BL5340 DVK](#ezurio-bl5340-dvk)
     - [Ezurio BL652 DVK](#ezurio-bl652-dvk)
     - [Ezurio BL653 DVK](#ezurio-bl653-dvk)
     - [Ezurio BL654 DVK](#ezurio-bl654-dvk)
     - [Ezurio BL654 USB Dongle](#ezurio-bl654-usb-dongle)
     - [Ezurio Lyra 24 DVK P20](#ezurio-lyra-24-dvk-p20)
     - [Ezurio Lyra 24 DVK P10](#ezurio-lyra-24-dvk-p10)
     - [Ezurio Lyra 24 DVK S10](#ezurio-lyra-24-dvk-s10)
- [Project Structure](#project-structure)
- [Configuration](#configuration)
- [Building and Flashing](#building-and-flashing)
  - [Prerequisites](#prerequisites)
  - [Build](#build)
  - [Flash](#flash)
     - [Single-Core Targets](#single-core-targets)
     - [BL5340 DVK Special Flashing Instructions](#bl5340-dvk-special-flashing-instructions)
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

## Quick Test

After flashing the firmware, connect to the UART at 115200 baud and verify the device is working:

```
AT
OK

ATI name
ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices

ATI board
BL654_dvk
```

For more examples and detailed command sequences, see the [Quick Start Guide](doc/QSG.md).

# Documentation

**Quick Start Guide**: See the [ZAPHOD Quick Start Guide](https://github.com/eriklins/ZAPHOD/blob/main/doc/QSG.md) for a comprehensive introduction with command sequences for common use-cases.

**Reference Manual**: See the [ZAPHOD Reference Manual](https://github.com/eriklins/ZAPHOD/blob/main/doc/Ref_Manual.md) for the full list of AT commands, events, functionalites, architecture, build and flash instructions.

# Hardware

## Tested Platforms and Boards

Boards on which ZAPHOD has been built and exercised. The DVKs have been used for implementation and testing but the pre-compiled firmware builds do not depend on any hardware components of the DVK and only use the specific UART signals for the command interface. The pre-compiled firmware can be used on a bare module as well.

### Ezurio BL54L15 DVK

Nordic nRF54L15-based DVK; supports coded/2M PHY and extended advertising.

- **Board**: Ezurio BL54L15 DVK (bl54l15_dvk/nrf54l15/cpuapp)
- **Hex file name**: `zaphod_vX.Y.Z_bl54l15_dvk_nrf54l15.hex`
- **SoC**: Nordic nRF54L15 (Application MCU)
- **UART**: UART0 (mapped to UART30 in devicetree)
  - **TX**: P0.00 (pin 17)
  - **RX**: P0.01 (pin 18)
  - **RTS**: P0.02 (pin 19)
  - **CTS**: P0.03 (pin 36)
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 12 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: High-end variant with 256 KB RAM

### Ezurio BL54L15 DVK (nRF54L10 variant)

Nordic nRF54L10-based DVK; supports coded/2M PHY and extended advertising.

- **Board**: Ezurio BL54L15 DVK (bl54l15_dvk/nrf54l10/cpuapp)
- **Hex file name**: `zaphod_vX.Y.Z_bl54l15_dvk_nrf54l10.hex`
- **SoC**: Nordic nRF54L10 (Application MCU)
- **UART**: UART0 (mapped to UART30 in devicetree)
  - **TX**: P0.00 (pin 17)
  - **RX**: P0.01 (pin 18)
  - **RTS**: P0.02 (pin 19)
  - **CTS**: P0.03 (pin 36)
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 8 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: Mid-range variant with 192 KB RAM (reduced connection limit compared to nRF54L15 variant)

### Ezurio BL54L15u DVK

Nordic nRF54L15-based DVK (USB variant); supports coded/2M PHY and extended advertising.

- **Board**: Ezurio BL54L15u DVK (bl54l15u_dvk/nrf54l15/cpuapp)
- **Hex file name**: `zaphod_vX.Y.Z_bl54l15u_dvk_nrf54l15.hex`
- **SoC**: Nordic nRF54L15 (Application MCU)
- **UART**: UART0 (mapped to UART30 in devicetree)
  - **TX**: P0.00 (pin 38)
  - **RX**: P0.01 (pin 35)
  - **RTS**: P0.02 (pin 30)
  - **CTS**: P0.03 (pin 33)
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 12 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: High-end variant with 256 KB RAM (full SRAM reclaimed from RISC-V core)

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
- **Note**: Support dropped after v0.5.4 due to RAM constraints for new features.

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

### Ezurio BL5340 DVK

Nordic nRF5340-based DVK; dual-core architecture with application and network cores, supports coded/2M PHY and extended advertising.

- **Board**: Ezurio BL5340 DVK (bl5340_dvk)
- **Hex file name**: `zaphod_vX.Y.Z_bl5340_dvk.hex`
- **SoC**: Nordic nRF5340 (Application MCU - cpuapp)
- **UART**: UART0
  - **TX**: P0.20
  - **RX**: P0.22
  - **RTS**: P0.19
  - **CTS**: P0.21
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART)
- **Limits**: 8 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: High-end dual-core board with 256 KB RAM. Console/logging moved to UART1. NFC Type 2 Tag support enabled.
- **Dual-Core Architecture**: Requires separate builds for application core (cpuapp) and network core (cpunet). See [Building](#build) section for details.

### Ezurio Lyra 24 DVK P20

Silicon Labs EFR32BG24-based DVK; supports coded/2M PHY with high memory capacity.

- **Board**: Ezurio Lyra 24 DVK P20 (lyra_24_dvk_p20)
- **Hex file name**: `zaphod_vX.Y.Z_lyra_24_dvk_p20.hex`
- **SoC**: Silicon Labs EFR32BG24 (EFR32MG24BxxxF1536)
- **UART**: USART0
  - **TX**: PA0
  - **RX**: PA7
  - **RTS**: PA4
  - **CTS**: PA5
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART, RTS/CTS controlled as GPIOs)
- **Limits**: 16 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: High-RAM board (256 KB RAM, 1536 KB flash) with Silicon Labs Bluetooth stack. Supports LE Coded PHY and 2M PHY. Console/logging moved to EUSART0 (PB1/PB2) to free USART0 for AT commands. NFC is not supported on this board.

### Ezurio Lyra 24 DVK P10

Silicon Labs EFR32BG24-based DVK; supports coded/2M PHY with high memory capacity. Lower TX power variant compared to P20.

- **Board**: Ezurio Lyra 24 DVK P10 (lyra_24_dvk_p10)
- **Hex file name**: `zaphod_vX.Y.Z_lyra_24_dvk_p10.hex`
- **SoC**: Silicon Labs EFR32BG24 (EFR32MG24BxxxF1536)
- **UART**: USART0
  - **TX**: PA0
  - **RX**: PA7
  - **RTS**: PA4
  - **CTS**: PA5
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART, RTS/CTS controlled as GPIOs)
- **Limits**: 16 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: High-RAM board (256 KB RAM, 1536 KB flash) with Silicon Labs Bluetooth stack. Supports LE Coded PHY and 2M PHY. Lower TX power compared to P20 variant. Console/logging moved to EUSART0 (PB1/PB2) to free USART0 for AT commands. NFC is not supported on this board.

### Ezurio Lyra 24 DVK S10

Silicon Labs EFR32BG24-based DVK; supports coded/2M PHY with high memory capacity. Lower TX power variant compared to P20.

- **Board**: Ezurio Lyra 24 DVK S10 (lyra_24_dvk_s10)
- **Hex file name**: `zaphod_vX.Y.Z_lyra_24_dvk_s10.hex`
- **SoC**: Silicon Labs EFR32BG24 (EFR32MG24BxxxF1536)
- **UART**: USART0
  - **TX**: PA0
  - **RX**: PA7
  - **RTS**: PA4
  - **CTS**: PA5
- **Baud Rate**: 115200
- **Flow Control**: Disabled (3-wire UART, RTS/CTS controlled as GPIOs)
- **Limits**: 16 conn, 16 svc, 48 chars, 48 descs, 8 subs
- **Note**: High-RAM board (256 KB RAM, 1536 KB flash) with Silicon Labs Bluetooth stack. Supports LE Coded PHY and 2M PHY. Lower TX power compared to P20 variant. Console/logging moved to EUSART0 (PB1/PB2) to free USART0 for AT commands. NFC is not supported on this board.

# Project Structure

```
ZAPHOD/
├── boards/
│   ├── bl54l15_dvk_nrf54l15_cpuapp.conf       # Board config for BL54L15 DVK (nRF54L15)
│   ├── bl54l15_dvk_nrf54l15_cpuapp.overlay    # Devicetree overlay for BL54L15 DVK (nRF54L15)
│   ├── bl54l15_dvk_nrf54l10_cpuapp.conf       # Board config for BL54L15 DVK (nRF54L10)
│   ├── bl54l15_dvk_nrf54l10_cpuapp.overlay    # Devicetree overlay for BL54L15 DVK (nRF54L10)
│   ├── bl54l15u_dvk_nrf54l15_cpuapp.conf      # Board config for BL54L15u DVK (nRF54L15)
│   ├── bl54l15u_dvk_nrf54l15_cpuapp.overlay   # Devicetree overlay for BL54L15u DVK (nRF54L15)
│   ├── bl5340_dvk_nrf5340_cpuapp.conf         # Board config for BL5340 DVK (application core)
│   ├── bl5340_dvk_nrf5340_cpuapp.overlay      # Devicetree overlay for BL5340 DVK (application core)
│   ├── bl652_dvk_nrf52832.conf                # Board config for BL652 DVK
│   ├── bl652_dvk_nrf52832.overlay             # Devicetree overlay for BL652 DVK
│   ├── bl653_dvk_nrf52833.conf                # Board config for BL653 DVK
│   ├── bl653_dvk_nrf52833.overlay             # Devicetree overlay for BL653 DVK
│   ├── bl654_dvk_nrf52840.conf                # Board config for BL654 DVK
│   ├── bl654_dvk_nrf52840.overlay             # Devicetree overlay for BL654 DVK
│   ├── bl654_usb_nrf52840.conf                # Board config for BL654 USB
│   ├── bl654_usb_nrf52840.overlay             # Devicetree overlay for BL654 USB
│   ├── lyra_24_dvk_p20.conf                   # Board config for Lyra 24 DVK P20
│   ├── lyra_24_dvk_p20.overlay                # Devicetree overlay for Lyra 24 DVK P20
│   ├── lyra_24_dvk_p10.conf                   # Board config for Lyra 24 DVK P10
│   ├── lyra_24_dvk_p10.overlay                # Devicetree overlay for Lyra 24 DVK P10
│   ├── lyra_24_dvk_s10.conf                   # Board config for Lyra 24 DVK S10
│   └── lyra_24_dvk_s10.overlay                # Devicetree overlay for Lyra 24 DVK S10
├── configs/
│   └── nrf5340_cpunet_zaphod-bt_ll_sw_split.conf  # Network core config for BL5340 DVK dual-core build
├── doc/
│   ├── QSG.md                                 # Quick Start Guide
│   ├── Ref_Manual.md                          # Reference Manual (full AT command documentation)
│   ├── color-inline-code.lua                  # Pandoc filter for syntax highlighting
│   └── pandoc-header.tex                      # Pandoc LaTeX header for PDF generation
├── dts/
│   └── bindings/
│       └── zaphod,uart-rts-cts.yaml           # Custom devicetree binding for UART RTS/CTS
├── src/
│   ├── main.c                                 # Main application and command processing
│   ├── at_uart.c                              # UART driver with interrupt handling
│   ├── at_uart.h                              # UART API header
│   ├── at_ble.c                               # BLE implementation (scanning, connections, GATT)
│   ├── at_ble.h                               # BLE API header
│   ├── at_settings.c                          # Settings storage implementation
│   ├── at_settings.h                          # Settings API header
│   ├── at_nfc.c                               # NFC Type 2 Tag implementation (if enabled)
│   ├── at_nfc.h                               # NFC API header (if enabled)
│   └── version.h                              # Version information
├── build_all.sh                               # Build script for all boards and PDF generation
├── CMakeLists.txt                             # Build configuration
├── Kconfig                                    # Kconfig options definitions
├── prj.conf                                   # Project Kconfig options
└── README.md                                  # This file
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

High-level requirements for building and flashing ZAPHOD. See the **Prerequisites** subsection under [Build](#build) for detailed setup instructions.

- Zephyr RTOS development environment (upstream Zephyr 4.3.99 recommended)
- Nordic nRF Connect SDK (NCS) version 3.1.1 (for NFC-enabled builds)
- West tool
- Python virtual environment (if using venv)

## Build

Commands and options to configure and compile the firmware for supported boards.

### Prerequisites

Before building ZAPHOD, ensure you have the following installed and configured:

- **Zephyr RTOS**: Version 4.3.99 (upstream Zephyr, not from NCS)
  - This project uses upstream Zephyr RTOS, not the Zephyr version bundled with Nordic nRF Connect SDK (NCS)
  - Follow the [Zephyr Getting Started Guide](https://docs.zephyrproject.org/latest/develop/getting_started/index.html) to set up your Zephyr development environment
  - Ensure `west` tool is installed and configured
  - Python virtual environment (if using venv)

- **Nordic nRF Connect SDK (NCS)**: Version 3.1.1 (nrfxlib only)
  - **Note**: NCS is only used for the nrfxlib NFC library, not for Zephyr itself
  - Required for NFC-enabled builds (BL54L15 DVK, BL653 DVK, BL654 DVK)
  - Install NCS 3.1.1 to `/opt/nordic/ncs/v3.1.1` (or set `NRF_NCS_BASE` environment variable to your installation path)
  - The project references `$NRF_NCS_BASE/nrfxlib` for NFC Type 2 Tag support on nRF5x devices
  - The project defaults to NCS 3.1.1 to avoid compatibility issues with newer versions
  - Note: NCS 3.2.0 and later may have regressions in nrfxlib; stick with 3.1.1 for reliable builds

- **Hardware-specific tools** (for flashing):
  - For most boards: `west flash` (requires J-Link or compatible debugger)
  - For BL654 USB dongle: `nrfutil` with `nrf5sdk-tools` command installed

**Quick Build (All Boards):** Use the `build_all.sh` script to build for all supported boards at once:
```bash
cd /path/to/zephyrproject/myprojects/ZAPHOD
./build_all.sh
```
This will build hex files for all boards and generate PDF documentation. Use `./build_all.sh --pdf-only` to skip building and only generate PDFs.

**Manual Build (Single-Core Targets):**

For single-core boards (BL54L15 DVK variants, BL652 DVK, BL653 DVK, BL654 DVK, BL654 USB, Lyra 24 DVK P20/P10/S10), use the following build command pattern:

```bash
cd /path/to/zephyrproject
source .venv/bin/activate  # If using venv
west build -p always -b <board_name> myprojects/ZAPHOD
```

**Board names for single-core targets:**

- `bl54l15_dvk/nrf54l15/cpuapp` - BL54L15 DVK (nRF54L15 variant)
- `bl54l15_dvk/nrf54l10/cpuapp` - BL54L15 DVK (nRF54L10 variant)
- `bl54l15u_dvk/nrf54l15/cpuapp` - BL54L15u DVK
- `bl652_dvk` - BL652 DVK
- `bl653_dvk` - BL653 DVK
- `bl654_dvk` - BL654 DVK
- `bl654_usb` - BL654 USB Dongle
- `lyra_24_dvk_p20` - Lyra 24 DVK P20
- `lyra_24_dvk_p10` - Lyra 24 DVK P10
- `lyra_24_dvk_s10` - Lyra 24 DVK S10

**Note for NFC-enabled builds:** For boards with NFC support (BL54L15 DVK, BL653 DVK, BL654 DVK), you must point the build system to Nordic's nrfxlib NFC module from NCS before building:

```bash
export NRF_NCS_BASE=/opt/nordic/ncs/v3.1.1
export ZEPHYR_EXTRA_MODULES="$NRF_NCS_BASE/nrfxlib"
export ZEPHYR_NRFXLIB_CMAKE_DIR="$NRF_NCS_BASE/nrfxlib"
```

**Example build commands:**

```bash
# BL54L15 DVK (nRF54L15 variant)
west build -p always -b bl54l15_dvk/nrf54l15/cpuapp myprojects/ZAPHOD

# BL654 DVK
west build -p always -b bl654_dvk myprojects/ZAPHOD

# Lyra 24 DVK P20
west build -p always -b lyra_24_dvk_p20 myprojects/ZAPHOD

# Lyra 24 DVK P10
west build -p always -b lyra_24_dvk_p10 myprojects/ZAPHOD

# Lyra 24 DVK S10
west build -p always -b lyra_24_dvk_s10 myprojects/ZAPHOD
```

**For BL5340 DVK (Dual-Core Build):**

The BL5340 DVK uses a dual-core architecture. You need to build both the application core and the network core separately.

1. **Build the network core (Bluetooth controller)** using the standard hci_ipc sample:
   ```bash
   cd /path/to/zephyrproject
   source .venv/bin/activate  # If using venv
   west build -p always -b nrf5340dk/nrf5340/cpunet zephyr/samples/bluetooth/hci_ipc \
     -- -DCONF_FILE=$(pwd)/myprojects/ZAPHOD/configs/nrf5340_cpunet_zaphod-bt_ll_sw_split.conf
   ```

2. **Build the application core (ZAPHOD)**:
   ```bash
   cd /path/to/zephyrproject
   source .venv/bin/activate  # If using venv
   west build -p always -b bl5340_dvk/nrf5340/cpuapp myprojects/ZAPHOD
   ```

**Note**: The network core configuration file (`configs/nrf5340_cpunet_zaphod-bt_ll_sw_split.conf`) is included in the ZAPHOD project and is optimized for RAM constraints while maintaining full ZAPHOD functionality.

## Flash

How to program the built image onto target hardware.

### Single-Core Targets

For single-core boards (BL54L15 DVK variants, BL652 DVK, BL653 DVK, BL654 DVK, Lyra 24 DVK P20/P10/S10):

**Option 1: Using `west flash` (after building)**
```bash
west flash
```

**Option 2: Using `nrfjprog` (for pre-built hex files)**

This method is useful when flashing pre-built release hex files without rebuilding:

For Nordic nRF52/nRF53 boards:
```bash
nrfjprog -f nrf52 --program zaphod_vX.Y.Z_boardname.hex --chiperase --reset
```

For Nordic nRF54 boards:
```bash
nrfjprog -f nrf54 --program zaphod_vX.Y.Z_boardname.hex --chiperase --reset
```

For Silicon Labs boards (e.g., Lyra 24 DVK):
```bash
# Use J-Link Commander or J-Flash GUI (see board-specific documentation)
# west flash may also work depending on board support
west flash
```

**Note:** Replace `X.Y.Z` with the actual version number and `boardname` with the board identifier (e.g., `bl654_dvk`, `bl653_dvk`, `bl652_dvk`, `lyra_24_dvk_p20`, `lyra_24_dvk_p10`, `lyra_24_dvk_s10`).

### BL5340 DVK Special Flashing Instructions

The BL5340 DVK uses a dual-core architecture and requires flashing both the network core and application core separately. You can use either `west flash` (after building) or `nrfjprog` (for pre-built hex files).

**Option 1: Using `west flash` (after building each core)**

1. **Flash the network core** (requires `--recover` to erase both cores and reset security settings):
   ```bash
   west flash --recover -b nrf5340dk/nrf5340/cpunet
   ```

2. **Flash the application core**:
   ```bash
   west flash -b bl5340_dvk/nrf5340/cpuapp
   ```

**Option 2: Using `nrfjprog` (for pre-built hex files)**

This method is useful when flashing pre-built release hex files without rebuilding.

1. **Flash the network core** (with `--recover` to erase both cores):
   ```bash
   nrfjprog -f nrf53 --coprocessor CP_NETWORK --recover --program zaphod_vX.Y.Z_bl5340_dvk_cpunet.hex
   ```

2. **Flash the application core**:
   ```bash
   nrfjprog -f nrf53 --program zaphod_vX.Y.Z_bl5340_dvk.hex --reset
   ```

**Note:** Replace `X.Y.Z` with the actual version number (e.g., `0.5.1`). The `--recover` flag on the network core erases both cores and resets security settings, which is recommended for first-time flashing or when the device is in an unknown state.

### BL654 USB Dongle Special Flashing Instructions

The BL654 USB dongle does not have a built-in SWD debugger and uses a preloaded bootloader instead. Flashing requires `nrfutil` commands rather than `west flash`.

**Prerequisites:**
- `nrfutil` must be installed
- The `nrf5sdk-tools` command must be installed within `nrfutil`

**Flashing Steps:**

A pre-built DFU update package ZIP is available along with each [release](https://github.com/eriklins/ZAPHOD/releases). You can download this and proceed with step 3. 

1. **Build the application** (if not already built):
   ```bash
   west build -p always -b bl654_usb myprojects/ZAPHOD
   ```

2. **Create a ZIP package for the bootloader:**
   ```bash
   nrfutil nrf5sdk-tools pkg generate \
     --hw-version 52 \
     --sd-req=0x00 \
     --application build/zephyr/zephyr.hex \
     --application-version 1 \
     zaphod.zip
   ```

3. **Enter bootloader mode:**
   - Press the RESET button (located in a tiny hole on the logo side of the USB adapter)
   - The blue LED will start a fade pattern, indicating the bootloader is active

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

MIT License

Copyright (c) 2025 Erik Lins

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
