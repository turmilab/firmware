#pragma once

#include "ConnectivityState.h"
#include "WifiCredentialLogic.h"
#include <Arduino.h>
#include <time.h>

class ConnectivityManager {
public:
    // Call once in setup(). Loads credentials from NVS, starts connecting if available.
    void begin(const char* ntpServer = "de.pool.ntp.org",
               const char* tzInfo = "CET-1CEST-2,M3.5.0/02:00:00,M10.5.0/03:00:00");

    // Call every loop() iteration. Fully non-blocking.
    // Drives WiFi reconnection, NTP sync polling, hourly re-sync.
    // Returns true and fills outTime if valid time is available.
    bool tick(tm& outTime);

    // Called from BLE. Persists the credentials and connects, after scanning for
    // the network's auth mode if the value could be turned into a PSK.
    // Non-blocking — returns immediately.
    void applyCredentials(const String& ssid, const String& password);

    // Current connection + time sync state.
    ConnectivityState getState() const;

    // True only when WiFi connected AND valid NTP time obtained.
    bool hasValidTime() const;

    // WiFi scan support (used by BLEConfigInterface)
    // Requests an async scan. tick() disconnects WiFi and starts it once the radio is free.
    // Suppresses reconnection during scan.
    void startAsyncScan();

    // Returns network count when scan completes, -1 if still in progress, -2 if no scan active.
    // After results are consumed, reconnection resumes on next tick().
    int checkScanResults();

    // Erases WiFi credentials from NVS and disconnects WiFi immediately.
    // Returns false if either NVS namespace failed to clear.
    bool clearCredentials();

private:
    // Configuration
    const char* _ntpServer = nullptr;
    const char* _tzInfo = nullptr;

    // Credentials to connect with; an empty SSID means unprovisioned.
    WifiCredentialLogic::Credential _credential;

    // Credentials waiting for the auth-mode scan of their SSID.
    enum class PendingSource : uint8_t { NONE, STORED, PROVISIONED };
    PendingSource _pendingSource = PendingSource::NONE;
    WifiCredentialLogic::Credential _pending;

    // State machine
    ConnectivityState _state = ConnectivityState::DISCONNECTED;

    // WiFi reconnection
    uint32_t _connectStartMs = 0;
    uint32_t _lastConnectAttemptMs = 0;
    static constexpr uint32_t CONNECT_TIMEOUT_MS = 30000;
    static constexpr uint32_t RECONNECT_COOLDOWN_MS = 30000;
    bool _connectRequested = false;
    // True while the current connect attempt is using _credential.fallback
    // instead of _credential.secret. Reset to false at the start of every
    // fresh attempt, so an unconfirmed PSK (see WifiCredentialLogic) is
    // retried first on every cycle; set only after that attempt times out,
    // so this one cycle falls back to the kept legacy password instead of
    // waiting out another cooldown.
    bool _usingFallback = false;

    // NTP
    bool _ntpConfigured = false;
    bool _hasValidTime = false;
    uint32_t _lastNtpSyncMs = 0;
    static constexpr uint32_t NTP_SYNC_INTERVAL_MS = 3600000; // 1 hour
    static constexpr int MIN_VALID_YEAR = 116; // 2016 - 1900

    // WiFi scan: one radio, shared by the BLE network list and the auth-mode scan
    enum class BleScan : uint8_t { IDLE, REQUESTED, RUNNING, DONE };
    BleScan _bleScan = BleScan::IDLE;
    int _bleScanResultCount = 0;
    bool _credentialScanRunning = false;
    String _credentialScanSsid;

    // Internal helpers
    void _advanceScan();
    void _finishCredentialScan(int networkCount);
    void _advanceConnection();
    void _disconnect(bool eraseStaConfig = false);
    const std::string& _activeSecret() const;
    void _connect();
    void _startConnect();
    bool _isWiFiConnected();
    void _configureNtp();
    bool _checkTimeValid();
    void _loadCredentials();
    bool _eraseDriverPersistedConfig();
};
