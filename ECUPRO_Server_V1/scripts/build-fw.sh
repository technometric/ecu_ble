#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
: "${FW_VERSION:?Set FW_VERSION}" "${MIN_APK_CODE:?Set MIN_APK_CODE}"
ENV_NAME="${PIO_ENV:-esp32c3_usb}"
pio run -e "$ENV_NAME"
node "$HERE/upload.js" firmware "${FW_FILE:-.pio/build/$ENV_NAME/firmware.bin}" "$FW_VERSION" "$MIN_APK_CODE" "${CHANGELOG:-}"
