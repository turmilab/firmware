#pragma once

#include <cstdint>
#include <string>

enum class CredentialKey : uint8_t {
    Ssid,
    Password, // plaintext value as received, kept only when it cannot or must not become a PSK
    Psk,
    PskSsid,  // SSID the stored PSK was derived for
    KeepSsid, // SSID whose password is deliberately kept as-is (SAE-only or non-PSK network)
};

// Minimal seam over the "credentials" NVS namespace so the PSK storage
// decisions (WifiCredentialLogic) are host-testable without Arduino
// Preferences - see test/test_wifi_credential_logic for the fake in-memory
// implementation. ConnectivityManager.cpp implements this against Preferences
// for the real device.
class IWifiCredentialStore {
public:
    virtual ~IWifiCredentialStore() = default;

    virtual bool has(CredentialKey key) const = 0;
    // Returns an empty string for an absent key.
    virtual std::string get(CredentialKey key) const = 0;
    // Returns true only if the value is durably stored.
    virtual bool put(CredentialKey key, const std::string& value) = 0;
    virtual void remove(CredentialKey key) = 0;
};
