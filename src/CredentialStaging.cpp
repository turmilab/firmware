#include "CredentialStaging.h"

#include <utility>

void CredentialStaging::stageSsid(const std::string& ssid) {
    _ssid = ssid;
}

void CredentialStaging::stagePassword(const std::string& password) {
    _password = password;
    _ready = true;
}

CredentialStaging::Credentials CredentialStaging::take() {
    Credentials out{std::move(_ssid), std::move(_password)};
    // A moved-from string may keep its buffer; overwrite before releasing.
    _ssid.assign(_ssid.size(), '\0');
    _password.assign(_password.size(), '\0');
    _ssid.clear();
    _password.clear();
    _ready = false;
    return out;
}
