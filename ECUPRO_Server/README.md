# ECUPRO Server 1.1 — Single port
Node.js >=22.9, no npm dependencies. Public download and admin share port 8080. No ADMIN_TOKEN.

## Install / upgrade
Stop V1. Back up its entire data/ directory (especially signing.pem and state.json). Extract this package, copy existing data/ into it (or set DATA_DIR to the existing absolute path). Do not regenerate signing.pem. Remove old ADMIN_PORT/ADMIN_TOKEN configuration. Set permissions `chmod 600 .env`. Run `npm start` from this directory. The supplied .env contains the requested initial admin credentials; change the password before internet exposure because the archive and chat contain it. Do not commit .env or data/.

Public: http://localhost:8080/ ; admin: http://localhost:8080/admin . Login with ADMIN_USERNAME and ADMIN_PASSWORD in .env. Sessions expire after seven days, logout or server restart. Cookies are HttpOnly, SameSite=Strict and Secure by default. For local HTTP testing only, set COOKIE_SECURE=0 if needed; restore 1 before exposing to HTTPS. Node listens on 127.0.0.1; Cloudflare Tunnel must run on the same host/network namespace. Public hostname service: http://localhost:8080. Set TRUST_CLOUDFLARE=1 only if access is exclusively via trusted Cloudflare tunnel and local clients are trusted; otherwise login rate limit is shared by all tunnel visitors. Limit is 10 failed attempts per 15 minutes per observed IP. Browser login and script upload use the same credentials. No extra token required. Never expose .env or data directory via another web server.

## Upload from development PC
Copy upload.js and scripts/ to a local private directory with .env containing ADMIN_USERNAME, ADMIN_PASSWORD and ADMIN_URL=https://your-public-hostname . Keep .env mode 600. From project directory:

```
./gradlew assembleRelease && node /path/upload.js apk app/build/outputs/apk/release/app-release.apk 0.6.1 61 "Initial release"
pio run -e esp32c3_usb && node /path/upload.js firmware .pio/build/esp32c3_usb/firmware.bin 0.8.0 61 "R08"
```
Existing scripts/build-apk.sh and scripts/build-fw.sh also work with the new login. Upload creates draft; publish manually from /admin after testing. APK must be signed with compatible signing key; metadata/version and full binary validity are not independently verified by server, only basic header checks. Firmware publication remains disabled by default because R08 contains shared activation secret. Do not enable ALLOW_PUBLIC_FW until migrated and tested. Upload uses HTTPS outside loopback; logout after transfer.

## Public update API
GET /manifest.json and /manifest.sig (raw DER ECDSA P-256/SHA256 signature), /download/apk and versioned artifact URLs from manifest. Public QR should point to root. Existing data/update_public.der is the APK verification key. Preserve it across upgrades. Manifest and signature fetched separately may mismatch if publication occurs between requests; client should retry verification with fresh pair, never accept invalid signature.

## Tests
`npm test` exercises single-port auth, upload draft, publish APK, download, signature, version monotonicity, firmware block and logout using synthetic files. Cloudflare, Android and physical OTA not tested. Session store and rate limit are in memory; single Node process only.
