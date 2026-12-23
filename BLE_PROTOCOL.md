# BLE protocol

The firmware advertises service `4fafc201-1fb5-459e-8fcc-c5c9c331914b`. Clients
must discover towers by this service UUID; the BLE local name is user-settable
and must not be treated as a stable device identifier.

## Device name

| Characteristic | UUID | Properties | Format |
| --- | --- | --- | --- |
| Device name | `4fafff0d-1fb5-459e-8fcc-c5c9c331914b` | Read, Notify | UTF-8, normalized name |
| Device name control | `4fafff0e-1fb5-459e-8fcc-c5c9c331914b` | Read, Write, Notify | UTF-8 write; status on read/notify |

The name is stored in NVS (`device` / `name`) and defaults to `Turmi` when
missing or invalid. A name write must use the encrypted, bonded link. The
device trims leading and trailing spaces, accepts 1-20 Unicode code points,
Latin letters (including German umlauts), ASCII digits, spaces, and hyphens,
and rejects names whose UTF-8 encoding exceeds 29 bytes. The byte limit leaves
the two-byte AD header inside the 31-byte legacy BLE scan-response limit.

After a valid write, the device-name characteristic contains the normalized
name and the control characteristic reports `name-ok`. Invalid writes leave
the stored and readable name unchanged and report `name-fail:<reason>` where
`<reason>` is one of `empty`, `invalid_utf8`, `invalid_character`,
`too_many_characters`, `too_many_bytes`, or `storage`.

The service UUID stays in the primary advertisement and the complete local
name is in the scan response. If a tower is connected while it is renamed, the
GAP name and GATT value update immediately; the refreshed scan response is
advertised when the current client disconnects. When no client is connected,
advertising restarts immediately with the new name.

Existing characteristic UUIDs and behavior are unchanged.

## WiFi password

The password characteristic (`4fafff03-...`) is write-only (encrypted link required); it has no read
property, and the firmware empties its stored value and its staging copy once the credentials are
handed to the WiFi layer. The SSID characteristic (`4fafff02-...`) stays readable, so a read still
causes the pairing request, but it returns an empty value after a write. Firmware older than this
change allowed reading back the last-written password until restart; clients never need to.

The password characteristic also accepts a 64-hex-character value
(either case), treated as a raw WPA2 PSK instead of a plaintext passphrase (stage 1 of
the WiFi credential security plan). A plaintext passphrase (8-63 characters) and shorter
values (empty for an open network, short WEP keys) are accepted as before.

A raw PSK is only valid for a WPA2-PSK or WPA2/WPA3-transition network. The app sends the
plaintext passphrase whenever the network's auth mode is unknown or SAE-only (WPA3-only).
A raw 64-hex PSK is rejected for a network the firmware's scan determines is SAE-only,
since SAE requires the plaintext passphrase. The stored credential stays unchanged and the
device reconnects with it.

Known limitation: a rejected password write (longer than 64 characters, 64 characters
that are not valid hex, or a raw PSK for an SAE-only network) is not surfaced to the app
beyond the serial log. The app should validate the value's shape itself before writing it.

## Schedule

| Characteristic | UUID | Properties | Format |
| --- | --- | --- | --- |
| Schedule (`SCHEDULE_UUID`) | `4fafff0a-1fb5-459e-8fcc-c5c9c331914b` | Read, Write | 42-byte v2 read/write; 5-byte legacy write accepted |

Starting with firmware 2.11.0, `4fafff0a-...` uses the 42-byte v2 payload (no
new characteristic, no GATT table change):

| Bytes | Meaning |
| --- | --- |
| `0` | `enabled` (`0` = schedule off, `1` = schedule active) |
| `1..4` | Legacy mirror of Monday's window (`onHour`, `onMinute`, `offHour`, `offMinute`) |
| `5` | Format version (`2`) |
| `6` | `saverBrightness` (`0..255` on the brightness characteristic's scale; `0` = dark) |
| `7..41` | 7 weekday windows, Monday first (`7 × [active, onHour, onMinute, offHour, offMinute]`) |

Clients detect v2 support by reading `4fafff0a-...` and checking `length >= 42`
and `bytes[5] == 2`. Older clients writing 5 bytes (`[enabled, onH, onM, offH,
offM]`) set all 7 weekday windows to active with that window and keep the
existing `saverBrightness` unchanged. Writes with any other length, version
other than `2`, hour `> 23`, or minute `> 59` are rejected and leave the stored
schedule unchanged.

Weekday evaluation uses `tm_wday` in the configured Europe/Berlin local time.
An overnight window (`on > off`) belongs to its start day, including Sunday
into Monday. A day with `active == 0` stays in the off state all day (except
during a previous day's overnight carry-over). Outside the active window:

- `saverBrightness == 0`: all LEDs are off (same as older firmware).
- `saverBrightness > 0`: hours and minutes are displayed at
  `min(saverBrightness, daytimeBrightness)` with seconds and separators off;
  daytime brightness `0` (power off) wins. Hourly rainbow stays skipped outside
  the window, while an explicit app rainbow overrides at daytime brightness.

Persisted in NVS namespace `schedule` under legacy keys `en`, `onH`, `onM`,
`offH`, `offM` plus `days` (35-byte blob) and `saver` (uint8). On boot, a
missing or invalid `days` blob is migrated from the legacy window. Factory
reset erases the entire `schedule` namespace.

## WiFi reset and factory reset

| Characteristic | UUID | Properties | Format |
| --- | --- | --- | --- |
| Reset control (`CONF_WIFI_RESET_UUID`) | `4fafff0c-1fb5-459e-8fcc-c5c9c331914b` | Write, Notify | UTF-8 command write; status on notify |

Writes to `4fafff0c-...` require an encrypted, bonded BLE link. Two exact commands are
supported; unknown or malformed writes are ignored:

- `reset-wifi`: erases only WiFi credentials (`credentials` and `nvs.net80211`), clears
  any staged credentials, and disconnects WiFi. Notifies `reset-ok` (or
  `reset-fail:storage` on an NVS error). Device name, display settings, BLE bonds, and
  the active BLE connection stay intact.
- `factory-reset`: erases the `credentials`, `nvs.net80211`, `device`, `schedule`,
  `separator`, and `pair_keys` NVS namespaces, restores the live device name to `Turmi`
  (GAP, `deviceName` characteristic, and scan response), resets display schedule,
  separator, and brightness to defaults, and leaves `gatt_cache`/`version` untouched. On
  an NVS storage error, it notifies `factory-reset-fail:storage` without disconnecting.
  On success, it notifies `factory-reset-ok`, waits briefly for delivery, removes all
  stored Bluedroid BLE bonds, and disconnects the BLE client so advertising restarts
  with the default name `Turmi`.

## GATT service cache invalidation

The ESP32 Arduino framework in this project uses the Bluedroid BLE stack with
`CONFIG_BT_GATTS_SEND_SERVICE_CHANGE_AUTO=1`. The firmware stores its firmware
version in the separate NVS namespace `gatt_cache` under `version`. When that
marker changes, it invokes Bluedroid's automatic Service Changed path. Bluedroid
keeps the pending state per bonded peer, sends the `0x2A05` indication to a
connected peer, and sends it when a disconnected bonded peer next reconnects.
The existing Wi-Fi credential and device-name namespaces are not modified.

This follows the ESP-IDF GATT server API documentation for the Service Changed
indication:
<https://docs.espressif.com/projects/esp-idf/en/release-v5.1/esp32/api-reference/bluetooth/esp_gatts.html>
and the Bluedroid implementation of the automatic path:
<https://github.com/espressif/esp-idf/blob/release/v4.4/components/bt/host/bluedroid/stack/gatt/gatt_main.c#L1160-L1184>.
