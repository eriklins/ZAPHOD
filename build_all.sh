#!/bin/bash

# Build script for ZAPHOD - builds for all supported boards and copies hex files
# Can be run from either the zephyrproject root or the ZAPHOD project folder
# Usage: ./build_all.sh (from project folder) or ./myprojects/ZAPHOD/build_all.sh (from zephyr root)

set -e  # Exit on error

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
README_FILE="${PROJECT_ROOT}/README.md"

# Configure Nordic nrfxlib NFC module path for NFC-enabled builds.
# This is safe for all boards: on builds that do not enable NFC
# (CONFIG_ZAPHOD_NFC_T2T=n), nrfxlib NFC is not pulled into the app.
if [ -z "$NRF_NCS_BASE" ]; then
    NRF_NCS_BASE="/opt/nordic/ncs/v3.1.1"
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
    echo ""
fi

# Array of board names (as used in west build command)
BOARDS=(
    "bl54l15_dvk/nrf54l15/cpuapp"
    "bl652_dvk"
    "bl653_dvk"
    "bl654_dvk"
    "bl654_usb"
)

# Function to extract clean board name for filename
get_board_name() {
    local board=$1
    # For bl54l15_dvk/nrf54l15/cpuapp, use bl54l15_dvk
    # For others, use as-is
    if [[ "$board" == *"/"* ]]; then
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
echo "Building ZAPHOD v${VERSION} for all boards..."
echo ""

# Build each board
for board in "${BOARDS[@]}"; do
    board_name=$(get_board_name "$board")
    echo "Building for $board_name..."
    
    # Clean and build (we're already in zephyr root)
    west build -p always -b "$board" "$PROJECT_DIR"
    
    # Check if hex file exists
    if [ ! -f "$HEX_SOURCE" ]; then
        echo "Warning: Hex file not found at $HEX_SOURCE for $board_name"
        continue
    fi
    
    # Create destination filename in project root
    dest_file="${PROJECT_ROOT}/zaphod_v${VERSION}_${board_name}.hex"
    
    # Copy hex file to project root
    cp "$HEX_SOURCE" "$dest_file"
    echo "  -> Copied to $dest_file"
    echo ""
done

echo "Build complete! Hex files are in $PROJECT_ROOT/"
ls -lh "${PROJECT_ROOT}"/zaphod_v*.hex 2>/dev/null || echo "No hex files found."

