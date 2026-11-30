#pragma once

#include "WifiCredentialStore.h"

#include <cstddef>
#include <cstdint>
#include <string>

// WiFi credential handling for stage 1 of the WiFi credential security plan:
// for networks that can authenticate with it, the firmware ends up persisting
// only the derived WPA2 PSK, not the plaintext passphrase. As an intended
// trade-off, every PSK derivation (fresh provisioning as well as migration)
// keeps the passphrase on flash until a connection with that PSK actually
// succeeds, so the only working secret is never erased early. The app
// (turmilab/app) may send a PSK it derived itself; this module also derives it
// from a passphrase, so that already provisioned devices migrate and
// passphrase writes keep working. See AGENTS.md for the storage contract and
// BLE_PROTOCOL.md for the wire contract.
//
// A WPA3-only (SAE-only) network needs the passphrase itself, so it is kept
// there. If a router is reconfigured to WPA3-only after a PSK was stored, the
// device has to be reprovisioned.
//
// Pure functions, no Arduino/ESP-IDF dependency beyond mbedtls -
// host-testable, see test/test_wifi_credential_logic.
namespace WifiCredentialLogic {

constexpr size_t kPskHexLength = 64;
constexpr size_t kPskBytes = 32;
constexpr size_t kMinPassphraseLength = 8;
constexpr uint32_t kPbkdf2Iterations = 4096;

enum class CredentialFormat : uint8_t {
    Invalid,       // longer than 64, or 64 characters that are not all hex
    Unconvertible, // shorter than a passphrase: open network or short WEP key
    RawPsk,        // exactly 64 hex characters, either case
    Passphrase,    // 8-63 characters
};

// Values mirror ESP-IDF's wifi_auth_mode_t (checked in ConnectivityManager.cpp).
enum class ApAuthMode : uint8_t {
    Open = 0,
    Wep = 1,
    WpaPsk = 2,
    Wpa2Psk = 3,
    WpaWpa2Psk = 4,
    Wpa2Enterprise = 5,
    Wpa3Psk = 6,
    Wpa2Wpa3Psk = 7,
};

// What a scan for one SSID found. Ordered by precedence: when several access
// points share the SSID, the highest value wins.
enum class ScanVerdict : uint8_t {
    NotFound,
    Unsupported, // keep the value as-is
    PskCapable,  // derive a PSK; the password stays until the PSK has connected
    SaeOnly,     // keep the passphrase
};

struct Credential {
    std::string ssid;
    std::string secret;   // handed to WiFi.begin() first: a PSK or the kept password
    std::string fallback; // empty once confirmed; the other secret to retry if secret fails
};

struct LoadedCredential {
    Credential credential;
    bool needsScan;
};

CredentialFormat classify(const std::string& value);

// True if the value could be turned into a PSK, so the network's auth mode
// has to be scanned before deciding what to store.
bool needsScan(const std::string& ssid, const std::string& value);

ScanVerdict addAccessPoint(ScanVerdict soFar, ApAuthMode authMode);

// Derives the WPA2 PSK as 64 lowercase hex characters:
// PBKDF2-HMAC-SHA1(passphrase, ssid, 4096 iterations, 32 bytes), per
// IEEE 802.11i Annex H. Returns false, leaving pskHex untouched, on an
// mbedtls failure.
bool derivePskHex(const std::string& passphrase, const std::string& ssid, std::string& pskHex);

// Lowercases a raw PSK, derives one from a passphrase, and returns false for
// anything else.
bool resolvePskHex(const std::string& value, const std::string& ssid, std::string& pskHex);

// Reads the stored credential, run on every boot. A stored password that could
// become a PSK but has none yet gets its network scanned again, so a router
// later reconfigured to a PSK-capable mode is picked up. A stored password is
// authoritative (it is newer than, or not yet replaced by, any PSK) unless a
// PSK derived from it is also stored, in which case the password is kept as
// Credential::fallback (not erased - see confirmConnected()) and the PSK is
// Credential::secret. A PSK that does not belong to the stored password is
// dropped.
LoadedCredential load(IWifiCredentialStore& store);

bool isRejected(const std::string& password, ScanVerdict verdict);

// True if a connection with this STA password field must run with PMF disabled
// so that SAE cannot be selected. The field is not NUL-terminated when full.
bool requiresPmfDisabled(const uint8_t* staPassword, size_t fieldSize);

// Persists a credential according to the scan verdict and returns what to
// connect with. Whenever a PSK is derived, on fresh provisioning as well as on
// migration, the password is intentionally kept as Credential::fallback, not
// erased - only confirmConnected() (after an actual successful PSK connection)
// erases it. This accepts plaintext on flash until then so that a PSK that
// turns out unusable never strands the device offline.
Credential persist(IWifiCredentialStore& store, const std::string& ssid,
                   const std::string& password, ScanVerdict verdict);

// Boot-time migration of a stored password once its scan has finished. If the
// SSID was not found the store is left untouched, to retry on a later boot.
Credential migrate(IWifiCredentialStore& store, ScanVerdict verdict);

// Call once a connection attempt with `connectedSecret` actually succeeds.
// Ends the intended plaintext window: erases the password only if
// `connectedSecret` is the PSK stored for `ssid` and that legacy password is
// still present. Returns true if it erased the password. Connecting instead
// with the kept fallback password (connectedSecret != the stored PSK) leaves
// the password in place and returns false, so migration is retried later.
bool confirmConnected(IWifiCredentialStore& store, const std::string& ssid,
                      const std::string& connectedSecret);

} // namespace WifiCredentialLogic
