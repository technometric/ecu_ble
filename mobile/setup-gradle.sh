
    
  
#!/usr/bin/env bash
# ECUPRO Native: install Gradle Wrapper 8.9 without system Gradle.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
[[ -f settings.gradle.kts && -f app/build.gradle.kts ]] || { echo 'Letakkan script ini di root ECUPRO-Native.' >&2; exit 1; }
version=8.9
base=https://raw.githubusercontent.com/gradle/gradle/v8.9.0
jar_sha=498495120a03b9a6ab5d155f5de3c8f0d986a449153702fb80fc80e134484f17
dist_sha=d725d707bfabd4dfdc958c624003b3c80accc03f7037b5122c4b1d0ef15cecab
command -v sha256sum >/dev/null || { echo 'sha256sum tidak ditemukan.' >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
fetch() {
  if command -v curl >/dev/null; then
    curl --fail --location --retry 3 --silent --show-error "$1" -o "$2"
  elif command -v wget >/dev/null; then
    wget -q "$1" -O "$2"
  else
    echo 'Install curl atau wget terlebih dahulu.' >&2; return 1
  fi
}
echo "[ECUPRO] Menyiapkan Gradle Wrapper $version..."
fetch "$base/gradlew" "$tmp/gradlew"
fetch "$base/gradlew.bat" "$tmp/gradlew.bat"
fetch "$base/gradle/wrapper/gradle-wrapper.jar" "$tmp/gradle-wrapper.jar"
printf '%s  %s\n' "$jar_sha" "$tmp/gradle-wrapper.jar" | sha256sum -c -
cat > "$tmp/gradle-wrapper.properties" <<PROPS
distributionBase=GRADLE_USER_HOME
distributionPath=wrapper/dists
distributionUrl=https\://services.gradle.org/distributions/gradle-${version}-bin.zip
distributionSha256Sum=${dist_sha}
networkTimeout=60000
validateDistributionUrl=true
zipStoreBase=GRADLE_USER_HOME
zipStorePath=wrapper/dists
PROPS
mkdir -p gradle/wrapper
install -m 755 "$tmp/gradlew" ./gradlew
install -m 644 "$tmp/gradlew.bat" ./gradlew.bat
install -m 644 "$tmp/gradle-wrapper.jar" gradle/wrapper/gradle-wrapper.jar
install -m 644 "$tmp/gradle-wrapper.properties" gradle/wrapper/gradle-wrapper.properties
if [[ ! -f local.properties && -z ${ANDROID_HOME:-} && -z ${ANDROID_SDK_ROOT:-} ]]; then
  for sdk in "$HOME/Android/Sdk" "$HOME/Android/sdk"; do
    if [[ -d "$sdk/platforms" ]]; then
      printf 'sdk.dir=%s\n' "$sdk" > local.properties
      echo "[ECUPRO] Android SDK: $sdk"
      break
    fi
  done
fi
echo '[ECUPRO] Memeriksa Gradle dan Java...'
./gradlew --version
echo '[ECUPRO] Setup selesai. Jalankan: ./gradlew assembleDebug'

