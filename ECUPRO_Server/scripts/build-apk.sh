#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
: "${APK_VERSION:?Set APK_VERSION}" "${APK_CODE:?Set APK_CODE}" "${APK_FILE:?Set APK_FILE (path relative to Android project)}"
./gradlew "${GRADLE_TASK:-assembleRelease}"
node "$HERE/upload.js" apk "$APK_FILE" "$APK_VERSION" "$APK_CODE" "${CHANGELOG:-}"
