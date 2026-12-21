#include "CredentialStaging.h"

void CredentialStaging::stageSsid(const std::string& ssid) {
    std::lock_guard<std::mutex> lock(_mutex);
    _ssid = ssid;
}

void CredentialStaging::stagePassword(const std::string& password) {
    std::lock_guard<std::mutex> lock(_mutex);
    _password = password;
    _ready = true;
}

bool CredentialStaging::ready() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _ready;
}

CredentialStaging::Credentials CredentialStaging::take() {
    std::lock_guard<std::mutex> lock(_mutex);
    _ready = false;
    Credentials out;
    out.ssid = _ssid;
    out.password.swap(_password);
    return out;
}

void CredentialStaging::clear() {
    std::lock_guard<std::mutex> lock(_mutex);
    _ssid.clear();
    _password.clear();
    _ready = false;
}
