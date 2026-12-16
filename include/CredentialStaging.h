#pragma once

#include <string>

// Holds a WiFi SSID/password pair between the BLE write callbacks and the main
// loop. The secret leaves this object exactly once: take() hands it over and
// wipes both fields, so nothing keeps the last-sent credentials afterwards.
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

    // Returns the staged pair, clears it and resets ready().
    Credentials take();

    bool holdsSecret() const { return !_ssid.empty() || !_password.empty(); }

private:
    std::string _ssid;
    std::string _password;
    bool _ready = false;
};
