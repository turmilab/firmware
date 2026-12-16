#pragma once

#include <string>

// Holds a WiFi SSID/password pair between the BLE write callbacks and the main
// loop. The staged password leaves this object exactly once, in take(); the
// SSID stays staged so a later password-only write still applies to the last
// SSID that was sent.
class CredentialStaging {
public:
    struct Credentials {
        std::string ssid;
        std::string password;
    };

    void stageSsid(const std::string& ssid);
    void stagePassword(const std::string& password);

    // True once a password write has completed since the last take().
    bool ready() const { return _ready; }

    // Clears ready() first, so a password staged concurrently by the BLE task
    // is either part of this result or leaves ready() set for the next call.
    Credentials take();

private:
    std::string _ssid;
    std::string _password;
    bool _ready = false;
};
