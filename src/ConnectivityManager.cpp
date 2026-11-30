#include "ConnectivityManager.h"
#include "WifiCredentialLogic.h"
#include <WiFi.h>
#include <Preferences.h>
#include <esp_wifi.h>

extern "C" esp_err_t __real_esp_wifi_connect();

// Replaces esp_wifi_connect() at link time (--wrap in platformio.ini) so SAE can
// never be selected for a raw PSK: the Arduino library's own connect retry
// re-applies the STA config with PMF enabled, bypassing this class.
extern "C" esp_err_t __wrap_esp_wifi_connect() {
    wifi_config_t config;
    esp_err_t result = esp_wifi_get_config(WIFI_IF_STA, &config);
    if (result == ESP_OK && WifiCredentialLogic::requiresPmfDisabled(
            config.sta.password, sizeof(config.sta.password))) {
        result = esp_wifi_disable_pmf_config(WIFI_IF_STA);
    }
    if (result != ESP_OK) {
        Serial.println("ConnectivityManager: Blocked connect, could not secure the STA config");
        return result;
    }
    return __real_esp_wifi_connect();
}

namespace {

constexpr const char* kCredentialsNamespace = "credentials";

constexpr bool mirrors(WifiCredentialLogic::ApAuthMode mode, wifi_auth_mode_t idfMode) {
    return static_cast<int>(mode) == static_cast<int>(idfMode);
}
using WifiCredentialLogic::ApAuthMode;
static_assert(mirrors(ApAuthMode::Open, WIFI_AUTH_OPEN) && mirrors(ApAuthMode::Wep, WIFI_AUTH_WEP)
    && mirrors(ApAuthMode::WpaPsk, WIFI_AUTH_WPA_PSK) && mirrors(ApAuthMode::Wpa2Psk, WIFI_AUTH_WPA2_PSK)
    && mirrors(ApAuthMode::WpaWpa2Psk, WIFI_AUTH_WPA_WPA2_PSK)
    && mirrors(ApAuthMode::Wpa2Enterprise, WIFI_AUTH_WPA2_ENTERPRISE)
    && mirrors(ApAuthMode::Wpa3Psk, WIFI_AUTH_WPA3_PSK)
    && mirrors(ApAuthMode::Wpa2Wpa3Psk, WIFI_AUTH_WPA2_WPA3_PSK), "ApAuthMode out of sync");

// Secret-free: used only to label which secret a connection succeeded with.
const char* connectMethodLabel(const std::string& secret) {
    switch (WifiCredentialLogic::classify(secret)) {
    case WifiCredentialLogic::CredentialFormat::RawPsk:     return "psk";
    case WifiCredentialLogic::CredentialFormat::Passphrase: return "password";
    default:                                                return "open";
    }
}

// Logs every disconnect's reason code so the outcome of a connect attempt is
// always observable on serial, even with no app or debugger attached.
void logWiFiDisconnect(WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        Serial.print("WiFi disconnected reason=");
        Serial.println(info.wifi_sta_disconnected.reason);
    }
}

const char* nvsKey(CredentialKey key) {
    switch (key) {
    case CredentialKey::Ssid:     return "ssid";
    case CredentialKey::Password: return "password";
    case CredentialKey::Psk:      return "psk";
    case CredentialKey::PskSsid:  return "psk_ssid";
    }
    return "";
}

// Adapts Preferences to IWifiCredentialStore so the storage decisions
// (WifiCredentialLogic) run against real NVS here and against a fake
// in-memory store in test/test_wifi_credential_logic. Preferences commits
// every put and remove.
class PreferencesWifiCredentialStore final : public IWifiCredentialStore {
public:
    PreferencesWifiCredentialStore() { _prefs.begin(kCredentialsNamespace, false); }
    ~PreferencesWifiCredentialStore() override { _prefs.end(); }

    bool has(CredentialKey key) const override { return _prefs.isKey(nvsKey(key)); }

    std::string get(CredentialKey key) const override {
        if (!has(key)) return std::string();
        return std::string(_prefs.getString(nvsKey(key), "").c_str());
    }

    bool put(CredentialKey key, const std::string& value) override {
        return _prefs.putString(nvsKey(key), value.c_str()) == value.size()
            && has(key) && get(key) == value;
    }

    void remove(CredentialKey key) override {
        if (has(key)) _prefs.remove(nvsKey(key));
    }

private:
    mutable Preferences _prefs;
};

} // namespace

void ConnectivityManager::begin(const char* ntpServer, const char* tzInfo) {
    // Stop the ESP-IDF WiFi driver from keeping its own flash copy of the STA
    // config - including the secret passed to WiFi.begin() - in NVS namespace
    // "nvs.net80211" (confirmed against the installed arduino-esp32 2.0.17
    // libnet80211.a: keys sta.ssid, sta.pswd, sta.pmk, etc.). Must be set
    // before the first WiFi call of this boot: WiFiGenericClass::_persistent
    // only takes effect in wifiLowLevelInit(), which runs once per boot.
    WiFi.persistent(false);
    WiFi.onEvent(logWiFiDisconnect);

    _ntpServer = ntpServer;
    _tzInfo = tzInfo;

    _loadCredentials();

    if (_pendingSource == PendingSource::NONE) {
        _startConnect();
    }
}

bool ConnectivityManager::tick(tm& outTime) {
    _advanceScan();

    // Scanning suspends normal WiFi management
    if (_bleScan == BleScan::IDLE && !_credentialScanRunning) {
        _advanceConnection();
    }

    // Return current time if valid
    if (_hasValidTime) {
        time_t now = time(nullptr);
        localtime_r(&now, &outTime);
        return true;
    }
    return false;
}

void ConnectivityManager::_advanceScan() {
    if (_credentialScanRunning) {
        const int result = WiFi.scanComplete();
        if (result != WIFI_SCAN_RUNNING) {
            _finishCredentialScan(result);
        }
        return;
    }

    switch (_bleScan) {
    case BleScan::IDLE:
        if (_pendingSource != PendingSource::NONE) {
            _disconnect();
            delay(100);  // Brief settle time for WiFi state
            _credentialScanSsid = _pending.ssid.c_str();
            WiFi.scanNetworks(true, true, false, 300, 0, _credentialScanSsid.c_str());
            _credentialScanRunning = true;
        }
        break;

    case BleScan::REQUESTED:
        _disconnect();
        delay(100);  // Brief settle time for WiFi state
        WiFi.scanNetworks(true);  // async = true
        _bleScan = BleScan::RUNNING;
        break;

    case BleScan::RUNNING: {
        const int result = WiFi.scanComplete();
        if (result != WIFI_SCAN_RUNNING) {
            _bleScanResultCount = result >= 0 ? result : 0;
            _bleScan = BleScan::DONE;
        }
        break;
    }

    case BleScan::DONE:
        break;
    }
}

void ConnectivityManager::_finishCredentialScan(int networkCount) {
    _credentialScanRunning = false;

    if (_pendingSource == PendingSource::NONE || _credentialScanSsid != _pending.ssid.c_str()) {
        WiFi.scanDelete();
        return;
    }

    WifiCredentialLogic::ScanVerdict verdict = WifiCredentialLogic::ScanVerdict::NotFound;
    for (int i = 0; i < networkCount; i++) {
        if (WiFi.SSID(i) == _credentialScanSsid) {
            verdict = WifiCredentialLogic::addAccessPoint(
                verdict, static_cast<WifiCredentialLogic::ApAuthMode>(WiFi.encryptionType(i)));
        }
    }
    WiFi.scanDelete();

    if (WifiCredentialLogic::isRejected(_pending.secret, verdict)) {
        Serial.println("ConnectivityManager: Rejected raw PSK for a WPA3-only network");
    }

    {
        PreferencesWifiCredentialStore store;
        if (_pendingSource == PendingSource::STORED) {
            _credential = WifiCredentialLogic::migrate(store, verdict);
            if (!_credential.fallback.empty()) {
                Serial.println("ConnectivityManager: Migrated stored password to PSK");
            }
        } else {
            _credential = WifiCredentialLogic::persist(store, _pending.ssid, _pending.secret, verdict);
        }
    }
    _pendingSource = PendingSource::NONE;
    _pending = {};
    _startConnect();
}

void ConnectivityManager::_advanceConnection() {
    switch (_state) {
    case ConnectivityState::DISCONNECTED:
        if (_connectRequested) {
            _connectRequested = false;
            _usingFallback = false; // prefer an unconfirmed PSK again on every fresh attempt
            _connect();
            _connectStartMs = millis();
            _state = ConnectivityState::CONNECTING;
        } else if (!_credential.ssid.empty()) {
            // Auto-reconnect with cooldown
            uint32_t now = millis();
            if (now - _lastConnectAttemptMs >= RECONNECT_COOLDOWN_MS) {
                _startConnect();
            }
        }
        break;

    case ConnectivityState::CONNECTING:
        if (_isWiFiConnected()) {
            {
                const std::string& connectedSecret = (_usingFallback && !_credential.fallback.empty())
                    ? _credential.fallback : _credential.secret;
                wifi_ap_record_t apInfo;
                const int authMode = esp_wifi_sta_get_ap_info(&apInfo) == ESP_OK
                    ? static_cast<int>(apInfo.authmode) : -1;
                Serial.printf("WiFi connected via %s, auth=%d, ip=%s\n",
                              connectMethodLabel(connectedSecret), authMode,
                              WiFi.localIP().toString().c_str());
            }
            // The password is intentionally kept after every PSK derivation
            // (provisioning or migration) until this success path confirms
            // that the PSK itself connected.
            if (!_credential.fallback.empty()) {
                const std::string& connectedSecret =
                    _usingFallback ? _credential.fallback : _credential.secret;
                PreferencesWifiCredentialStore store;
                if (WifiCredentialLogic::confirmConnected(store, _credential.ssid, connectedSecret)) {
                    _credential.fallback.clear();
                    _eraseDriverPersistedConfig();
                    Serial.println("ConnectivityManager: PSK connection confirmed, legacy password erased");
                }
                // else: connected with the kept fallback password instead;
                // leave both stored and retry the PSK on the next attempt.
            }
            _configureNtp();
            _state = ConnectivityState::CONNECTED_NO_TIME;
        } else if (millis() - _connectStartMs >= CONNECT_TIMEOUT_MS) {
            WiFi.disconnect();
            if (!_usingFallback && !_credential.fallback.empty()) {
                // Retry immediately with the other stored secret, within
                // this same attempt, instead of waiting out another cooldown.
                _usingFallback = true;
                delay(100);  // Brief settle time for WiFi state, as elsewhere in this file
                _connect();
                _connectStartMs = millis();
            } else {
                _state = ConnectivityState::DISCONNECTED;
                _lastConnectAttemptMs = millis();
            }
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
}

void ConnectivityManager::applyCredentials(const String& ssid, const String& password) {
    const std::string newSsid(ssid.c_str());
    const std::string newPassword(password.c_str());

    if (WifiCredentialLogic::classify(newPassword) == WifiCredentialLogic::CredentialFormat::Invalid) {
        Serial.println("ConnectivityManager: Rejected credentials write (invalid password format)");
        return;
    }

    _eraseDriverPersistedConfig();
    _disconnect();
    _hasValidTime = false;

    if (WifiCredentialLogic::needsScan(newSsid, newPassword)) {
        _credential = {};
        _pending = {newSsid, newPassword};
        _pendingSource = PendingSource::PROVISIONED;
        return;
    }

    _pending = {};
    _pendingSource = PendingSource::NONE;
    {
        PreferencesWifiCredentialStore store;
        _credential = WifiCredentialLogic::persist(
            store, newSsid, newPassword, WifiCredentialLogic::ScanVerdict::NotFound);
    }
    _startConnect();
}

ConnectivityState ConnectivityManager::getState() const {
    return _state;
}

bool ConnectivityManager::hasValidTime() const {
    return _hasValidTime;
}

void ConnectivityManager::startAsyncScan() {
    if (_bleScan == BleScan::IDLE) {
        _bleScan = BleScan::REQUESTED;
    }
}

int ConnectivityManager::checkScanResults() {
    if (_bleScan == BleScan::IDLE) return -2;
    if (_bleScan != BleScan::DONE) return -1;

    _bleScan = BleScan::IDLE;
    _startConnect();
    return _bleScanResultCount;
}

void ConnectivityManager::_disconnect() {
    WiFi.disconnect();
    _state = ConnectivityState::DISCONNECTED;
    _connectRequested = false;
}

void ConnectivityManager::_connect() {
    const std::string& secret = (_usingFallback && !_credential.fallback.empty())
        ? _credential.fallback : _credential.secret;
    WiFi.begin(_credential.ssid.c_str(), secret.c_str());
}

void ConnectivityManager::_startConnect() {
    if (_credential.ssid.empty()) return;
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
    _credential = {};
    _pending = {};
    _pendingSource = PendingSource::NONE;

    Preferences prefs;
    prefs.begin(kCredentialsNamespace, false);
    prefs.clear();
    prefs.end();
    _eraseDriverPersistedConfig();

    _disconnect();
    _hasValidTime = false;
    Serial.println("ConnectivityManager: WiFi credentials cleared");
}

void ConnectivityManager::_eraseDriverPersistedConfig() {
    // Clears whatever the ESP-IDF WiFi driver already wrote to its own
    // "nvs.net80211" NVS namespace on an earlier, pre-stage-1 boot (see the
    // comment in begin()), without touching this project's "credentials" or
    // any other namespace. WiFi.persistent(false) stops further writes
    // there; nvs_erase_all on an already-empty namespace is a harmless no-op,
    // so this can be called unconditionally whenever a credentials write,
    // migration or reset might have just made it stale.
    Preferences driverPrefs;
    if (driverPrefs.begin("nvs.net80211", false)) {
        driverPrefs.clear();
        driverPrefs.end();
    }
}

void ConnectivityManager::_loadCredentials() {
    PreferencesWifiCredentialStore store;
    const WifiCredentialLogic::LoadedCredential loaded = WifiCredentialLogic::load(store);

    _credential = loaded.credential;
    if (loaded.needsScan) {
        _pending = loaded.credential;
        _pendingSource = PendingSource::STORED;
    }
}
