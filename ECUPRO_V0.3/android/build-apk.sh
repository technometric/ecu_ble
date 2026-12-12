#!/usr/bin/env bash
# ECUPRO — debug / signed release / publish. Preserve existing signing identity.
set -euo pipefail
umask 077
HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"
fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }
CONF="$HOME/.ecupro-apk-signing/identity.conf"
PKG=com.ecupro.diag
usage() {
    cat <<'EOF'
ECUPRO APK builder
  bash build-apk.sh debug                         Build debug APK locally
  bash build-apk.sh release                       Build signed release locally
  bash build-apk.sh publish "Changelog terbaru"   Build, sign, upload draft
  bash build-apk.sh --init-signing OLD.apk [keystore [alias]]
  bash build-apk.sh --init-production             Create/pin a dedicated ECUPRO release key
  bash build-apk.sh --help
Signing identity: ~/.ecupro-apk-signing/identity.conf
Legacy --local is accepted as an alias of release (optional note is ignored).
EOF
}
mode="${1:---help}"
case "$mode" in
    -h|--help|help) usage; exit 0 ;;
    debug|release) [[ $# == 1 ]] || fail "Usage: bash build-apk.sh $mode" ;;
    publish) [[ $# -le 2 ]] || fail 'Usage: bash build-apk.sh publish [changelog]' ;;
    --local) [[ $# -le 2 ]] || fail 'Usage: bash build-apk.sh --local [changelog]'; mode=release ;;
    --init-production) [[ $# == 1 ]] || fail "Usage: bash build-apk.sh --init-production" ;;
    --init-signing) [[ $# -ge 2 && $# -le 4 ]] || fail 'Usage: bash build-apk.sh --init-signing OLD.apk [keystore [alias]]' ;;
    *) usage >&2; fail 'Choose debug, release, or publish explicitly.' ;;
esac
[[ -f gradlew ]] || fail 'Place this script in android/, beside gradlew.'
if [[ "$mode" == --init-production ]]; then
    command -v keytool >/dev/null || fail 'JDK keytool not found.'
    dir="$(dirname -- "$CONF")"
    mkdir -p -- "$dir"
    chmod 700 "$dir"
    key="$dir/ecupro-release.p12"
    alias=ecupro-release
    printf '%s\n' 'A new signing identity cannot update APKs signed by the old debug key.' \
      'Use this only for a planned signing migration. Back up tester data before uninstalling.'
    if [[ -z "${ECUPRO_KS_PASS:-}" ]]; then
        [[ -t 0 ]] || fail 'Run interactively or supply ECUPRO_KS_PASS through the environment.'
        read -r -s -p 'Production keystore password: ' ECUPRO_KS_PASS; printf '\n'
        if [[ ! -e "$key" ]]; then
            read -r -s -p 'Repeat password: ' confirm; printf '\n'
            [[ "$ECUPRO_KS_PASS" == "$confirm" ]] || fail 'Passwords do not match.'
            unset confirm
        fi
    fi
    [[ ${#ECUPRO_KS_PASS} -ge 6 ]] || fail 'Keystore password must have at least 6 characters (use a long unique password).'
    export ECUPRO_KS_PASS
    work="$(mktemp -d "$dir/.init.XXXXXX")"
    trap 'rm -rf -- "$work"' EXIT
    if [[ ! -e "$key" ]]; then
        keytool -genkeypair -keystore "$work/ecupro-release.p12" -storetype PKCS12 \
          -storepass:env ECUPRO_KS_PASS -alias "$alias" -keyalg RSA -keysize 3072 \
          -validity 10000 -dname 'CN=ECUPRO' || fail 'Key generation failed.'
        # Never replace an existing private key, even during repeated initialization.
        ln -- "$work/ecupro-release.p12" "$key" || fail 'Production key already exists; not overwritten.'
    fi
    keytool -exportcert -keystore "$key" -storetype PKCS12 \
      -storepass:env ECUPRO_KS_PASS -alias "$alias" -file "$work/cert.der" >/dev/null \
      || fail 'Cannot read production certificate. Existing identity unchanged.'
    cert="$(sha256sum -- "$work/cert.der" | awk '{print $1}')"
    [[ "$cert" =~ ^[a-f0-9]{64}$ ]] || fail 'Invalid fingerprint.'
    printf '%s\n' "$cert" "$key" "$alias" > "$work/identity.conf"
    if [[ -e "$CONF" ]]; then
        if cmp -s "$work/identity.conf" "$CONF"; then
            printf 'Production identity already pinned. No changes.\n'
            exit 0
        fi
        backup="$(mktemp "$dir/identity.conf.previous.XXXXXX")"
        cp -- "$CONF" "$backup" || fail 'Cannot back up old identity.'
        printf 'Previous identity backed up: %s\n' "$backup"
    fi
    mv -f -- "$work/identity.conf" "$CONF"
    printf 'Pinned production certificate: %s\nKeystore: %s\nAlias: %s\n' "$cert" "$key" "$alias"
    printf 'Next: bash build-apk.sh release (local test; no upload).\n'
    exit 0
fi
if [[ "$mode" == debug ]]; then
    printf '\n=== ECUPRO BUILD DEBUG (LOCAL ONLY) ===\n'
    bash ./gradlew :app:assembleDebug
    APK_FILE=app/build/outputs/apk/debug/app-debug.apk
    [[ -s "$APK_FILE" ]] || fail "Debug APK not found: $APK_FILE"
    sha256sum -- "$APK_FILE"
    printf 'PASS: %s\nLOCAL ONLY — no upload.\n' "$APK_FILE"
    exit 0
fi
if [[ "$mode" == publish ]]; then
    [[ -f upload.js ]] || fail 'upload.js not found in android/.'
    command -v node >/dev/null || fail 'Node.js not found.'
fi
# Pick all tools from one official Android Build Tools installation.
bt="${BUILD_TOOLS_DIR:-}"
valid_tools() { [[ -x "$1/aapt" && -x "$1/apksigner" && -x "$1/zipalign" ]]; }
if [[ -z "$bt" ]]; then
    sdk_local=''
    if [[ -f local.properties ]]; then
        sdk_local="$(sed -n 's/^[[:space:]]*sdk\.dir[[:space:]]*=[[:space:]]*//p' local.properties | head -n1 | tr -d '\r')"
        sdk_local="${sdk_local//\\ / }"
    fi
    for sdk in "$sdk_local" "${ANDROID_SDK_ROOT:-}" "${ANDROID_HOME:-}" "$HOME/Android/Sdk" "$HOME/Android/sdk" "$HOME/android-sdk"; do
        [[ -n "$sdk" && -d "$sdk/build-tools" ]] || continue
        while IFS= read -r candidate; do
            if valid_tools "$candidate"; then bt="$candidate"; break 2; fi
        done < <(find "$sdk/build-tools" -mindepth 1 -maxdepth 1 -type d | sort -Vr)
    done
fi
[[ -n "$bt" ]] && valid_tools "$bt" || fail 'Install Android SDK Build Tools 35+ or set BUILD_TOOLS_DIR.'
AAPT="$bt/aapt"; SIGNER="$bt/apksigner"; ZA="$bt/zipalign"
work="$(mktemp -d)"; trap 'rm -rf -- "$work"' EXIT
metadata() {
    local badging line
    badging="$("$AAPT" dump badging "$1")" || fail 'Cannot read APK metadata.'
    line="$(sed -n '/^package: /{p;q;}' <<< "$badging")"
    name="$(sed -n "s/^package: name='\([^']*\)'.*/\1/p" <<< "$line")"
    version="$(sed -n "s/.*versionName='\([^']*\)'.*/\1/p" <<< "$line")"
    code="$(sed -n "s/.*versionCode='\([0-9]*\)'.*/\1/p" <<< "$line")"
    [[ "$name" == "$PKG" ]] || fail "Unexpected package: $name"
    debuggable=0
    if grep -q '^application-debuggable' <<< "$badging"; then debuggable=1; fi
}
cert_from() {
    local result count
    "$SIGNER" verify --verbose --print-certs "$1" > "$work/verify.txt" || fail 'APK signature verification failed.'
    count="$(awk '/^Signer #[0-9]+ certificate SHA-256 digest:/ {n++} END{print n+0}' "$work/verify.txt")"
    [[ "$count" == 1 ]] || fail 'Expected exactly one signer.'
    result="$(awk -F': ' '/^Signer #1 certificate SHA-256 digest:/ {print tolower($2)}' "$work/verify.txt" | tr -d '[:space:]:')"
    [[ "$result" =~ ^[a-f0-9]{64}$ ]] || fail 'Cannot read signer SHA-256.'
    cert="$result"
}
if [[ "$mode" == --init-signing ]]; then
    [[ $# -ge 2 && $# -le 4 ]] || fail 'Usage: bash build-apk.sh --init-signing OLD.apk [keystore [alias]]'
    [[ ! -e "$CONF" ]] || fail "Signing identity already pinned: $CONF (not overwritten)."
    [[ -s "$2" ]] || fail 'Reference APK not found.'
    key="${3:-$HOME/.android/debug.keystore}"; alias="${4:-androiddebugkey}"
    [[ -f "$key" ]] || fail "Original keystore not found: $key. Do not generate a replacement."
    key="$(realpath -- "$key")"
    [[ "$key" != *$'\n'* && "$alias" != *$'\n'* && -n "$alias" ]] || fail 'Invalid key path/alias.'
    metadata "$2"; cert_from "$2"
    mkdir -p -- "$(dirname -- "$CONF")"
    (set -o noclobber; printf '%s\n' "$cert" "$key" "$alias" > "$CONF") || fail 'Cannot create signing identity.'
    printf 'Pinned certificate: %s\nKeystore: %s\nAlias: %s\n' "$cert" "$key" "$alias"
    printf 'Next: bash build-apk.sh release to test a signed release before upload.\n'
    exit 0
fi
[[ -f "$CONF" ]] || fail 'Initialize with --init-signing using a trusted previous ECUPRO APK.'
mapfile -t config < "$CONF"
[[ ${#config[@]} == 3 && "${config[0]}" =~ ^[a-f0-9]{64}$ ]] || fail 'Invalid signing identity file.'
expected="${config[0]}"; key="${config[1]}"; alias="${config[2]}"
[[ -f "$key" ]] || fail "Missing original signing keystore: $key"
NOTES=''
if [[ "$mode" == publish ]]; then
    NOTES="${2:-}"
    if [[ -z "${NOTES//[[:space:]]/}" ]]; then
        [[ -t 0 ]] || fail 'Supply current changelog.'
        read -r -p 'Changelog rilis baru: ' NOTES || fail 'Changelog required.'
    fi
    [[ -n "${NOTES//[[:space:]]/}" && ${#NOTES} -le 2000 ]] || fail 'Invalid changelog.'
fi
printf '\n[1/5] BUILD RELEASE\n'
bash ./gradlew :app:assembleRelease
release_dir=app/build/outputs/apk/release
inputs=()
for f in "$release_dir/app-release-unsigned.apk" "$release_dir/app-release.apk"; do
    if [[ -s "$f" ]]; then inputs+=("$f"); fi
done
[[ ${#inputs[@]} == 1 ]] || fail 'Expected one standard release APK. Inspect release outputs (clean stale output if needed).'
metadata "${inputs[0]}"
[[ "$debuggable" == 0 ]] || fail 'Release APK is debuggable.'
[[ "$version" =~ ^[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}$ && "$code" =~ ^[1-9][0-9]{0,9}$ ]] || fail 'Invalid release version metadata.'
build_version="$version"; build_code="$code"
printf '\n[2/5] ALIGN 16 KiB\n'
"$ZA" -P 16 -f 4 "${inputs[0]}" "$work/aligned.apk"
printf '\n[3/5] SIGN APK\n'
pass_args=()
# Passwords are prompted by apksigner unless explicitly supplied via environment.
if [[ -n "${ECUPRO_KS_PASS:-}" ]]; then pass_args+=(--ks-pass env:ECUPRO_KS_PASS); fi
if [[ -n "${ECUPRO_KEY_PASS:-}" ]]; then pass_args+=(--key-pass env:ECUPRO_KEY_PASS); fi
"$SIGNER" sign --ks "$key" --ks-key-alias "$alias" "${pass_args[@]}" --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false --out "$work/signed.apk" "$work/aligned.apk"
printf '\n[4/5] VERIFY SIGNATURE, CERTIFICATE, ALIGNMENT\n'
cert_from "$work/signed.apk"
cat "$work/verify.txt"
# apksigner verifies schemes relevant to the APK's supported SDK range.
# v1/v2/v3 are requested at signing; v2 is a required distribution gate.
grep -Eq '^Verified using v2 scheme.*: true[[:space:]]*$' "$work/verify.txt" || fail 'APK v2 signature missing.'
[[ "$cert" == "$expected" ]] || fail "Certificate mismatch! Expected $expected, got $cert. Upload blocked."
"$ZA" -c -P 16 4 "$work/signed.apk"
metadata "$work/signed.apk"
[[ "$debuggable" == 0 && "$version" == "$build_version" && "$code" == "$build_code" ]] || fail 'Signed APK metadata mismatch.'
sha="$(sha256sum -- "$work/signed.apk" | awk '{print $1}')"
outdir=app/build/outputs/apk/ecupro
mkdir -p "$outdir"
APK_FILE="$outdir/ECUPRO-${version}-${code}-${sha:0:16}.apk"
# Copy on the same filesystem and atomically expose only a completed file.
tmp_out="$(mktemp "$outdir/.signed.XXXXXX")"
trap 'rm -rf -- "$work"; rm -f -- "$tmp_out"' EXIT
cp -- "$work/signed.apk" "$tmp_out"
mv -f -- "$tmp_out" "$APK_FILE"
sha256sum -- "$APK_FILE"
printf 'PASS: %s\nVersion: %s (%s)\n' "$APK_FILE" "$version" "$code"
if [[ "$mode" == release ]]; then printf '[5/5] LOCAL ONLY — no upload.\n'; exit 0; fi
printf '\n[5/5] UPLOAD VERIFIED APK AS DRAFT\n'
node "$HERE/upload.js" apk "$APK_FILE" "$version" "$code" "$NOTES"
printf 'BUILD, SIGN & UPLOAD SUCCESS — publish manually after testing.\n'
