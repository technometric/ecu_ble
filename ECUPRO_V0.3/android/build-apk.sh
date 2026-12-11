#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"

# Konfigurasi APK
APK_VERSION="0.7.0"
APK_CODE="70"
APK_FILE="app/build/outputs/apk/debug/app-debug.apk"
GRADLE_TASK="assembleDebug"
CHANGELOG="Delta BLE OTA Integration and Version Fix"

echo "================================="
echo " ECUPRO BUILD & UPLOAD"
echo " Version : $APK_VERSION"
echo " Code    : $APK_CODE"
echo "================================="

# Build APK
./gradlew "$GRADLE_TASK"

# Upload jika build berhasil
node "$HERE/upload.js" apk \
    "$APK_FILE" \
    "$APK_VERSION" \
    "$APK_CODE" \
    "$CHANGELOG"

echo "================================="
echo " BUILD & UPLOAD SUCCESS"
echo "================================="
