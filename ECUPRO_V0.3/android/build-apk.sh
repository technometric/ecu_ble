#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"

# Konfigurasi APK
APK_VERSION="0.6.2"
APK_CODE="62"
APK_FILE="app/build/outputs/apk/debug/app-debug.apk"
GRADLE_TASK="assembleDebug"
CHANGELOG="Splash Screen, Logo and Update Badge"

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