#!/bin/bash
# Builds the firmware on Linux/WSL. IDF_PATH may point to an ESP-IDF 6.1.1 checkout.
# The build directory is kept outside the working tree because /mnt/c is slow.
set -e
cd "$(dirname "$0")/.."
export IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf-v6.1.1}"
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0='*'
command -v idf.py >/dev/null || . "$IDF_PATH/export.sh" >/dev/null
build="${BUILD_DIR:-$HOME/esp/build/delta-visca-ip-gateway}"
idf.py -B "$build" "${@:-build}"
mkdir -p build/flash
cp "$build/bootloader/bootloader.bin" "$build/partition_table/partition-table.bin" \
   "$build/ota_data_initial.bin" "$build/delta-visca-ip-gateway.bin" build/flash/
