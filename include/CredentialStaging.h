#pragma once

#include <mutex>
#include <string>

// Holds a WiFi SSID/password pair between the BLE write callbacks and the main
// loop. The staged password leaves this object exactly once, in take(); the
// SSID stays staged so a later password-only write still applies to the last
// SSID that was sent. The BLE task and the main loop run on different cores,
// so every member function takes the same lock.
class CredentialStaging {
public:
    struct Credentials {
        std::string ssid;
        std::string password;
    };

    void stageSsid(const std::string& ssid);
    void stagePassword(const std::string& password);

    // True once a password write has completed since the last take().
    bool ready() const;

    Credentials take();

    // Clears any staged SSID and password without returning them.
    void clear();

private:
    mutable std::mutex _mutex;
    std::string _ssid;
    std::string _password;
    bool _ready = false;
};
