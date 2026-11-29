#include "ConnectivityManager.h"
#include "WifiCredentialLogic.h"
#include <WiFi.h>
#include <Preferences.h>

namespace {

constexpr const char* kCredentialsNamespace = "credentials";
constexpr const char* kSsidKey = "ssid";
constexpr const char* kPasswordKey = "password"; // legacy plaintext; migrated away, see WifiCredentialLogic::migrateIfNeeded
constexpr const char* kPskKey = "psk";

// Adapts Preferences to IWifiCredentialStore so the stage-1 migration
// decision (WifiCredentialLogic::migrateIfNeeded) runs against real NVS
// here and against a fake in-memory store in test/test_wifi_credential_logic.
class PreferencesWifiCredentialStore final : public IWifiCredentialStore {
public:
    explicit PreferencesWifiCredentialStore(Preferences& prefs) : _prefs(prefs) {}

    bool hasPassword() const override { return _prefs.isKey(kPasswordKey); }
    bool hasPsk() const override { return _prefs.isKey(kPskKey); }
    std::string getSsid() const override { return std::string(_prefs.getString(kSsidKey, "").c_str()); }
    std::string getPassword() const override { return std::string(_prefs.getString(kPasswordKey, "").c_str()); }

    void putPsk(const std::string& pskHex) override { _prefs.putString(kPskKey, pskHex.c_str()); }
    void removePassword() override { _prefs.remove(kPasswordKey); }
    // Preferences::putString()/remove() already call nvs_commit() after
    // every write (see Arduino-ESP32's Preferences.cpp), so there is
    // nothing left to flush here; this no-op keeps the migration contract
    // (derive, store, erase, commit) explicit at the call site.
    void commit() override {}

private:
    Preferences& _prefs;
};

} // namespace

void ConnectivityManager::begin(const char* ntpServer, const char* tzInfo) {
    _ntpServer = ntpServer;
    _tzInfo = tzInfo;

    _migrateCredentialsIfNeeded();
    _loadCredentials();

    if (_hasCredentials) {
        _startConnect();
    }
}

bool ConnectivityManager::tick(tm& outTime) {
    // Handle async scan lifecycle
    if (_scanActive && !_scanComplete) {
        int result = WiFi.scanComplete();
        if (result >= 0) {
            _scanComplete = true;
            _scanResultCount = result;
        } else if (result == WIFI_SCAN_FAILED) {
            _scanComplete = true;
            _scanResultCount = 0;
        }
        // While scanning, skip normal WiFi management
        if (_hasValidTime && _checkTimeValid()) {
            time_t now = time(nullptr);
            localtime_r(&now, &outTime);
            return true;
        }
        return false;
    }

    // If scan results were consumed, reconnect
    if (_scanActive && _scanComplete && _scanResultCount == -2) {
        _scanActive = false;
        _scanComplete = false;
        if (_hasCredentials) {
            _startConnect();
        }
    }

    // WiFi state machine
    switch (_state) {
    case ConnectivityState::DISCONNECTED:
        if (_connectRequested) {
            _connectRequested = false;
            WiFi.begin(_ssid.c_str(), _psk.c_str());
            _connectStartMs = millis();
            _state = ConnectivityState::CONNECTING;
        } else if (_hasCredentials && !_scanActive) {
            // Auto-reconnect with cooldown
            uint32_t now = millis();
            if (now - _lastConnectAttemptMs >= RECONNECT_COOLDOWN_MS) {
                _startConnect();
            }
        }
        break;

    case ConnectivityState::CONNECTING:
        if (_isWiFiConnected()) {
            _configureNtp();
            _state = ConnectivityState::CONNECTED_NO_TIME;
        } else if (millis() - _connectStartMs >= CONNECT_TIMEOUT_MS) {
            WiFi.disconnect();
            _state = ConnectivityState::DISCONNECTED;
            _lastConnectAttemptMs = millis();
        }
        break;

    case ConnectivityState::CONNECTED_NO_TIME:
        if (!_isWiFiConnected()) {
            _state = ConnectivityState::DISCONNECTED;
            _hasValidTime = false;
            break;
        }
        if (_checkTimeValid()) {
            _hasValidTime = true;
            _lastNtpSyncMs = millis();
            _state = ConnectivityState::CONNECTED_WITH_TIME;
        }
        break;

    case ConnectivityState::CONNECTED_WITH_TIME:
        if (!_isWiFiConnected()) {
            _state = ConnectivityState::DISCONNECTED;
            _hasValidTime = false;
            break;
        }
        // Hourly NTP re-sync
        if (millis() - _lastNtpSyncMs >= NTP_SYNC_INTERVAL_MS) {
            _configureNtp();
            _lastNtpSyncMs = millis();
        }
        break;
    }

    // Return current time if valid
    if (_hasValidTime) {
        time_t now = time(nullptr);
        localtime_r(&now, &outTime);
        return true;
    }
    return false;
}

void ConnectivityManager::applyCredentials(const String& ssid, const String& password) {
    // The value arriving over CONF_PASSWORD_UUID may be a raw 64-hex PSK
    // (app already derived it) or a plaintext passphrase (pre-stage-1 app),
    // so it is resolved to a PSK here before anything is persisted or
    // handed to WiFi.begin() (stage 1 of the WiFi credential security
    // plan: see AGENTS.md). An unresolvable value leaves prior credentials
    // untouched rather than overwriting them with something unusable.
    std::string pskHex;
    if (!WifiCredentialLogic::resolvePskHex(std::string(password.c_str()), std::string(ssid.c_str()), pskHex)) {
        Serial.println("ConnectivityManager: Rejected credentials write (invalid password format)");
        return;
    }

    _ssid = ssid;
    _psk = String(pskHex.c_str());
    _hasCredentials = true;

    _persistCredentials();

    // Start connection immediately
    WiFi.disconnect();
    _startConnect();
}

ConnectivityState ConnectivityManager::getState() const {
    return _state;
}

bool ConnectivityManager::hasValidTime() const {
    return _hasValidTime;
}

void ConnectivityManager::startAsyncScan() {
    if (_scanActive) return;

    _scanActive = true;
    _scanComplete = false;
    _scanResultCount = -1;

    // Disconnect WiFi for scanning
    WiFi.disconnect();
    if (_state != ConnectivityState::DISCONNECTED) {
        _state = ConnectivityState::DISCONNECTED;
    }

    delay(100);  // Brief settle time for WiFi state
    WiFi.scanNetworks(true);  // async = true
}

int ConnectivityManager::checkScanResults() {
    if (!_scanActive) return -2;
    if (!_scanComplete) return -1;

    int count = _scanResultCount;
    // Mark as consumed — next tick() will trigger reconnection
    _scanResultCount = -2;
    return count;
}

void ConnectivityManager::_startConnect() {
    _connectRequested = true;
    _lastConnectAttemptMs = millis();
}

bool ConnectivityManager::_isWiFiConnected() {
    return WiFi.status() == WL_CONNECTED;
}

void ConnectivityManager::_configureNtp() {
    if (_ntpServer && _tzInfo) {
        configTime(0, 0, _ntpServer);
        setenv("TZ", _tzInfo, 1);
        _ntpConfigured = true;
    }
}

bool ConnectivityManager::_checkTimeValid() {
    time_t now = time(nullptr);
    tm timeinfo;
    localtime_r(&now, &timeinfo);
    return timeinfo.tm_year > MIN_VALID_YEAR;
}

void ConnectivityManager::clearCredentials() {
    _ssid = "";
    _psk = "";
    _hasCredentials = false;

    Preferences prefs;
    prefs.begin(kCredentialsNamespace, false);
    prefs.remove(kSsidKey);
    prefs.remove(kPasswordKey);
    prefs.remove(kPskKey);
    prefs.end();

    WiFi.disconnect();
    _state = ConnectivityState::DISCONNECTED;
    _hasValidTime = false;
    _connectRequested = false;
    Serial.println("ConnectivityManager: WiFi credentials cleared");
}

void ConnectivityManager::_migrateCredentialsIfNeeded() {
    Preferences prefs;
    prefs.begin(kCredentialsNamespace, false);
    PreferencesWifiCredentialStore store(prefs);
    if (!WifiCredentialLogic::migrateIfNeeded(store)) {
        Serial.println("ConnectivityManager: Could not migrate legacy password to PSK (missing SSID?)");
    }
    prefs.end();
}

void ConnectivityManager::_loadCredentials() {
    Preferences prefs;
    prefs.begin(kCredentialsNamespace, true);  // read-only

    _ssid = prefs.getString(kSsidKey, "");
    _psk = prefs.getString(kPskKey, "");

    prefs.end();

    _hasCredentials = _ssid.length() > 0 && _psk.length() > 0;
}

void ConnectivityManager::_persistCredentials() {
    Preferences prefs;
    prefs.begin(kCredentialsNamespace, false);

    prefs.putString(kSsidKey, _ssid);
    prefs.putString(kPskKey, _psk);

    prefs.end();
}
