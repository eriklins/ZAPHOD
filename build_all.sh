#!/bin/bash

# ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices

# Build script for ZAPHOD - builds for all supported boards and copies hex files
# Can be run from either the zephyrproject root or the ZAPHOD project folder
# Usage: ./build_all.sh [--pdf-only] (from project folder) or ./myprojects/ZAPHOD/build_all.sh [--pdf-only] (from zephyr root)
#   --pdf-only: Skip building hex files and only generate PDF from doc/Ref_Manual.md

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

set -e  # Exit on error

# Parse command line arguments
PDF_ONLY=false
if [ "$1" = "--pdf-only" ] || [ "$1" = "-p" ]; then
    PDF_ONLY=true
fi

# Get the directory where this script is located
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Extract version from version.h header file (relative to script directory)
VERSION_FILE="${SCRIPT_DIR}/src/version.h"
if [ ! -f "$VERSION_FILE" ]; then
    echo "Error: version.h not found at $VERSION_FILE"
    exit 1
fi

# Extract version string from version.h (strip carriage returns for Windows line endings)
VERSION=$(grep -E '^#define ZAPHOD_VERSION' "$VERSION_FILE" | sed -E 's/^#define ZAPHOD_VERSION "([^"]+)"/\1/' | tr -d '\r')

if [ -z "$VERSION" ]; then
    echo "Error: Could not extract version from $VERSION_FILE"
    exit 1
fi
SCRIPT_NAME="$(basename "${BASH_SOURCE[0]}")"

# Try to find zephyrproject root by looking for .west directory
# Start from script directory and go up
ZEPHYR_ROOT=""
CURRENT_DIR="$SCRIPT_DIR"

while [ "$CURRENT_DIR" != "/" ]; do
    if [ -d "$CURRENT_DIR/.west" ]; then
        ZEPHYR_ROOT="$CURRENT_DIR"
        break
    fi
    CURRENT_DIR="$(dirname "$CURRENT_DIR")"
done

if [ -z "$ZEPHYR_ROOT" ]; then
    echo "Error: Could not find zephyrproject root (looking for .west directory)"
    echo "Please ensure you're in a zephyrproject workspace."
    exit 1
fi

# Determine project directory relative to zephyr root
if [ "$SCRIPT_DIR" = "$ZEPHYR_ROOT" ]; then
    # Script is in zephyr root (shouldn't happen, but handle it)
    PROJECT_DIR="myprojects/ZAPHOD"
elif [ "$(basename "$SCRIPT_DIR")" = "ZAPHOD" ]; then
    # Script is in ZAPHOD project folder
    PROJECT_DIR="${SCRIPT_DIR#$ZEPHYR_ROOT/}"
else
    echo "Error: Script location unexpected: $SCRIPT_DIR"
    exit 1
fi

# Change to zephyr root for west commands
cd "$ZEPHYR_ROOT"

HEX_SOURCE="build/zephyr/zephyr.hex"
PROJECT_ROOT="$ZEPHYR_ROOT/$PROJECT_DIR"
RELEASES_DIR="${PROJECT_ROOT}/releases"
README_FILE="${PROJECT_ROOT}/README.md"
REF_MANUAL_FILE="${PROJECT_ROOT}/doc/Ref_Manual.md"
QSG_FILE="${PROJECT_ROOT}/doc/QSG.md"

# Create releases directory if it doesn't exist
mkdir -p "$RELEASES_DIR"

# Configure Nordic nrfxlib NFC module path for NFC-enabled builds.
# This is safe for all boards: on builds that do not enable NFC
# (CONFIG_ZAPHOD_NFC_T2T=n), nrfxlib NFC is not pulled into the app.
if [ -z "$NRF_NCS_BASE" ]; then
    NRF_NCS_BASE="/opt/nordic/ncs/v3.2.1"
fi
export NRF_NCS_BASE
export ZEPHYR_EXTRA_MODULES="$NRF_NCS_BASE/nrfxlib"
export ZEPHYR_NRFXLIB_CMAKE_DIR="$NRF_NCS_BASE/nrfxlib"

# Update README.md version if it exists
if [ -f "$README_FILE" ]; then
    if [[ "$OSTYPE" == "darwin"* ]]; then
        # macOS - use -E for extended regex
        sed -i '' -E "s/^Version: [0-9]+\.[0-9]+\.[0-9]+/Version: ${VERSION}/" "$README_FILE"
    else
        # Linux
        sed -i -E "s/^Version: [0-9]+\.[0-9]+\.[0-9]+/Version: ${VERSION}/" "$README_FILE"
    fi
    echo "Updated README.md version to ${VERSION}"
fi

# Update Ref_Manual.md version if it exists
if [ -f "$REF_MANUAL_FILE" ]; then
    if [[ "$OSTYPE" == "darwin"* ]]; then
        # macOS - use -E for extended regex
        sed -i '' -E "s/^Version: [0-9]+\.[0-9]+\.[0-9]+/Version: ${VERSION}/" "$REF_MANUAL_FILE"
    else
        # Linux
        sed -i -E "s/^Version: [0-9]+\.[0-9]+\.[0-9]+/Version: ${VERSION}/" "$REF_MANUAL_FILE"
    fi
    echo "Updated Ref_Manual.md version to ${VERSION}"
fi

# Update QSG.md version if it exists
if [ -f "$QSG_FILE" ]; then
    if [[ "$OSTYPE" == "darwin"* ]]; then
        # macOS - use -E for extended regex
        sed -i '' -E "s/^Version: [0-9]+\.[0-9]+\.[0-9]+/Version: ${VERSION}/" "$QSG_FILE"
    else
        # Linux
        sed -i -E "s/^Version: [0-9]+\.[0-9]+\.[0-9]+/Version: ${VERSION}/" "$QSG_FILE"
    fi
    echo "Updated QSG.md version to ${VERSION}"
    echo ""
fi

# Array of board names (as used in west build command)
BOARDS=(
    "bl54l15_dvk/nrf54l15/cpuapp"
    "bl54l15_dvk/nrf54l10/cpuapp"
    "bl54l15u_dvk/nrf54l15/cpuapp"
    "bl5340_dvk/nrf5340/cpuapp"
#    "bl652_dvk"
    "bl653_dvk"
    "bl654_dvk"
    "bl654_usb"
    "lyra_24_dvk_p20"
    "lyra_24_dvk_p10"
    "lyra_24_dvk_s10"
)

# Function to extract clean board name for filename
get_board_name() {
    local board=$1
    # For bl54l15_dvk variants, include SoC variant to differentiate hex files
    if [[ "$board" == "bl54l15_dvk/nrf54l15/cpuapp" ]]; then
        echo "bl54l15_dvk_nrf54l15"
    elif [[ "$board" == "bl54l15_dvk/nrf54l10/cpuapp" ]]; then
        echo "bl54l15_dvk_nrf54l10"
    elif [[ "$board" == "bl54l15u_dvk/nrf54l15/cpuapp" ]]; then
        echo "bl54l15u_dvk_nrf54l15"
    elif [[ "$board" == "lyra_24_dvk_p20" ]]; then
        echo "lyra_24_dvk_p20"
    elif [[ "$board" == "lyra_24_dvk_p10" ]]; then
        echo "lyra_24_dvk_p10"
    elif [[ "$board" == "lyra_24_dvk_s10" ]]; then
        echo "lyra_24_dvk_s10"
    elif [[ "$board" == *"/"* ]]; then
        # For other multi-part board names, use first part
        echo "${board%%/*}"
    else
        echo "$board"
    fi
}

# Verify project directory exists
if [ ! -d "$PROJECT_DIR" ]; then
    echo "Error: Project directory not found: $PROJECT_DIR"
    exit 1
fi

echo "Zephyr root: $ZEPHYR_ROOT"
echo "Project dir: $PROJECT_DIR"

if [ "$PDF_ONLY" = true ]; then
    echo "PDF-only mode: Skipping hex file builds"
    echo ""
else
    echo "Building ZAPHOD v${VERSION} for all boards..."
    echo ""
    
    # Build each board
    for board in "${BOARDS[@]}"; do
        board_name=$(get_board_name "$board")
        echo "Building for $board_name..."
        
        # Special handling for bl5340_dvk dual-core architecture
        if [ "$board" = "bl5340_dvk/nrf5340/cpuapp" ]; then
            # Build network core first (using nrf5340dk/nrf5340/cpunet with hci_ipc sample)
            echo "  Building network core (cpunet)..."
            HCI_IPC_DIR="myprojects/hci_ipc"
            CPUNET_CONFIG="${PROJECT_ROOT}/configs/nrf5340_cpunet_zaphod-bt_ll_sw_split.conf"
            
            if [ ! -d "$HCI_IPC_DIR" ]; then
                echo "Error: hci_ipc sample not found at $HCI_IPC_DIR"
                echo "Please ensure the hci_ipc sample is available in the workspace."
                continue
            fi
            
            if [ ! -f "$CPUNET_CONFIG" ]; then
                echo "Error: Network core config not found at $CPUNET_CONFIG"
                continue
            fi
            
            # Build network core (use absolute path for CONF_FILE)
            west build -p -b nrf5340dk/nrf5340/cpunet "$HCI_IPC_DIR" -- -DCONF_FILE="$CPUNET_CONFIG"
            
            # Copy network core hex file
            CPUNET_HEX="build/zephyr/zephyr.hex"
            if [ -f "$CPUNET_HEX" ]; then
                dest_file_cpunet="${RELEASES_DIR}/zaphod_v${VERSION}_${board_name}_cpunet.hex"
                cp "$CPUNET_HEX" "$dest_file_cpunet"
                echo "  -> Copied network core hex to $dest_file_cpunet"
            else
                echo "Warning: Network core hex file not found at $CPUNET_HEX"
            fi
            
            # Build application core
            echo "  Building application core (cpuapp)..."
            west build -p always -b "$board" "$PROJECT_DIR"
        else
            # Standard single-core build
            west build -p always -b "$board" "$PROJECT_DIR"
        fi
        
        # Check if hex file exists (for application core or single-core boards)
        if [ ! -f "$HEX_SOURCE" ]; then
            echo "Warning: Hex file not found at $HEX_SOURCE for $board_name"
            continue
        fi
        
        # Create destination filename in releases directory
        dest_file="${RELEASES_DIR}/zaphod_v${VERSION}_${board_name}.hex"
        
        # Copy hex file to releases directory
        cp "$HEX_SOURCE" "$dest_file"
        echo "  -> Copied to $dest_file"

        # For BL654 USB dongle: generate USB-DFU update package ZIP in releases/
        # (used by the onboard USB bootloader via nrfutil dfu usb-serial).
        if [ "$board_name" = "bl654_usb" ]; then
            DFU_ZIP="${RELEASES_DIR}/zaphod_v${VERSION}_${board_name}_dfu.zip"

            if command -v nrfutil >/dev/null 2>&1; then
                # Remove existing ZIP if it exists
                if [ -f "$DFU_ZIP" ]; then
                    rm "$DFU_ZIP"
                fi

                echo "  -> Creating DFU package: $DFU_ZIP"
                nrfutil nrf5sdk-tools pkg generate \
                    --hw-version 52 \
                    --sd-req=0x00 \
                    --application "$HEX_SOURCE" \
                    --application-version 1 \
                    "$DFU_ZIP"

                if [ -f "$DFU_ZIP" ]; then
                    echo "  -> DFU package created"
                else
                    echo "Warning: DFU package creation may have failed (file not found)"
                fi
            else
                echo "Note: Skipping DFU package creation for bl654_usb (nrfutil not found)"
            fi
        fi
        echo ""
    done
    
    echo "Build complete! Hex files are in $RELEASES_DIR/"
    ls -lh "${RELEASES_DIR}"/zaphod_v*.hex 2>/dev/null || echo "No hex files found."
    echo ""
fi

# Generate PDFs from doc/Ref_Manual.md and doc/QSG.md if pandoc is available
if command -v pandoc >/dev/null 2>&1 && command -v xelatex >/dev/null 2>&1; then
    LUA_FILTER="${PROJECT_ROOT}/doc/color-inline-code.lua"
    HEADER_FILE="${PROJECT_ROOT}/doc/pandoc-header.tex"
    QSG_MD_FILE="${PROJECT_ROOT}/doc/QSG.md"
    
    cd "$PROJECT_ROOT"
    
    # Generate Reference Manual PDF from doc/Ref_Manual.md
    if [ -f "$REF_MANUAL_FILE" ] && [ -f "$LUA_FILTER" ] && [ -f "$HEADER_FILE" ]; then
        echo "Generating PDF reference manual..."
        pandoc doc/Ref_Manual.md -o "${RELEASES_DIR}/ZAPHOD_Ref_Manual_v${VERSION}.pdf" \
            --pdf-engine=xelatex \
            --lua-filter=doc/color-inline-code.lua \
            -H doc/pandoc-header.tex \
            -V mainfont="Helvetica Neue" \
            -V monofont="Menlo" \
            -V geometry:top=0.8in \
            -V geometry:bottom=0.5in \
            -V geometry:left=0.6in \
            -V geometry:right=0.5in \
            -V parskip=full \
            -V linestretch=1.2
        
        if [ -f "${RELEASES_DIR}/ZAPHOD_Ref_Manual_v${VERSION}.pdf" ]; then
            echo "  -> Generated ZAPHOD_Ref_Manual_v${VERSION}.pdf"
        else
            echo "Warning: Reference manual PDF generation may have failed"
        fi
    else
        echo "Warning: Reference manual PDF generation skipped (missing required files)"
    fi
    
    # Generate Quick Start Guide PDF from doc/QSG.md
    if [ -f "$QSG_MD_FILE" ] && [ -f "$LUA_FILTER" ] && [ -f "$HEADER_FILE" ]; then
        echo "Generating PDF quick start guide..."
        pandoc doc/QSG.md -o "${RELEASES_DIR}/ZAPHOD_Quick_Start_Guide_v${VERSION}.pdf" \
            --pdf-engine=xelatex \
            --lua-filter=doc/color-inline-code.lua \
            -H doc/pandoc-header.tex \
            -V mainfont="Helvetica Neue" \
            -V monofont="Menlo" \
            -V geometry:top=0.8in \
            -V geometry:bottom=0.5in \
            -V geometry:left=0.6in \
            -V geometry:right=0.5in \
            -V parskip=full \
            -V linestretch=1.2
        
        if [ -f "${RELEASES_DIR}/ZAPHOD_Quick_Start_Guide_v${VERSION}.pdf" ]; then
            echo "  -> Generated ZAPHOD_Quick_Start_Guide_v${VERSION}.pdf"
        else
            echo "Warning: Quick start guide PDF generation may have failed"
        fi
    else
        echo "Warning: Quick start guide PDF generation skipped (missing required files)"
    fi
    
    # Generate README PDF from README.md
    if [ -f "$README_FILE" ] && [ -f "$LUA_FILTER" ] && [ -f "$HEADER_FILE" ]; then
        echo "Generating PDF README..."
        pandoc README.md -o "${RELEASES_DIR}/ZAPHOD_README_v${VERSION}.pdf" \
            --pdf-engine=xelatex \
            --lua-filter=doc/color-inline-code.lua \
            -H doc/pandoc-header.tex \
            -V mainfont="Helvetica Neue" \
            -V monofont="Menlo" \
            -V geometry:top=0.8in \
            -V geometry:bottom=0.5in \
            -V geometry:left=0.6in \
            -V geometry:right=0.5in \
            -V parskip=full \
            -V linestretch=1.2
        
        if [ -f "${RELEASES_DIR}/ZAPHOD_README_v${VERSION}.pdf" ]; then
            echo "  -> Generated ZAPHOD_README_v${VERSION}.pdf"
        else
            echo "Warning: README PDF generation may have failed"
        fi
    else
        echo "Warning: README PDF generation skipped (missing required files)"
    fi
    echo ""
else
    echo "Note: PDF generation skipped (pandoc or xelatex not available)"
fi

# Create ZIP file with PDFs and hex files (only if not in PDF-only mode)
if [ "$PDF_ONLY" = false ]; then
    if command -v zip >/dev/null 2>&1; then
        ZIP_NAME="${RELEASES_DIR}/ZAPHOD_v${VERSION}.zip"
        
        # Remove existing ZIP if it exists
        if [ -f "$ZIP_NAME" ]; then
            rm "$ZIP_NAME"
        fi
        
        # Collect files to add to ZIP
        FILES_TO_ZIP=()
        
        # Add PDFs if they exist
        if [ -f "${RELEASES_DIR}/ZAPHOD_Ref_Manual_v${VERSION}.pdf" ]; then
            FILES_TO_ZIP+=("releases/ZAPHOD_Ref_Manual_v${VERSION}.pdf")
        fi
        if [ -f "${RELEASES_DIR}/ZAPHOD_Quick_Start_Guide_v${VERSION}.pdf" ]; then
            FILES_TO_ZIP+=("releases/ZAPHOD_Quick_Start_Guide_v${VERSION}.pdf")
        fi
        if [ -f "${RELEASES_DIR}/ZAPHOD_README_v${VERSION}.pdf" ]; then
            FILES_TO_ZIP+=("releases/ZAPHOD_README_v${VERSION}.pdf")
        fi
        
        # Add all hex files
        for hex_file in "${RELEASES_DIR}"/zaphod_v*.hex; do
            if [ -f "$hex_file" ]; then
                hex_filename=$(basename "$hex_file")
                FILES_TO_ZIP+=("releases/$hex_filename")
            fi
        done
        
        # Create ZIP if we have files to add
        if [ ${#FILES_TO_ZIP[@]} -gt 0 ]; then
            echo "Creating ZIP file: $ZIP_NAME"
            cd "$PROJECT_ROOT"
            zip -q "$ZIP_NAME" "${FILES_TO_ZIP[@]}"
            if [ -f "$ZIP_NAME" ]; then
                echo "  -> Created $ZIP_NAME with ${#FILES_TO_ZIP[@]} file(s)"
                echo ""
            else
                echo "Warning: ZIP file creation may have failed"
            fi
        else
            echo "Note: No files to include in ZIP (no PDFs or hex files found)"
        fi
    else
        echo "Note: ZIP creation skipped (zip command not available)"
    fi
fi

