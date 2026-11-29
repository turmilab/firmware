#pragma once

#include "WifiCredentialStore.h"

#include <cstddef>
#include <cstdint>
#include <string>

// WiFi credential handling for stage 1 of the WiFi credential security plan:
// the firmware persists only the derived WPA2 PSK, never the plaintext
// passphrase. The passphrase-to-PSK derivation already happens in the app
// (turmilab/app); this module also derives it on the device so that pre-
// stage-1 app versions, which still send the plaintext passphrase over
// CONF_PASSWORD_UUID, keep working. See AGENTS.md and BLE_PROTOCOL.md for
// the storage/wire contract.
//
// Pure functions, no Arduino/ESP-IDF dependency beyond mbedtls —
// host-testable, see test/test_wifi_credential_logic.
namespace WifiCredentialLogic {

constexpr size_t kPskHexLength = 64;
constexpr size_t kPskBytes = 32;
constexpr size_t kMinPassphraseLength = 8;
constexpr size_t kMaxPassphraseLength = 63;
constexpr uint32_t kPbkdf2Iterations = 4096;

enum class CredentialFormat : uint8_t {
    Invalid,
    RawPsk,     // exactly 64 lowercase hex characters
    Passphrase, // 8-63 characters: anything else of valid WPA2 length
};

// Classifies a raw value arriving over CONF_PASSWORD_UUID. A 64-character
// value is a raw PSK only if every character is a lowercase hex digit (WPA2
// passphrases are capped at 63 characters, so the two formats never
// overlap). Anything else of valid passphrase length (8-63 characters) is a
// passphrase, whatever its content; everything else is invalid.
CredentialFormat classify(const std::string& value);

// Derives the WPA2 PSK as 64 lowercase hex characters:
// PBKDF2-HMAC-SHA1(passphrase, ssid, 4096 iterations, 32 bytes), per
// IEEE 802.11i Annex H. Returns false, leaving pskHex untouched, on an
// mbedtls failure.
bool derivePskHex(const std::string& passphrase, const std::string& ssid, std::string& pskHex);

// Resolves whatever arrived over CONF_PASSWORD_UUID into the 64-hex PSK to
// persist and hand to WiFi.begin(): passes a raw PSK through unchanged,
// derives one from a passphrase, and rejects anything else (wrong length,
// or a 64-character value that is not all hex).
bool resolvePskHex(const std::string& value, const std::string& ssid, std::string& pskHex);

// Runs the stage-1 migration on boot: if a legacy plaintext password is
// stored and no PSK has been persisted yet, resolves it to a PSK (a value
// that already looks like a raw PSK is passed through unchanged), stores it
// under the new key, then erases the legacy password and commits. A device
// that has already migrated, or has no stored password, is left untouched.
// Returns false only if a password is stored but the PSK could not be
// resolved (empty SSID, or an mbedtls failure); the legacy password is then
// left in place so the device can still connect, and migration is retried
// on the next boot. Old plaintext may still linger in stale, not-yet-
// reused NVS flash pages after a successful migration until flash
// encryption (stage 3) is in place — see AGENTS.md.
bool migrateIfNeeded(IWifiCredentialStore& store);

} // namespace WifiCredentialLogic
