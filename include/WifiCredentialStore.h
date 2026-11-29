#pragma once

#include <string>

// Minimal seam over the "credentials" NVS namespace so the stage-1 PSK
// migration decision (WifiCredentialLogic::migrateIfNeeded) is host-testable
// without Arduino Preferences — see test/test_wifi_credential_logic for the
// fake in-memory implementation. ConnectivityManager.cpp implements this
// against Preferences for the real device.
class IWifiCredentialStore {
public:
    virtual ~IWifiCredentialStore() = default;

    virtual bool hasPassword() const = 0;
    virtual bool hasPsk() const = 0;
    virtual std::string getSsid() const = 0;
    virtual std::string getPassword() const = 0;

    virtual void putPsk(const std::string& pskHex) = 0;
    virtual void removePassword() = 0;
    virtual void commit() = 0;
};
