#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"

case "${1:-debug}" in
  debug) build_args=(--debug --dart-define=ECU_DEBUG=true) ;;
  release) build_args=(--release --dart-define=ECU_DEBUG=false) ;;
  *) echo "Usage: $0 [debug|release]" >&2; exit 2 ;;
esac

cp lib/*.dart ecu_workshop/lib/
cd ecu_workshop
flutter pub get
flutter analyze --no-fatal-infos --no-fatal-warnings --no-pub
flutter test --no-pub
flutter build apk --no-pub "${build_args[@]}"
