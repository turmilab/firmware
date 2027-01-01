# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

ESP32 firmware for a Turmi clock replica that displays time using NeoPixel LEDs in BCD format, configurable via Bluetooth Low Energy (BLE). Built with PlatformIO as an Arduino-as-ESP-IDF-component hybrid build (`framework = arduino, espidf`, IDF 4.4.7).

The companion Flutter app ([turmilab/app](https://github.com/turmilab/app)) connects to this firmware over BLE to provide WiFi credentials and control LED brightness.

## Build Commands

```bash
pio run                    # Build firmware (esp32dev is the default environment)
pio run --target upload    # Build and flash to device
pio device monitor         # Serial monitor (115200 baud)
```

The OTA app slots are sized by `partitions_ota.csv`. After an `esp32dev` build,
check the published image with `python3 scripts/check_flash_budget.py`.
The check measures `.pio/build/esp32dev/firmware.bin`, the artifact that must
fit the OTA slot, and derives the capacity from the `ota_0` app row. It warns
at 80% and fails at 98%; override either threshold with
`FLASH_BUDGET_WARNING_PERCENT` or `FLASH_BUDGET_FAIL_PERCENT` (or the matching
script arguments). CI and release run this check before release signing.

The hybrid build compiles ESP-IDF from source, so the project path must not contain whitespace
(PlatformIO refuses it) and the first build downloads about 409 MB of IDF sources.

No test infrastructure exists for the ESP32 target itself. There is one host-side (`native`)
PlatformIO test env for the pure-logic modules (`OtaImageVerifier`, `BleAuthFailurePolicy`,
`OtaUpdater`, `DeviceNameLogic`, `ResetLogic`, `ServiceChangeLogic`, `WifiCredentialLogic`, `WifiScanEncoding`, `CredentialStaging`) and for `TimeDisplayLogic`/`TimeDisplay` (`test/test_time_display`); its
pre-build configuration explicitly selects the source needed by each suite, so hardware-dependent
sources cannot silently enter the native build:

```bash
brew install mbedtls              # macOS
sudo apt install libmbedtls-dev   # Debian or Ubuntu
pio test -e native
```

Pull requests and manual `workflow_dispatch` runs execute native tests and an
`esp32dev` build in `.github/workflows/ci.yml` (skipping docs, `release.yml`, and
`dependabot.yml`). Tag releases run the native tests before signing or publishing.

## Architecture

The firmware is split into thirteen modules with a thin orchestrator:

### Modules

- **TimeDisplayLogic / TimeDisplay** (`include/TimeDisplayLogic.h`, `src/TimeDisplayLogic.cpp`, `include/TimeDisplay.h`, `src/TimeDisplay.cpp`) — `TimeDisplayLogic` is the Arduino-free, host-tested decision layer for BCD frames, per-weekday v2 schedule windows (42-byte v2 + 5-byte legacy write + NVS migration), saver mode (hours/minutes dimmed at `min(saver, daytime)`), separator phases, brightness decisions, blanking, and OTA progress frames. `TimeDisplay` is the thin LED-facing adapter; it receives `IMonotonicClock` and `IDisplaySettingsStore` implementations so timing and NVS stay outside the logic. ESP32 implementations are in `TimeDisplayPlatform.cpp`, preserving the `schedule` (`en`, `onH`, `onM`, `offH`, `offM`, plus `days` and `saver`) and `separator` namespaces. Rainbow animation remains on `TimeDisplay`. Public methods remain `update()`, `setBrightness()`, `playRainbow()`, `cancelRainbow()`, and `showOtaProgress()`, plus the existing configuration accessors.

- **ConnectivityManager** (`include/ConnectivityManager.h`, `src/ConnectivityManager.cpp`) — Owns WiFi connection lifecycle (non-blocking reconnect with 30s cooldown), NTP time sync (background SNTP polling), credential persistence (NVS), and async WiFi scanning. 8 public methods: `begin()`, `tick()`, `applyCredentials()`, `clearCredentials()`, `getState()`, `hasValidTime()`, `startAsyncScan()`, `checkScanResults()`.

- **BLEConfigInterface** (`include/BLEConfigInterface.h`, `src/BLEConfigInterface.cpp`) — Owns the entire BLE stack: server, service, 14 characteristics (confState, SSID, password, scanState, scanList, brightness, firmwareVersion, otaControl, rainbow, schedule, separatorConfig, wifiReset, deviceName, deviceNameControl), callback dispatch. BLE callbacks stage values in private fields; `tick()` dispatches to ConnectivityManager and TimeDisplay (cross-task safe). Non-blocking scan state machine with chunked 20-byte notifications. For OTA, it tears down BLE to free ~60-80KB heap for TLS, then drives `OtaUpdater` through real WiFi, flash, mbedTLS, display, and restart adapters. 3 public methods: `begin()`, `tick()`, `isClientConnected()`.

- **WifiCredentialLogic** (`include/WifiCredentialLogic.h`, `src/WifiCredentialLogic.cpp`) - Arduino-free decisions for what WiFi credential to persist and connect with, over the injected `IWifiCredentialStore`. Host-testable - see `test/test_wifi_credential_logic`.

- **CredentialStaging** (`include/CredentialStaging.h`, `src/CredentialStaging.cpp`) - Arduino-free holder for the SSID/password between BLE callbacks and `tick()`; `take()` hands the password over once and clears it; the SSID stays staged. The password characteristic is write-only and both characteristic values are emptied after each write. Host-testable - see `test/test_credential_staging`.

- **WifiScanEncoding** (`include/WifiScanEncoding.h`, `src/WifiScanEncoding.cpp`) - Pure function, no Arduino/ESP-IDF dependency: encodes WiFi scan results (SSID, RSSI, per-network auth mode) into the `scanList` payload; the wire format is documented in the header. Host-testable - see `test/test_wifi_scan_encoding`.

- **ILedStrip / NeoPixelAdapter** (`include/ILedStrip.h`, `include/NeoPixelAdapter.h`, `src/NeoPixelAdapter.cpp`) — Abstract LED strip interface (`setPixelColor`, `show`, `setBrightness`, `clear`) with Adafruit NeoPixel adapter. Enables testing without hardware.

- **OtaImageVerifier** (`include/OtaImageVerifier.h`, `src/OtaImageVerifier.cpp`) — Pure function, no Arduino/ESP-IDF dependency beyond mbedtls: verifies an RSA-2048 RSASSA-PKCS1-v1.5/SHA-256 signature over a firmware SHA-256 digest against an embedded public key (`include/OtaSigningKey.h`). Host-testable — see `test/test_ota_image_verifier`.

- **OtaUpdater** (`include/OtaUpdater.h`, `src/OtaUpdater.cpp`) — Host-testable fail-closed OTA transaction. Injects HTTP transport, update sink, SHA-256 hashing, signature verification, progress, and restart; resolves both URLs, fetches the fixed-size signature, writes and hashes the image in one pass, and calls `end()` only after verification. Host coverage for every terminal branch is in `test/test_ota_updater`.

- **BleAuthFailurePolicy** (`include/BleAuthFailurePolicy.h`, `src/BleAuthFailurePolicy.cpp`) — Pure function, no Arduino/ESP-IDF dependency: decides whether a failed `ESP_GAP_BLE_AUTH_CMPL_EVT` should remove the ESP32's bond and disconnect the peer (see the BLE bond self-heal key detail below). Host-testable — see `test/test_ble_auth_failure_policy`.

- **DeviceNameLogic** (`include/DeviceNameLogic.h`, `src/DeviceNameLogic.cpp`) — Pure function, no Arduino/ESP-IDF dependency: validates and normalizes a raw BLE device-name write (trim, 1-20 characters, allowed character set, UTF-8 byte limit). Host-testable — see `test/test_device_name`. The wire contract is owned by `BLE_PROTOCOL.md`.

- **ResetLogic** (`include/ResetLogic.h`, `src/ResetLogic.cpp`) — Pure logic, no Arduino/ESP-IDF dependency: parses `reset-wifi` and `factory-reset` writes to `CONF_WIFI_RESET_UUID` and orchestrates NVS clearing, status notification, bond removal, and disconnect over `IResetActions`. Host-testable — see `test/test_reset_logic`. The wire contract is owned by `BLE_PROTOCOL.md`.

- **ServiceChangeLogic** (`include/ServiceChangeLogic.h`, `src/ServiceChangeLogic.cpp`) - Pure function: decides when the stored firmware-version marker requires a GATT Service Changed indication and when to persist it. `BLEConfigInterface` runs Bluedroid's internal path on the BTU task; the build guards, IDF pin and rationale are in code comments, and the wire behavior is owned by `BLE_PROTOCOL.md`. Host-testable - see `test/test_service_change_logic`.

### Shared Types

- **ConnectivityState** (`include/ConnectivityState.h`) — Enum shared by ConnectivityManager and BLEConfigInterface: `DISCONNECTED`, `CONNECTING`, `CONNECTED_NO_TIME`, `CONNECTED_WITH_TIME`.

### Orchestrator

`src/ESP32_BLE_WIFI_SCAN_FEAT.cpp` — Thin setup/loop that constructs all modules and calls `tick()` on each. Handles midnight rainbow trigger. ~80 lines.

### Dependency Graph

```
BLEConfigInterface → OtaUpdater (real transport, flash, hash, verifier, display, and restart adapters)
BLEConfigInterface → OtaImageVerifier (production verifier adapter)
OtaUpdater → injected HTTP/update/hash/verifier/progress/restart interfaces
BLEConfigInterface → BleAuthFailurePolicy (bond-removal decision on auth failure)
BLEConfigInterface → DeviceNameLogic (device-name write validation)
BLEConfigInterface → ResetLogic (reset-wifi and factory-reset dispatch)
BLEConfigInterface → CredentialStaging (staged SSID/password between BLE callbacks and tick)
BLEConfigInterface → ConnectivityManager (credentials, scan, state)
BLEConfigInterface → TimeDisplay (brightness)
TimeDisplay → TimeDisplayLogic
TimeDisplay → ILedStrip
TimeDisplay → IMonotonicClock / IDisplaySettingsStore
TimeDisplayPlatform → Arduino / Preferences
ConnectivityManager → WifiCredentialLogic → IWifiCredentialStore
ConnectivityManager and TimeDisplay have no knowledge of BLE.
```

### Flow

`setup()` initializes the LED strip, then calls `begin()` on ConnectivityManager and BLEConfigInterface. `loop()` runs at ~10Hz: `connectivity.tick()` drives WiFi/NTP, `ble.tick()` drives BLE dispatch and scan delivery, `display.update()` renders the current time. All operations are non-blocking.

## Key Details

- 41 NeoPixel LEDs on GPIO 5, BCD layout with separators at indices 11 and 26
- BLE service UUID: `4fafc201-1fb5-459e-8fcc-c5c9c331914b` (the discovery key)
- Device naming: the local name is stored in NVS (`device` / `name`), defaults to
  `Turmi`, and is exposed through the name/control characteristics documented
  in `BLE_PROTOCOL.md`; clients must not treat the name as a stable identifier.
- BLE security: link encryption + bonding required ("Just Works" pairing, `ESP_LE_AUTH_REQ_SC_BOND`). The SSID, password, otaControl and wifiReset characteristics carry `ESP_GATT_PERM_*_ENCRYPTED` permissions, so a client must pair before provisioning or triggering OTA. See `SECURITY_REVIEW.md`.
- BLE bond self-heal: `SecurityCallbacks` in `src/BLEConfigInterface.cpp` logs every `ESP_GAP_BLE_AUTH_CMPL_EVT` (peer address + fail reason) and, per `BleAuthFailurePolicy`, removes the ESP32's bond and disconnects on auth failure so the next connect re-pairs. Bluedroid (IDF 4.4) already clears NVS keys on most SMP failures itself; this is an explicit, stack-version-independent layer plus diagnostics. It cannot heal an iOS-side stale key (ESP32 has no bond) - the user must forget the device in iOS Settings. Registering the callbacks must not add `setEncryptionLevel()` (would cause a second pairing dialog).
- BLE notifications: the seven NOTIFY characteristics (confState, scanList, brightness, otaControl, wifiReset, deviceName, deviceNameControl) carry explicit CCCD (0x2902) descriptors — Bluedroid does not auto-create one from the NOTIFY property bit, and iOS rejects subscription attempts without it. `notify()` only delivers to clients that subscribed via the CCCD. The CCCDs are deliberately unencrypted; the notified values are not secrets.
- OTA TLS: the firmware download verifies GitHub's certificate chain against pinned roots in `include/GitHubRootCerts.h` (Sectigo E46/R46 + ISRG X1/X2) via `setCACert()` — no `setInsecure()`. Fails closed if validation fails. Update the header if GitHub rotates roots.
- OTA image signing (defense-in-depth, independent of the TLS check above): `OtaUpdater` streams `firmware.bin` in a single HTTP GET, feeding each chunk to both `Update.write()` (flash) and a running SHA-256 hash - the same bytes are hashed and written, so there is no gap between "verified" and "flashed" content. `Update.end()` (which activates the image) is only called after the production adapter delegates to `OtaImageVerifier::verify()` against the public key embedded in `include/OtaSigningKey.h`; on failure `Update.abort()` leaves the previous firmware bootable. The signature itself is fetched separately from `<firmware-url>.sig` (small, not the flashed content, so no TOCTOU risk there). The transaction tests in `test/test_ota_updater` prove the fail-closed ordering and restart behavior; `test/test_ota_image_verifier` also checks that the embedded key parses as RSA-2048. Signing happens in `.github/workflows/release.yml` via `scripts/sign_firmware.py`, using the `OTA_SIGNING_PRIVATE_KEY` GitHub Actions secret (never committed). See `SECURITY_REVIEW.md` Finding 3.
- Releases are built and signed by `.github/workflows/release.yml` on `v*.*.*` tag push — do not publish `firmware.bin` manually; an unsigned binary won't be accepted by devices running this firmware or later.
- WiFi credentials stored in NVS via Preferences (namespace: "credentials"; `CredentialKey` in `include/WifiCredentialStore.h`). For WPA2-PSK (including WPA/WPA2 mixed) and WPA2/WPA3-transition networks a PSK is derived and used to connect. Deliberate trade-off, for fresh provisioning as well as migration: the plaintext password stays on flash alongside the PSK as a fallback until a connection with that PSK actually succeeds (`WifiCredentialLogic::confirmConnected()`, called from `ConnectivityManager`'s CONNECTING success path). This plaintext window is normally short, but lasts as long as no PSK connection succeeds - an unusable PSK must never strand the device offline with its only working credential erased. Until confirmed, `ConnectivityManager` tries the PSK first on every connect attempt and falls back to the password within the same attempt if it times out. The password is kept as received (no PSK ever derived) for WPA3-only (SAE needs the passphrase), open, WEP and other networks, and while the SSID has not been seen yet by the auth-mode scan. Every stored 8-63 character or 64-hex password without a PSK is scanned again on each boot, so a router later switched to a PSK-capable mode still migrates. Storage and cleanup rules live in `WifiCredentialLogic`. A raw PSK connects with PMF disabled so SAE cannot be selected (enforced for every connect, including the Arduino library's retries, by the `esp_wifi_connect` linker wrap in `src/ConnectivityManager.cpp`), therefore: a router later reconfigured to WPA3-only requires reprovisioning, and a WPA2 network that makes PMF mandatory cannot be joined with a PSK. `WiFi.persistent(false)` (set once in `ConnectivityManager::begin()`, before the first WiFi call of the boot) stops the ESP-IDF WiFi driver from keeping its own flash copy of the STA config - including the secret - in NVS namespace `nvs.net80211` (keys `sta.ssid`/`sta.pswd`/`sta.pmk`/etc., confirmed against the installed arduino-esp32 2.0.17 `libnet80211.a`); `ConnectivityManager::_eraseDriverPersistedConfig()` clears whatever that namespace already held from an earlier, pre-stage-1 boot, called on every valid credentials write, once a PSK connection is confirmed and on every `clearCredentials()`/reset-wifi. Old plaintext can still linger in stale, not-yet-reused NVS flash pages until flash encryption (a possible future stage) is in place.
- NTP server: `de.pool.ntp.org`, timezone: CET/CEST
- Partition scheme: `partitions_ota.csv` (dual OTA partitions — `ota_0` and `ota_1` at ~1.8MB each, enables over-the-air updates)
- Image size: `sdkconfig.defaults` is Arduino 2.0.17's own `tools/sdk/esp32/sdkconfig` with only these changes, so the hybrid build behaves like the prebuilt one except: Classic Bluetooth off (BLE-only controller), BLE client (GATTC) off, coredump off (no coredump partition), `esp_err_to_name` table off, TLS client-only with TLS 1.2 and no DTLS, Camellia, secp192/224, secp256k1 or Brainpool curves (P-256/384/521 and x25519 stay for GitHub), Arduino log level none, assert texts silent and compiler stack protector off (FreeRTOS stack-overflow check stays). The result is about 74.6% of `ota_0` (1,369,120 B at 2.10.0). Rejected: WPA3 off (needed for WPA3-only networks), NimBLE (would drop all stored bonds), LTO (fails to link), IPv6/SoftAP off (the Arduino WiFi library needs them). The arduino+espidf platform generates `CMakeLists.txt`, `src/CMakeLists.txt` and `sdkconfig.esp32dev` on build; they are ignored. When you change `sdkconfig.defaults`, delete `sdkconfig.esp32dev` and re-measure with `scripts/check_flash_budget.py`; do not raise the 80% warning without a reason.
- Dependencies: Adafruit NeoPixel v1.12.3, Update.h (included in ESP32 Arduino framework; OTA no longer uses the higher-level `HTTPUpdate` wrapper — see the OTA image signing bullet above)
- `#define DEBUG` enables serial debug output
- `FIRMWARE_VERSION` is defined at the top of `src/ESP32_BLE_WIFI_SCAN_FEAT.cpp` (single source of truth) - published releases on GitHub Releases
- Separator config persisted in NVS via Preferences (namespace: "separator", keys: "mode", "ival") — modes: 0=off, 1=on, 2=blink; intervalSeconds 1–60
- WiFi reset and factory reset: `CONF_WIFI_RESET_UUID` (`4fafff0c-...`, encrypted write + notify) accepts `"reset-wifi"` (erases `credentials` and `nvs.net80211`, disconnects WiFi, notifies `"reset-ok"` or `"reset-fail:storage"`, keeps BLE alive) and `"factory-reset"` (erases `credentials`, `nvs.net80211`, `device`, `schedule`, `separator`, and `pair_keys`, restores `"Turmi"` and display defaults, keeps `gatt_cache`/`version` untouched, notifies `"factory-reset-ok"` or `"factory-reset-fail:storage"`, then removes all Bluedroid BLE bonds and disconnects BLE so advertising restarts as `"Turmi"`). See `BLE_PROTOCOL.md`.

## Maintaining this file

Keep this file for knowledge useful to almost every future agent session in this project.
Do not repeat what the codebase already shows; point to the authoritative file or command instead.
Prefer rewriting or pruning existing entries over appending new ones.
When updating this file, preserve this bar for all agents and keep entries concise.
