# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(at-cmd)

target_sources(app PRIVATE
	src/at_uart.c
	src/at_ble.c
	src/at_settings.c
	src/main.c
)
