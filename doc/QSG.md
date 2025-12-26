# ZAPHOD - Quick Start Guide

**ZAPHOD** — Zephyr AT Protocol for Host-to-Radio Operations & Devices

A Zephyr-based AT command interface application for BLE modules.

Version: 0.4.1, Author: Erik Lins

# Overview

This Quick Start Guide provides practical examples and step-by-step instructions for using ZAPHOD's AT command interface to perform common BLE operations. The guide covers:

- **BLE Advertising:** How to compose and configure advertisement data, including scan responses, and how to save/load configurations for persistent use.

- **BLE Scanning:** How to scan for nearby devices, interpret scan results, and apply filters to focus on specific devices.

- **GATT Server:** How to compose a GATT table with custom services and characteristics on a peripheral device.

- **BLE Connections:** How to establish connections between devices, query GATT tables, and interact with characteristics through read, write, and notification operations.

Each section includes example command sequences with expected outputs to help you get started quickly with ZAPHOD.

**Reference Manual**: See the [ZAPHOD Reference Manual](https://github.com/eriklins/ZAPHOD/blob/main/doc/Ref_Manual.md) for the full list of AT commands, events, functionalites, architecture, build and flash instructions.

# Table of Contents

- [Overview](#overview)
- [BLE Advertising](#ble-advertising)
  - [Compose a Simple Advert Report](#compose-a-simple-advert-report)
  - [Add a Scan Report to the Advert Set](#add-a-scan-report-to-the-advert-set)
  - [Save the Advert Report for Future Use](#save-the-advert-report-for-future-use)
  - [Enable Automatic Start of Advertising](#enable-automatic-start-of-advertising)
- [BLE Scanning](#ble-scanning)
  - [Start LE Scanning](#start-le-scanning)
    - [Scanning with Extended Output](#scanning-with-extended-output)
  - [Filtering the Scan Output](#filtering-the-scan-output)
- [Composing a GATT Table on a Peripheral](#composing-a-gatt-table-on-a-peripheral)
- [Connecting to a Peripheral Device](#connecting-to-a-peripheral-device)
  - [Querying the Peripheral's GATT Table](#querying-the-peripherals-gatt-table)
  - [Accessing GATT Elements](#accessing-gatt-elements)
    - [Reading a Characteristic](#reading-a-characteristic)
    - [Writing a Characteristic](#writing-a-characteristic)
    - [Subscribing Notifications of a Characteristic](#subscribing-notifications-of-a-characteristic)
  - [Disconnecting from a Peripheral Device](#disconnecting-from-a-peripheral-device)
- [BLE Pairing](#ble-pairing)
  - [Basic Information](#basic-information)
     - [I/O Capability Combinations](#io-capability-combinations)
        - [Recommended Combinations](#recommended-combinations)
        - [Works but Falls Back to Just Works](#works-but-falls-back-to-just-works)
        - [Flexible Combinations (Multiple Methods)](#flexible-combinations-multiple-methods)
     - [Best Practices](#best-practices)
     - [Security Levels](#security-levels)
     - [Summary](#summary)
  - [Preparing for Pairing](#preparing-for-pairing)
  - ["justworks" Pairing](#justworks-pairing)
  - [Pairing with Passkey](#pairing-with-passkey)
  - [Using a Static Passkey](#using-a-static-passkey)
  - [Querying the Pairing Status](#querying-the-pairing-status)
- [Bonding](#bonding)
  - [First Connection Requires Passkey Entry](#first-connection-requires-passkey-entry)
  - [Subsequent Connections do not Require Passkey Entry](#subsequent-connections-do-not-require-passkey-entry)
  - [Testing Whether a Device has a Bond](#testing-whether-a-device-has-a-bond)
  - [Removing a Device from the Bonded Device Database](#removing-a-device-from-the-bonded-device-database)
- [Virtual Serial Port](#virtual-serial-port)
  - [Set Up the Peripheral for VSP Mode](#set-up-the-peripheral-for-vsp-mode)
  - [Checking the VSP GATT Table](#checking-the-vsp-gatt-table)
  - [Establishing a VSP Mode Connection](#establishing-a-vsp-mode-connection)
  - [VSP Mode Autoconnect](#vsp-mode-autoconnect)
  - [Disconnecting a VSP Mode Connection](#disconnecting-a-vsp-mode-connection)
- [License](#license)
  
# BLE Advertising

Let's compose a BLE advert and scan report with various AD elements with ZAPHOD AT commands.

# Compose a Simple Advert Report

We add two AD elements to the advert report. One is type 0x01 (Flags) with content 0x06 (bit 1: "LE General Discoverable Mode", bit 2: "BR/EDR Not Supported") and one is type 0x09 (Complete Local Name) with content "ZAPHOD-P". The -P should indicate the peripheral role of the device.

```
AT+ADVCLR
OK
AT+ADVADD ad=0x01,data=06
OK,idx=0
AT+ADVADD ad=0x09,data="ZAPHOD-P"
OK,idx=1
AT+ADVSTART type=ADV_IND,int=250
OK
```

# Add a Scan Report to the Advert Set

We add an AD element of type 0x07 (Complete List of 128-bit Service UUIDs) to the scan report. Then we stop advertising and start it again to leverage to new report. Alternatively we could also do `AT+ADVRESTART` to stop and restart advertising with the previous type and interval settings.

```
AT+ADVADD rpt=scn,ad=0x07,data=FACE100008154711FEEDC0FFEEBABE00
OK,idx=0
AT+ADVSTOP
OK
AT+ADVSTART type=ADV_IND,int=250
OK
```

# Save the Advert Report for Future Use

With the command `AT+ADVSAVE` we can store the active advert and scan report in non-volatile memory (NVM). `AT+ADVLOAD` reads back the stored report and we can start advertising it.

```
AT+ADVSAVE
OK
AT+ADVCLR
OK
AT+ADVLOAD
OK
AT+ADVSTART type=ADV_IND,int=250
OK
```

# Enable Automatic Start of Advertising

If we want to start advertising an NVM stored report after power up or reset we can set the config key `ATS adv_autostart` with type and interval. With this setting, adverts are also restarted automatically after a BLE disconnect.

```
ATS adv_autostart=ADV_IND|250
OK
ATZ
OK
```

# BLE Scanning

Now we use ZAPHOD AT commands to scan for BLE devices.

# Start LE Scanning

The command `AT+SCAN` starts LE scanning and prints received advert data including the device MAC address, advert type, RSSI level, length and AD data fields in the below format. Adding the parameter `t=5` adds a timeout of 5 seconds and without that it scans indefinitely.

```
AT+SCAN t=5
OK
ADV: MAC=7318C3A3DC9E TYPE=1 RSSI=-95 LEN=17 DATA=[01:1A] [0A:11] [FF:4C0010050B1C8A9936]
ADV: MAC=90F157F611D4 TYPE=0 RSSI=-73 LEN=9 DATA=[01:06] [FF:87000E77]
SCN: MAC=90F157F611D4 TYPE=0 RSSI=-73 LEN=0
ADV: MAC=76CDD5EBE209 TYPE=1 RSSI=-30 LEN=19 DATA=[01:1A] [0A:0C] [FF:4C001007351FF0B16E3038]
SCN: MAC=76CDD5EBE209 TYPE=1 RSSI=-30 LEN=0
ADV: MAC=90F157F611D4 TYPE=0 RSSI=-70 LEN=9 DATA=[01:06] [FF:87000E77]
SCN: MAC=90F157F611D4 TYPE=0 RSSI=-70 LEN=0
ADV: MAC=7CE0E5CAED48 TYPE=1 RSSI=-39 LEN=27 DATA=[01:1A] [FF:4C000908133FC0A82A7D1B581608006A54D8C14A9A80]
ADV: MAC=611A51B0DF49 TYPE=1 RSSI=-39 LEN=31 DATA=[01:1A] [FF:4C000C0E087691645EB8F8E66F8543BE8CA91006021D05B00128]
...
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA]
...
ADV: MAC=48E15CABF47F TYPE=0 RSSI=-65 LEN=17 DATA=[01:1A] [0A:0C] [FF:4C0010050A142F575B]
SCN: MAC=48E15CABF47F TYPE=0 RSSI=-65 LEN=0
ADV: MAC=5F8239922931 TYPE=1 RSSI=-39 LEN=31 DATA=[01:1A] [FF:4C000C0E087691645EB8F8E66F8543BE8CA91006021D05B00128]
SCN: MAC=5F8239922931 TYPE=1 RSSI=-39 LEN=0
ADV: MAC=4C63489E4EB3 TYPE=1 RSSI=-93 LEN=18 DATA=[01:1A] [0A:0C] [FF:4C001006011DF47EE268]
SCN: MAC=4C63489E4EB3 TYPE=1 RSSI=-94 LEN=0
...
```

## Scanning with Extended Output

We can add the paramter `fmt=ext` to the scan command and receive more detailed device information in the ouput. This includes 

- `DS=?` - Data Status, Indicates the completeness of the advertisement data
  - 0 = Complete data (all data received)
  - 1 = Incomplete data (more data available, typically in scan response)
  - 2 = Truncated data (data was too long and got cut off)
- `C:?` - Connectable
  - 1 = Connectable (device accepts connections)
  - 0 = Non-connectable (device does not accept connections)
- `S:?` - Scannable
  - 1 = Scannable (device responds to scan requests)
  - 0 = Non-scannable (device does not respond to scan requests)
- `D:?` - Directed
  - 1 = Directed advertisement (targeted to a specific device)
  - 0 = Undirected advertisement (broadcast to anyone)
- `SR:?` - Scan Response
  - 1 = This is a scan response packet (response to a scan request)
- 0 = This is an advertisement packet (not a scan response)
- `E:?` - Extended Advertising
  - 1 = Extended advertising (uses extended advertising PDUs)
  - 0 = Legacy advertising (uses legacy advertising PDUs)
- `INT=?` - Advertising interval in units of 0.625ms
  - 0 typically means the interval is not available or not applicable
  - For legacy advertising, common values are 20ms (32 units) to 10.24s (16384 units)
- `SID=?` - Set ID, Extended advertising set identifier (0-15 for extended advertising)
  - 255 (0xFF) = Not applicable (legacy advertising) or invalid

```
AT+SCAN t=5,fmt=ext
OK
ADV: MAC=6D56E2D4D15B TYPE=1 RSSI=-63 LEN=27 DATA=[01:1A] [FF:4C0009081354C0A82A7C1B58160800B744F33C9614F8] PHY=1MPHY/- DS=0 C:0 S:0 D:0 SR:0 E:0 INT=0 SID=255
ADV: MAC=76CDD5EBE209 TYPE=1 RSSI=-31 LEN=19 DATA=[01:1A] [0A:0C] [FF:4C001007351FF0B16E3038] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=76CDD5EBE209 TYPE=1 RSSI=-30 LEN=0 PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=48E15CABF47F TYPE=0 RSSI=-62 LEN=17 DATA=[01:1A] [0A:0C] [FF:4C0010050A142F575B] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=48E15CABF47F TYPE=0 RSSI=-62 LEN=0 PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
...
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
...
ADV: MAC=48E15CABF47F TYPE=0 RSSI=-63 LEN=17 DATA=[01:1A] [0A:0C] [FF:4C0010050A142F575B] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=48E15CABF47F TYPE=0 RSSI=-63 LEN=0 PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=7CE0E5CAED48 TYPE=1 RSSI=-33 LEN=27 DATA=[01:1A] [FF:4C000908133FC0A82A7D1B581608006A54D8C14A9A80] PHY=1MPHY/- DS=0 C:0 S:0 D:0 SR:0 E:0 INT=0 SID=255
...
```

# Filtering the Scan Output

With the `AT+SCANFILTER` command we can apply various filters to the scanning. Adding the parameter `rssi=30` to the command will limit scanning to devices in close proximity with RSSI better than -30dBm.

```
AT+SCANFILTER rssi=30
OK
AT+SCAN t=5,fmt=ext
OK
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=4725CCC5D8C9 TYPE=1 RSSI=-30 LEN=19 DATA=[01:1A] [0A:0C] [FF:4C001007391F93F4DC2378] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=4725CCC5D8C9 TYPE=1 RSSI=-30 LEN=0 PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=4725CCC5D8C9 TYPE=1 RSSI=-30 LEN=19 DATA=[01:1A] [0A:0C] [FF:4C001007391F93F4DC2378] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=4725CCC5D8C9 TYPE=1 RSSI=-30 LEN=0 PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=4725CCC5D8C9 TYPE=1 RSSI=-30 LEN=19 DATA=[01:1A] [0A:0C] [FF:4C001007391F93F4DC2378] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=4725CCC5D8C9 TYPE=1 RSSI=-30 LEN=0 PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:0 E:0 INT=0 SID=255
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA] PHY=1MPHY/- DS=0 C:1 S:1 D:0 SR:1 E:0 INT=0 SID=255
```

The parameter `name="ZAPHOD"` will limit scanning to devices including "ZAPHOD" in their device name.

```
AT+SCANFILTER name="ZAPHOD"
OK
AT+SCAN t=5
OK
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-31 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-34 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-34 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-31 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-34 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
```

**Note:** Entering subsequent `AT+SCANFILTER` commands with different parameters will add up the filters. `AT+SCANFILTER rssi=30` followed by `AT+SCANFILTER name="ZAPHOD"` later will only show device with name "ZAPHOD" and RSSI better than -30dBm. Use the command `AT+SCANFILTERX` to clear the filter settings and start fresh.

We can also limit the scanning to devices with a specific MAC address with the parameter `mac=DCC44A3890F8`.

```
AT+SCANFILTER mac=DCC44A3890F8
OK
AT+SCAN t=5
OK
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-34 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-34 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-29 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA]
ADV: MAC=DCC44A3890F8 TYPE=1 RSSI=-31 LEN=13 NAME="ZAPHOD-P" DATA=[01:06] [09:5A4150484F442D50]
SCN: MAC=DCC44A3890F8 TYPE=1 RSSI=-30 LEN=18 DATA=[07:00BEBAEEFFC0EDFE114715080010CEFA]
```

# Composing a GATT Table on a Peripheral

Communication in BLE is all about exchanging data over services and characteristics in a GATT table exposed by a peripheral device (GATT server). The below command sequence composes a GATT table with one service and two 20 byte long characteristics, one is readable and notifyable, one is writeable with or without response (write command).

```
AT+GATTSADD type=svc,uuid=FACE100008154711FEEDC0FFEEBABE00
OK,svc=0
AT+GATTSADD type=char,svc=0,uuid=FACE100108154711FEEDC0FFEEBABE00,len=20,props=rd|not
OK,svc=0,char=0
AT+GATTSADD type=char,svc=0,uuid=FACE100208154711FEEDC0FFEEBABE00,len=20,props=wrc|wrr
OK,svc=0,char=1
AT+GATTSREG
OK
```

Let's update the content of the readable characteric so that a potential GATT client has something to read.

```
AT+GATTSUPD svc=0,char=0,data="HeartOfGold"
OK
```

# Connecting to a Peripheral Device

We can now connect from one ZAPHOD based central device to a peripheral with the command `AT+CONNECT`. The command takes minimum the target MAC address as parameter. Once the connection has been established we should see the asynchronous `CONNECTED` event along with the id of the connection and the peer's MAC address on both ends. Depending on the platform we can have multiple simultaneous connections and each connection gets assigned an `id=?`

**On the central**:

```
AT+CONNECT mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
```

**On the peripheral:**

```
CONNECTED id=0,mac=EDFF171014B4
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
```

**Note:** The asynchronous `PHY_CHANGED` event depends on preferred/default phy settings in the devices' BLE stack. With ZAPHOD this comes from `ATS default_phy=<1mphy|2mphy|lecoded>` and which phys are available on your platform (see `ATI phys` for available phys).

# Querying the Peripheral's GATT Table

The command `AT+GATTQUERY id=<n>` on the central device lets us read the exposed GATT table information from the peripheral with the given connection id. Available services, characteristics and descriptors are shown in the below format.

```
AT+GATTQUERY id=0
OK
GATT id=0,status=OK,services=3,chars=8,descs=1
svc[0] handles=1-8 uuid=0x1801
  char[0] svc=0 handle=2 value=3 props=0x20 (ind) uuid=0x2A05
    desc[0] svc=0 char=0 handle=4 uuid=0x2902
  char[1] svc=0 handle=5 value=6 props=0x0A (rd|wrr) uuid=0x2B29
  char[2] svc=0 handle=7 value=8 props=0x02 (rd) uuid=0x2B2A
svc[1] handles=9-15 uuid=0x1800
  char[0] svc=1 handle=10 value=11 props=0x02 (rd) uuid=0x2A00
  char[1] svc=1 handle=12 value=13 props=0x02 (rd) uuid=0x2A01
  char[2] svc=1 handle=14 value=15 props=0x02 (rd) uuid=0x2A04
svc[2] handles=16-20 uuid=FACE1000-0815-4711-FEED-C0FFEEBABE00
  char[0] svc=2 handle=17 value=18 props=0x0C (wrc|wrr) uuid=FACE1002-0815-4711-FEED-C0FFEEBABE00
  char[1] svc=2 handle=19 value=20 props=0x12 (rd|not) uuid=FACE1001-0815-4711-FEED-C0FFEEBABE00
    desc[0] svc=2 char=1 handle=21 uuid=0x2902
ENDGATT
```

**What's included in the GATT table listing?**

- The first line `GATT id=0...` is a short summary of status and how many services, characteristics and descriptors we discovered on the connection with the given id.
- each GATT service is enumerated starting with zero (svc[0]...svc[2]) and comes with either a 16 bit or 128 bit UUID.
- each service can have multiple characteristics enumerated from zero (char[0]...char[2]) and they come with properties (rd,wrc,wrr,not,ind) and a 16 bit or 128 bit UUID.
- each characteristic can have multiple descriptors enumerated from zero (desc[0]...)

**Above GATT table with further details:**

| Entry | Type | UUID | Description | Props |
| ----- | ---- | ---- | ----------- | ----- |
| svc[0] | Service | 0x1801 | Generic Attribute (GATT) Service | |
| svc[0]/char[0] | Characteristic | 0x2A05 | Service Changed Characteristic | indicate |
| svc[0]/char[0]/desc[0] | Descriptor | 0x2902 | Client Characteristic Configuration Descriptor - CCCD | |
| svc[0]/char[1] | Characteristic | 0x2B29 | Client Supported Features | read, write with response |
| svc[0]/char[2] | Characteristic | 0x2B2A | Database Hash | read |
| svc[1] | Service | 0x1800 | Generic Access Service | |
| svc[1]/char[0] | Characteristic | 0x2A00 | Device Name | read |
| svc[1]/char[1] | Characteristic | 0x2A01 | Appearance | read |
| svc[1]/char[2] | Characteristic | 0x2A04 | Slave Connection Interval | read |
| svc[2] | Service | FACE1000-0815-4711-FEED-C0FFEEBABE00 | Our Service | |
| svc[2]/char[0] | Characteristic | FACE1000-0815-4711-FEED-C0FFEEBABE00 | Our first characteristic | write command, write with response |
| svc[2]/char[1] | Characteristic | FACE1000-0815-4711-FEED-C0FFEEBABE00 | Our first characteristic | read |
| svc[2]/char[1]/desc[0] | Descriptor | 0x2902 | Client Characteristic Configuration Descriptor - CCCD | |

# Accessing GATT Elements

## Reading a Characteristic

We can read a specific characteristic with the command `AT+GATTREAD` and parameters indicating the active connection, service id, characteristic id and optional format to output the value in either hex characters (default if omitted) or as ASCII.

```
AT+GATTREAD id=0,svc=2,char=1,fmt=asc
OK
GATTRD id=0,status=OK,data="HeartOfGold"
```

## Writing a Characteristic

The command `AT+GATTSWRITE` allows us to write a specific characteristic of the GATT table. Similar to the read command we need to specify the connection id, the service and characteristic id's plus adding the parameter `data` with data either in hex (default) or ASCII format.

We can also add an optional parameter `wr=<c|r>` to force write command (without response) or write response in case the characteristic properties support both.

On the peripheral (GATT server) side we receive an asynchronous event for each write command indicating which connection/service/characteristic has been written to, the used write mode and the written data in hex format.

**On the central**:

```
AT+GATTWRITE id=0,svc=2,char=0,data=01020304
OK
GATTWR id=0,status=OK

AT+GATTWRITE id=0,svc=2,char=0,data="ABCD"
OK
GATTWR id=0,status=OK

AT+GATTWRITE id=0,svc=2,char=0,wr=c,data="ABCD"
OK
GATTWR id=0,status=OK
```

**On the peripheral:**

```
GATTSWR id=0,svc=0,char=0,wr=wrr,data=01020304

GATTSWR id=0,svc=0,char=0,wr=wrr,data=41424344

GATTSWR id=0,svc=0,char=0,wr=wrc,data=41424344
```

## Subscribing Notifications of a Characteristic

**On the central**:

1) With the command `AT+GATTSUB` we subscribe notifications or indications of a specific characteristic. The optional parameter `fmt=<hex|asc>` sets the output format for the data in notification events. If the subsciption succeeded we receive an asynchronous `GATTN` event indicating which characteristic was subscribed to and the type (notify or indicate). If the characteristic supports both notify and indicate we can use the parameter `type=<not|ind>` to force a specific type.

```
AT+GATTSUB id=0,svc=2,char=1,fmt=asc
GATTSUB id=0,svc=2,char=1,status=SUB,type=not
OK
```

2) When the client updates the characteristic value we receive an asynchronous event

```
GATTN id=0,svc=2,char=1,type=not,data="Improbability"
```

**On the peripheral:**

1) The asynchronous event `GATTSN` indicates that the client has subscribed to notifications of a specific characteristic and which type (notify or indicate).

```
GATTSN id=0,svc=0,char=1,action=sub,type=not
```

2) With `AT+GATTSUPD` we can update the value of a characteristic and in case this supports notifications and a client has subscribed it will trigger a notification on client side.

```
AT+GATTSUPD svc=0,char=0,data="Improbability"
OK
```

# Disconnecting from a Peripheral Device

With `AT+CONNECTX` we can disconnect an active connection with id.

**On the central**:

```
AT+CONNECTX id=0
OK
DISCONNECTED id=0,reason=0x16
```

**On the peripheral:**

```
DISCONNECTED id=0,reason=0x13
```

# BLE Pairing

# Basic Information

BLE pairing allows two devices to establish a secure connection with encryption and optional authentication. The pairing method used depends on the I/O capabilities (`ATS iocap` setting) configured on both the central and peripheral devices.

## I/O Capability Combinations

The Bluetooth stack automatically selects the best pairing method based on the I/O capabilities of both devices. Here's a summary of which combinations work well:

### Recommended Combinations

| Central iocap | Peripheral iocap | Pairing Method | Events |
|---|---|----|------|
| `justworks` | `justworks` | Just Works | `PAIRING_CONFIRM` on both |
| | | | |
| `passkey_display` | `passkey_entry` | Passkey Entry | Central: `PAIRING_PASSKEY_DISPLAY`, Peripheral: `PAIRING_PASSKEY_ENTRY` |
| | | | |
| `passkey_entry` | `passkey_display` | Passkey Entry | Central: `PAIRING_PASSKEY_ENTRY`, Peripheral: `PAIRING_PASSKEY_DISPLAY` |
| | | | |
| `passkey_compare` | `passkey_compare` | Passkey Confirm (Numeric Comparison) | `PAIRING_PASSKEY_CONFIRM` on both |
| | | | |
| `out-of-band` | `out-of-band` | Out-of-Band | `PAIRING_OOB_REQUEST` on both |

### Works but Falls Back to Just Works

| Central iocap | Peripheral iocap | Result | Note |
|---|---|----|------|
| `passkey_display` | `passkey_display` | Just Works | Neither can enter -> fallback |
| | | | |
| `passkey_entry` | `passkey_entry` | Just Works | Neither can display -> fallback |

### Flexible Combinations (Multiple Methods)

| Central iocap | Peripheral iocap | Possible Methods | Recommendation |
|---|---|----|----|
| `justworks, passkey_display` | `justworks, passkey_entry` | Just Works or Passkey Entry | Stack chooses best method |
| | | | |
| `justworks, passkey_compare` | `justworks, passkey_compare` | Just Works or Passkey Confirm | Stack chooses best method |
| | | | |
| `passkey_display, passkey_compare` | `passkey_entry` | Passkey Entry or Passkey Confirm | Stack chooses based on security level |

## Best Practices

1. **Always include `justworks` as a fallback:**
   ```
   ATS iocap=justworks|passkey_display
   ```
   This ensures pairing works even if the peer only supports Just Works. However, if security level will be 3/4, it might fail.

2. **For MITM protection (L3/L4 security):**
   - Use `passkey_entry` + `passkey_display` (one enters, one displays)
   - Or `passkey_compare` on both (numeric comparison)

3. **For maximum compatibility:**
   ```
   ATS iocap=justworks|passkey_entry|passkey_display|passkey_compare
   ```
   Supports all methods; the stack will choose the best one.

4. **For simple devices (no display/keyboard):**
   ```
   ATS iocap=justworks
   ```
   Works with any peer.

## Security Levels

- **L2 (encryption only):** Requires `justworks`
- **L3/L4 (MITM protection):** Requires `passkey_entry`, `passkey_display`, `passkey_compare`, or `out-of-band`

## Summary

- **Works well:** Display + Entry, Compare + Compare, Just Works + Just Works
- **Falls back:** Display + Display, Entry + Entry (both fall back to Just Works)
- **Most flexible:** Include multiple methods and let the stack choose
- **Most secure:** Use passkey methods for L3/L4 security
- **Simplest:** Use `justworks` for basic pairing

The Bluetooth stack automatically selects the pairing method based on both devices' I/O capabilities and the requested security level.

# Preparing for Pairing

**On the central**:

On the central we only need to set the io capabilities and go for only `justworks` initially.

```
ATS iocap=justworks
```

**On the peripheral:**

We set the io capabilities to `justworks` and `passkey_display`, create a minimal GATT table with one readable characteristic which gets permission `enc` for encrypted. The minimum iocap for encryption is `justworks` so let's start with that. We also update the characteristc value with some string.

```
ATS iocap=justworks
OK
AT+GATTSADD type=svc,uuid=FACE100008154711FEEDC0FFEEBABE00
OK,svc=0
AT+GATTSADD type=char,svc=0,uuid=FACE100108154711FEEDC0FFEEBABE00,len=20,props=rd|not,perm=enc
OK,svc=0,char=0
AT+GATTSREG
OK
AT+GATTSUPD svc=0,char=0,data="Pairing has worked!"
OK
```

# "justworks" Pairing

We can now connect from the central to the peripheral in the same way like we already did above but when we now try to read the characteristic, the permission setting on the peripheral's GATT table will trigger the pairing. Since we configured security level 2 in the GATT table, `justworks` pairing is sufficient and since we set the io capabilities to `justworks` as well, the stacks will go for that pairing method which does not require any user interaction.

**On the central**:

After the `AT+GATTREAD` command the peripheral will force pairing and we get the `PAIRING_COMPLETE` event as well as the `PAIRING_SECURITY_CHANGED` event followed by the successful `GATTRD` event with the string we updated into the GATT characteristic on the peripheral.

```
AT+CONNECT mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
AT+GATTQUERY id=0
OK
GATT id=0,status=OK,services=3,chars=7,descs=2
svc[0] handles=1-8 uuid=0x1801
  char[0] svc=0 handle=2 value=3 props=0x20 (ind) uuid=0x2A05
    desc[0] svc=0 char=0 handle=4 uuid=0x2902
  char[1] svc=0 handle=5 value=6 props=0x0A (rd|wrc) uuid=0x2B29
  char[2] svc=0 handle=7 value=8 props=0x02 (rd) uuid=0x2B2A
svc[1] handles=9-15 uuid=0x1800
  char[0] svc=1 handle=10 value=11 props=0x0A (rd|wrc) uuid=0x2A00
  char[1] svc=1 handle=12 value=13 props=0x02 (rd) uuid=0x2A01
  char[2] svc=1 handle=14 value=15 props=0x02 (rd) uuid=0x2A04
svc[2] handles=16-19 uuid=FACE1000-0815-4711-FEED-C0FFEEBABE00
  char[0] svc=2 handle=17 value=18 props=0x12 (rd|not) uuid=FACE1001-0815-4711-FEED-C0FFEEBABE00
    desc[0] svc=2 char=0 handle=19 uuid=0x2902
ENDGATT
AT+GATTREAD id=0,svc=2,char=0,fmt=asc
OK
PAIRING_COMPLETE id=0,mac=DCC44A3890F8,bonded=no
PAIRING_SECURITY_CHANGED id=0,mac=DCC44A3890F8,level=2
GATTRD id=0,status=OK,data="Pairing has worked!"
```

**On the peripheral:**

Once the central tries to read the GATT characteristic with `perm=enc` setting, the peripheral automatically triggers pairing and once completed we get the events `PAIRING_CONFIRM`, `PAIRING_COMPLETE` and `PAIRING_SECURITY_CHANGED` and the read has worked on central side.

```
CONNECTED id=0,mac=EDFF171014B4
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
PAIRING_CONFIRM id=0,mac=EDFF171014B4
PAIRING_COMPLETE id=0,mac=EDFF171014B4,bonded=no
PAIRING_SECURITY_CHANGED id=0,mac=EDFF171014B4,level=2
```

# Pairing with Passkey

Now lets go for more secure pairing with security level 3 and using a passkey. From the above section with working iocap commbination we go for displaying the passkey on the peripheral and entering it on the central, which is a pretty common scenario.

**On the central**:

We add `passkey_entry` to the io capabilities of our central and then repeat the above command flow. When we try to read the characteristic, the peripheral forces pairing with security level 3 and we receive the `PAIRING_PASSKEY_ENTRY` event. So, we need to enter the passkey displayed on the peripheral along with the `PAIRING_PASSKEY_DISPLAY` event which is "210457" in our example.

Entering the passkey is done with the `AT+PAIRRESP` command.

```
ATS iocap=passkey_entry
OK

AT+CONNECT mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
AT+GATTQUERY id=0
OK
GATT id=0,status=OK,services=3,chars=7,descs=2
svc[0] handles=1-8 uuid=0x1801
  char[0] svc=0 handle=2 value=3 props=0x20 (ind) uuid=0x2A05
    desc[0] svc=0 char=0 handle=4 uuid=0x2902
  char[1] svc=0 handle=5 value=6 props=0x0A (rd|wrc) uuid=0x2B29
  char[2] svc=0 handle=7 value=8 props=0x02 (rd) uuid=0x2B2A
svc[1] handles=9-15 uuid=0x1800
  char[0] svc=1 handle=10 value=11 props=0x0A (rd|wrc) uuid=0x2A00
  char[1] svc=1 handle=12 value=13 props=0x02 (rd) uuid=0x2A01
  char[2] svc=1 handle=14 value=15 props=0x02 (rd) uuid=0x2A04
svc[2] handles=16-19 uuid=FACE1000-0815-4711-FEED-C0FFEEBABE00
  char[0] svc=2 handle=17 value=18 props=0x12 (rd|not) uuid=FACE1001-0815-4711-FEED-C0FFEEBABE00
    desc[0] svc=2 char=0 handle=19 uuid=0x2902
ENDGATT
AT+GATTREAD id=0,svc=2,char=0,fmt=asc
OK
PAIRING_PASSKEY_ENTRY id=0,mac=DCC44A3890F8
AT+PAIRRESP id=0,passkey=210457
OK
PAIRING_COMPLETE id=0,mac=DCC44A3890F8,bonded=no
PAIRING_SECURITY_CHANGED id=0,mac=DCC44A3890F8,level=4
GATTRD id=0,status=OK,data="Pairing has worked!"
```

**On the peripheral:**

We now add `passkey_display` to the io capabilites of the peripheral and set authentication for the characteristic (`perm=auth`) instead of encrytion.

```
ATS iocap=passkey_display
OK
AT+GATTSADD type=svc,uuid=FACE100008154711FEEDC0FFEEBABE00
OK,svc=0
AT+GATTSADD type=char,svc=0,uuid=FACE100108154711FEEDC0FFEEBABE00,len=20,props=rd|not,perm=auth
OK,svc=0,char=0
AT+GATTSREG
OK
AT+GATTSUPD svc=0,char=0,data="Pairing has worked!"
OK

CONNECTED id=0,mac=EDFF171014B4
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
PAIRING_PASSKEY_DISPLAY id=0,mac=EDFF171014B4,passkey=210457
PAIRING_COMPLETE id=0,mac=EDFF171014B4,bonded=no
PAIRING_SECURITY_CHANGED id=0,mac=EDFF171014B4,level=4
DISCONNECTED id=0,reason=0x13
CONNECTED id=0,mac=EDFF171014B4
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
PAIRING_CONFIRM id=0,mac=EDFF171014B4
```

# Using a Static Passkey

In case we want to use passkey pairing on a peripheral which does neither have a display or a keyboard, a common approach is to use a static passkey which could be a default one on all devices or specific ones labelled to a device before shipping. This passkey would then be used for the first pairing with the device and then changed manually to a new value during that connection by e.g., a smartphone app.

We have the config key `passkey` which can be used to set a fixed passkey.

```
ATS passkey=123456
OK
```

Once this is set, the static passkey is active.

**Note:** A static passkey cannot be changed on-the-fly again. This requires a (software `ATZ`) reset and also setting `ATS passkey=random` back to random passkeys requires a reset to become effective. This is a limitation of the underlying Zephyr BT stack.

# Querying the Pairing Status

You can query the pairing status of an active connection anytime with the `AT+PAIRED` command. The reponse includes the security level and whether the device is bonded.

```
AT+PAIRED id=0
OK,level=4,bonded=no
```

# Bonding

Bonding is the process of storing pairing keys and device information in persistent storage, allowing devices to reconnect securely without requiring pairing each time. When bonding is enabled (`ATS bondable=y`), the Bluetooth stack automatically stores the encryption keys and device identity after a successful pairing, creating a "bond" between the devices. `AT+BONDLIST` shows the list of bonded devices which initially is empty.

```
ATS bondable=y
OK
AT+BONDLIST
OK
BONDLIST count=0
```

Once bonded, devices can reconnect and automatically use the stored keys to establish an encrypted connection without going through the pairing process again. This provides both convenience and security, as the pairing credentials are remembered across power cycles and disconnections.

# First Connection Requires Passkey Entry

On the first connection after bonding has been enabled we still need to enter the passkey to establish pairing. Once the pairing process is done we can check the pairing status of the connection with `AT+PAIRED` and should see `bonded=yes`. `AT+BONDLIST` will then show the new connection in the bonded device database on both the central and the peripheral.

**On the central**:

```
AT+CONNECT mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
AT+GATTQUERY id=0
OK
GATT id=0,status=OK,services=3,chars=7,descs=2
svc[0] handles=1-8 uuid=0x1801
  char[0] svc=0 handle=2 value=3 props=0x20 (ind) uuid=0x2A05
    desc[0] svc=0 char=0 handle=4 uuid=0x2902
  char[1] svc=0 handle=5 value=6 props=0x0A (rd|wrc) uuid=0x2B29
  char[2] svc=0 handle=7 value=8 props=0x02 (rd) uuid=0x2B2A
svc[1] handles=9-15 uuid=0x1800
  char[0] svc=1 handle=10 value=11 props=0x0A (rd|wrc) uuid=0x2A00
  char[1] svc=1 handle=12 value=13 props=0x02 (rd) uuid=0x2A01
  char[2] svc=1 handle=14 value=15 props=0x02 (rd) uuid=0x2A04
svc[2] handles=16-19 uuid=FACE1000-0815-4711-FEED-C0FFEEBABE00
  char[0] svc=2 handle=17 value=18 props=0x12 (rd|not) uuid=FACE1001-0815-4711-FEED-C0FFEEBABE00
    desc[0] svc=2 char=0 handle=19 uuid=0x2902
ENDGATT
AT+GATTREAD id=0,svc=2,char=0,fmt=asc
OK
PAIRING_PASSKEY_ENTRY id=0,mac=DCC44A3890F8
AT+PAIRRESP id=0,passkey=208972
OK
PAIRING_COMPLETE id=0,mac=DCC44A3890F8,bonded=yes
PAIRING_SECURITY_CHANGED id=0,mac=DCC44A3890F8,level=4
GATTRD id=0,status=OK,data="Pairing has worked!"

AT+PAIRED id=0
OK,level=4,bonded=yes
AT+BONDLIST
OK
BONDLIST count=1
BOND mac=DCC44A3890F8,type=1
```

**On the peripheral:**

```
ATS bondable=y
OK
AT+BONDLIST
OK
BONDLIST count=0

AT+GATTSADD type=svc,uuid=FACE100008154711FEEDC0FFEEBABE00
OK,svc=0
AT+GATTSADD type=char,svc=0,uuid=FACE100108154711FEEDC0FFEEBABE00,len=20,props=rd|not,perm=auth
OK,svc=0,char=0
AT+GATTSREG
OK
AT+GATTSUPD svc=0,char=0,data="Pairing has worked!"
OK
CONNECTED id=0,mac=EDFF171014B4
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
PAIRING_PASSKEY_DISPLAY id=0,mac=EDFF171014B4,passkey=208972
PAIRING_COMPLETE id=0,mac=EDFF171014B4,bonded=yes
PAIRING_SECURITY_CHANGED id=0,mac=EDFF171014B4,level=4

AT+PAIRED id=0
OK,level=4,bonded=yes
AT+BONDLIST
OK
BONDLIST count=1
BOND mac=EDFF171014B4,type=1
```

# Subsequent Connections do not Require Passkey Entry

If we re-connect to the bonded device at a later time, we no longer get the `PAIRING_PASSKEY_ENTRY` event on the central and `PAIRING_PASSKEY_DISPLAY` for entering the passkey but get the `PAIRING_SECURITY_CHANGED` right away when reading the characteristic with authentication.

**On the central**:

```
AT+CONNECT mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
AT+GATTQUERY id=0
OK
GATT id=0,status=OK,services=3,chars=7,descs=2
svc[0] handles=1-8 uuid=0x1801
  char[0] svc=0 handle=2 value=3 props=0x20 (ind) uuid=0x2A05
    desc[0] svc=0 char=0 handle=4 uuid=0x2902
  char[1] svc=0 handle=5 value=6 props=0x0A (rd|wrc) uuid=0x2B29
  char[2] svc=0 handle=7 value=8 props=0x02 (rd) uuid=0x2B2A
svc[1] handles=9-15 uuid=0x1800
  char[0] svc=1 handle=10 value=11 props=0x0A (rd|wrc) uuid=0x2A00
  char[1] svc=1 handle=12 value=13 props=0x02 (rd) uuid=0x2A01
  char[2] svc=1 handle=14 value=15 props=0x02 (rd) uuid=0x2A04
svc[2] handles=16-19 uuid=FACE1000-0815-4711-FEED-C0FFEEBABE00
  char[0] svc=2 handle=17 value=18 props=0x12 (rd|not) uuid=FACE1001-0815-4711-FEED-C0FFEEBABE00
    desc[0] svc=2 char=0 handle=19 uuid=0x2902
ENDGATT
AT+GATTREAD id=0,svc=2,char=0,fmt=asc
OK
PAIRING_SECURITY_CHANGED id=0,mac=DCC44A3890F8,level=4
GATTRD id=0,status=OK,data="Pairing has worked!"
```

**On the peripheral:**

```
CONNECTED id=0,mac=EDFF171014B4
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
PAIRING_SECURITY_CHANGED id=0,mac=EDFF171014B4,level=4
```

# Testing Whether a Device has a Bond

With `AT+BONDTEST` we can query the bonded device database status for a given device with mac address.

```
AT+BONDTEST mac=DCC44A3890F8
BOND_EXISTS
```

# Removing a Device from the Bonded Device Database

We can remove a device from the bonded database with the `AT+BONDDEL` command with the device mac address as reference.

```
AT+BONDLIST
OK
BONDLIST count=1
BOND mac=DCC44A3890F8,type=1
AT+BONDDEL mac=DCC44A3890F8
OK
DISCONNECTED id=0,reason=0x16
```

**Note:** If we delete a device from the bonded device database while the device is connected, it gets immediately disconnected.

# Virtual Serial Port

Virtual Serial Port (VSP) mode provides a transparent bidirectional data bridge between the UART interface and BLE GATT characteristics. When VSP mode is active, data received on the UART is automatically forwarded to a connected BLE peer, and data received from the BLE peer is automatically forwarded to the UART, creating a seamless serial connection over Bluetooth Low Energy.

VSP can operate in two roles:

- **Peripheral VSP:** The device hosts a VSP service with TX and RX characteristics. When a client subscribes to the TX characteristic, UART data is sent as notifications/indications. Data written to the RX characteristic is forwarded to the UART.
- **Central VSP:** The device connects to a peer hosting the VSP service and bridges UART data to/from the peer's VSP characteristics.

VSP mode is configured via ATS settings (`vsp_mode`, `vsp_tx_props`, `vsp_rx_props`, `vsp_svc_uuid`, etc.) and can be enabled to start automatically on boot or connection.

# Set Up the Peripheral for VSP Mode

On the peripheral side we can set the UUID for VSP service and TX/RX characteristics. They default to the Ezurio/Laird VSP mode but can be changed to e.g. use Nordic NUS instead.

With the below commands we display the UUIDs for information and then enable the VSP mode and set the properties of the TX and RX characteristic. Then we compose an appropriate advert report including flags, our device name and the VSP service as List of Service UUIDs.

`ATZ` triggers a software reset.

```
ATS vsp_svc_uuid=?
569a1101b87f490c92cb11ba5ea5167c
ATS vsp_tx_uuid=?
569a2000b87f490c92cb11ba5ea5167c
ATS vsp_rx_uuid=?
569a2001b87f490c92cb11ba5ea5167c

ATS vsp_mode=y
OK
ATS vsp_tx_props=ind
OK
ATS vsp_rx_props=wrr
OK

AT+ADVADD ad=0x01,data=06
OK,idx=0
AT+ADVADD ad=0x09,data="ZAPHOD-P"
OK,idx=1
AT+ADVADD ad=0x07,data=569a1101b87f490c92cb11ba5ea5167c
OK,idx=2
AT+ADVSAVE
OK

ATS adv_autostart=ADV_IND|250
OK
ATZ
OK
```

# Checking the VSP GATT Table

Instead of establishing a real VSP connection we can connect to the peripheral regularly and query the GATT table to see the content.

```
AT+CONNECT mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
PHY_CHANGED id=0,tx_phy=2mphy,rx_phy=2mphy
AT+GATTQUERY id=0
OK
GATT id=0,status=OK,services=3,chars=8,descs=2
svc[0] handles=1-8 uuid=0x1801
  char[0] svc=0 handle=2 value=3 props=0x20 (ind) uuid=0x2A05
    desc[0] svc=0 char=0 handle=4 uuid=0x2902
  char[1] svc=0 handle=5 value=6 props=0x0A (rd|wrc) uuid=0x2B29
  char[2] svc=0 handle=7 value=8 props=0x02 (rd) uuid=0x2B2A
svc[1] handles=9-15 uuid=0x1800
  char[0] svc=1 handle=10 value=11 props=0x0A (rd|wrc) uuid=0x2A00
  char[1] svc=1 handle=12 value=13 props=0x02 (rd) uuid=0x2A01
  char[2] svc=1 handle=14 value=15 props=0x02 (rd) uuid=0x2A04
svc[2] handles=16-21 uuid=569A1101-B87F-490C-92CB-11BA5EA5167C
  char[0] svc=2 handle=17 value=18 props=0x20 (ind) uuid=569A2000-B87F-490C-92CB-11BA5EA5167C
    desc[0] svc=2 char=0 handle=19 uuid=0x2902
  char[1] svc=2 handle=20 value=21 props=0x04 (wrr) uuid=569A2001-B87F-490C-92CB-11BA5EA5167C
ENDGATT
AT+CONNECTX
OK
DISCONNECTED id=0,reason=0x16
```

We can see our VSP service as svc[2] with the TX characteristic (svc[2],char[0] can indicate) and RX characteristic (svc[2],char[1] can write with response).

# Establishing a VSP Mode Connection

The command `AT+VSPCON` does connect to a given device with MAC address and tries to establish a VSP connection. What's happening under the hood is:

- It does query the peer's GATT table and compare the exposed services and characteristics against its own `ATS vsp_svc_uuid`, `vsp_tx_uuid` and `vsp_rx_uuid` settings.
- It tries to subscibe notifications of the TX characteristic.
- If both succeeds both the central and peripheral show the `VSP_MODE_ACTIVE` event.
- AT command processing is stopped and a transparent link between the UART and the GATT characteristics is created.
- Whatever is sent into the central's UART RX gets transmitted to the peripheral's RX characteristic and the peripheral will forward this to its UART TX.
- Whatever is sent into the peripheral's UART RX gets updated into the peripheral's TX characteristic and notified to the central and the central with transmit this to its UART TX.

**On the central**:

```
AT+VSPCON mac=DCC44A3890F8
OK
CONNECTED id=0,mac=DCC44A3890F8
VSP_MODE_ACTIVE id=0
Hello from central to peripheral.

Hello from peripheral to central.
```

**On the peripheral:**

```
CONNECTED id=0,mac=EDFF171014B4
VSP_MODE_ACTIVE id=0
Hello from central to peripheral.

Hello from peripheral to central.
```

# VSP Mode Autoconnect

To simplify using ZAPHOD as a UART cable replacement for retro-fitting applications, it is possible to enable a VSP autoconnect mode by setting `ATS vsp_autoconnect` with a target MAC address and optional timeout. When this config key is set on the central, it will automatically scan for the MAC address and when found it tries to establish a VSP connection in the same way as `AT+VSPCON` does. It does this automatically after power up, reset or after a disconnect of an existing VSP connection, hence trying to keep a transparent VSP connection alive as best as possible.

**On the central**:

```
ATS vsp_autoconnect=DCC44A3890F8
OK
VSP_AUTOCONNECT_FOUND
CONNECTED id=0,mac=DCC44A3890F8
VSP_MODE_ACTIVE id=0
```

**On the peripheral:**

```
CONNECTED id=0,mac=EDFF171014B4
VSP_MODE_ACTIVE id=0
```

**Note:** With `ATS vsp_autoconnect` being active the commands `AT+CONNECT` and `AT+VSPCON` get rejected since they could conflict with an automatically established VSP connection.

# Disconnecting a VSP Mode Connection

Since AT command processing is disabled during the transparent VSP connection it is not possible to issue like `AT+CONNECTX` to disconnect. There exist two ways to drop an active VSP connection:

- Asserting a UART break condition on either devices will drop the VSP connection and activate AT command processing.
- You can configure a GPIO pin and and logic level which will drop the VSP connection and activate AT command provessing. The below configures pin 1.13 for low level and enables an internal pull-up resistor. This could be used with a push-button to GND as available on many wireless module development kits.

```
ATS vsp_discon=1.13|lo,pull=up
```

**Note:** If `ATS vsp_discon` is configured and the GPIO is at its active level, autoconnect is inhibited (disabled and scanning stops). When the GPIO returns to inactive level, autoconnect is automatically re-enabled if it was configured.

Okay, there is a third way to drop a VSP connection: Assert reset on either device.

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
