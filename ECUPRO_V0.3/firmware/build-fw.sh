#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"
: "${BASE_VERSION:?Set BASE_VERSION, e.g. 0.9.3}"
FW_ENV="${FW_ENV:-esp32c3_ota_lab}"
FW_VERSION=$(sed -n 's/^#define ECUPRO_FW_VERSION "\([0-9.]*\)".*/\1/p' include/ecupro_version.h)
[[ "$FW_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
pio run -e "$FW_ENV"
node "$HERE/release-fw.js" delta ".pio/build/$FW_ENV/firmware.bin" "$FW_VERSION" "$BASE_VERSION" "${CHANGELOG:-Delta OTA test}"
