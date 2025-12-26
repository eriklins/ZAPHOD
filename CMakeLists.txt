# ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices

# MIT License

# Copyright (c) 2025 Erik Lins

# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:

# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.

# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zaphod)

target_sources(app PRIVATE
	src/at_uart.c
	src/at_ble.c
	src/at_settings.c
	src/main.c
)

target_sources_ifdef(CONFIG_ZAPHOD_NFC_T2T app PRIVATE
	src/at_nfc.c
)

if(CONFIG_ZAPHOD_NFC_T2T)
  # Base directory for Nordic's nRF Connect SDK (NCS). This lets us
  # switch between different NCS versions (e.g. v3.1.1, v3.2.0) just by
  # changing the NRF_NCS_BASE environment variable, without touching
  # this CMake file.
  set(NRF_NCS_BASE $ENV{NRF_NCS_BASE})
  if(NOT NRF_NCS_BASE)
    # Default to NCS v3.1.1 to rule out possible regressions in newer
    # NCS versions. Override by exporting NRF_NCS_BASE if needed.
    set(NRF_NCS_BASE "/opt/nordic/ncs/v3.1.1")
  endif()

  set(NRF_NCS_NRFXLIB_DIR "${NRF_NCS_BASE}/nrfxlib")
  set(NRF_NCS_NRF_DIR "${NRF_NCS_BASE}/nrf")

  # Add include paths for Nordic's nrfxlib NFC and platform headers.
  zephyr_include_directories(
    ${NRF_NCS_NRFXLIB_DIR}/nfc/include
    ${NRF_NCS_NRF_DIR}/subsys/nfc/lib
  )

  # Small helper from nrfxlib that converts nrfx error codes to the
  # NFC library's error domain. The precompiled libnfc_t2t.a expects
  # this symbol, so we need to compile it into the application.
  target_sources(app PRIVATE
    ${NRF_NCS_NRFXLIB_DIR}/nfc/src/nfc_nrfx_error_to_nfc.c
  )

  # Bring in Nordic's NFC platform integration (platform.c + IRQ-based
  # callback scheduling) so that libnfc_t2t has its required glue layer.
  target_sources(app PRIVATE
    ${NRF_NCS_NRF_DIR}/subsys/nfc/lib/platform.c
    ${NRF_NCS_NRF_DIR}/subsys/nfc/lib/platform_internal_irq.c
  )

  # Link against the appropriate precompiled NFC T2T library for the
  # current CPU core.
  if(CONFIG_CPU_CORTEX_M33)
    zephyr_link_libraries(${NRF_NCS_NRFXLIB_DIR}/nfc/lib/cortex-m33/soft-float/libnfc_t2t.a)
  elseif(CONFIG_CPU_CORTEX_M4)
    zephyr_link_libraries(${NRF_NCS_NRFXLIB_DIR}/nfc/lib/cortex-m4/soft-float/libnfc_t2t.a)
  endif()
endif()
