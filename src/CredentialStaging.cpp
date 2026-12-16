#include "CredentialStaging.h"

void CredentialStaging::stageSsid(const std::string& ssid) {
    _ssid = ssid;
}

void CredentialStaging::stagePassword(const std::string& password) {
    _password = password;
    _ready = true;
}

CredentialStaging::Credentials CredentialStaging::take() {
    _ready = false;
    Credentials out;
    out.ssid = _ssid;
    out.password.swap(_password);
    return out;
}
