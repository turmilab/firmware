#pragma once

#include "CredentialStaging.h"

#include <cstdint>
#include <cstddef>
#include <string>
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include "ResetLogic.h"
#include "ServiceChangeLogic.h"
#include "TimeDisplayLogic.h"
#include "WifiScanEncoding.h"

class ConnectivityManager;
class TimeDisplay;
class BLEServer;
class BLECharacteristic;

class BLEConfigInterface {
public:
    BLEConfigInterface(ConnectivityManager& connectivity, TimeDisplay& display);

    // Call once in setup(). Creates BLE server, service, characteristics (with
    // CCCD descriptors on the NOTIFY ones), starts advertising.
    void begin(const char* firmwareVersion = "0.0.0");

    // Call every loop() iteration. Non-blocking. Drives:
    //   - Advertising restart after disconnect
    //   - Staged callback dispatch to ConnectivityManager/TimeDisplay
    //   - Non-blocking scan state machine with chunked notifications
    //   - confState characteristic sync with connectivity state
    //   - OTA update dispatch
    void tick();

    // True when a BLE client is connected.
    bool isClientConnected() const;

    // Called by BLE callbacks (friend classes) to stage values
    void _stageSSID(const char* ssid, size_t len);
    void _stagePassword(const char* password, size_t len);
    void _stageScanRequest();
    void _stageBrightness(uint8_t value);
    void _setClientConnected(bool connected);
    void _stageOtaUrl(const char* url, size_t len);
    void _stageRainbow(bool active);
    void _stageSchedule(BLECharacteristic* pChar, const uint8_t* payload, size_t len);
    void _stageSeparatorConfig(const uint8_t* payload, size_t len);
    void _stageResetCommand(ResetLogic::Command command);
    void _stageDeviceName(const uint8_t* name, size_t len);
    void _noteBondedPeerAuthenticated();

    // Rainbow control — call from the main loop to drive the blocking animation.
    // Returns true once when a BLE client has requested a rainbow start.
    bool isRainbowRequested();
    // Call before starting playRainbow(): clears the request flag and sets the
    // characteristic value to 1 (active).
    void acknowledgeRainbow();
    // Call after playRainbow() returns: resets the characteristic value to 0.
    void onRainbowComplete();

private:
    ConnectivityManager& _connectivity;
    TimeDisplay& _display;

    // BLE objects
    BLEServer* _pServer = nullptr;
    BLECharacteristic* _pConfState = nullptr;
    BLECharacteristic* _pSsid = nullptr;
    BLECharacteristic* _pPassword = nullptr;
    BLECharacteristic* _pScanState = nullptr;
    BLECharacteristic* _pScanList = nullptr;
    BLECharacteristic* _pBrightness = nullptr;
    BLECharacteristic* _pFirmwareVersion = nullptr;
    BLECharacteristic* _pOtaControl = nullptr;
    BLECharacteristic* _pRainbow = nullptr;
    BLECharacteristic* _pSchedule = nullptr;
    BLECharacteristic* _pSeparatorConfig = nullptr;
    BLECharacteristic* _pWifiReset = nullptr;
    BLECharacteristic* _pDeviceName = nullptr;
    BLECharacteristic* _pDeviceNameControl = nullptr;

    // Connection state
    bool _clientConnected = false;
    bool _wasConnected = false;

    // Bluedroid keeps the Service Changed pending bit per bonded peer. The
    // firmware version is the persisted marker for whether this GATT table has
    // already been announced to the stack.
    String _firmwareVersion;
    ServiceChangeLogic _serviceChange;
    volatile bool _serviceChangeRequested = false;

    // Staged values from callbacks (consumed in tick)
    CredentialStaging _credentials;
    bool _brightnessReady = false;
    uint8_t _pendingBrightnessValue = 0;
    bool _scanRequested = false;

    // OTA state
    String _pendingOtaUrl;
    bool _otaRequested = false;

    // Rainbow state
    bool _rainbowRequested = false;

    // Schedule state shared between the BLE callback task and main loop tick().
    portMUX_TYPE _scheduleMux = portMUX_INITIALIZER_UNLOCKED;
    bool _scheduleReady = false;
    TimeDisplayLogic::Schedule _stagedSchedule;

    // Separator config state
    bool _separatorConfigReady = false;
    uint8_t _pendingSeparatorConfig[2] = {2, 1};

    // Reset command state (reset-wifi / factory-reset on CONF_WIFI_RESET_UUID)
    volatile ResetLogic::Command _pendingResetCommand = ResetLogic::Command::None;

    // Device name state. The write is validated and persisted from tick(), not
    // from the BLE callback task.
    String _deviceName;
    std::string _pendingDeviceName;
    bool _deviceNameReady = false;
    bool _nameAdvertisingRefreshRequested = false;

    // Scan state machine
    enum class ScanPhase : uint8_t {
        IDLE,
        REQUESTED,
        SCANNING,
        DELIVERING,
        COMPLETE
    };
    ScanPhase _scanPhase = ScanPhase::IDLE;
    uint8_t _scanBuffer[WifiScanEncoding::kMaxBufferLength];
    uint16_t _scanBufferLen = 0;
    uint16_t _scanDeliveryOffset = 0;
    uint32_t _lastChunkMs = 0;
    static constexpr uint16_t CHUNK_SIZE = 20;
    static constexpr uint32_t CHUNK_INTERVAL_MS = 100;

    // confState tracking
    uint8_t _lastConfState = 0xFF;

    // Internal methods
    void _dispatchStagedValues();
    void _advanceScanStateMachine();
    void _encodeScanResults(int networkCount);
    void _deliverNextChunk();
    void _handleAdvertisingRestart();
    void _refreshAdvertisingName(bool restartAdvertising);
    void _syncConfState();
    void _applyDeviceName();
    void _performOta(const String& url);
    void _performReset(ResetLogic::Command command);
    void _removeAllBleBonds();
    void _triggerServiceChangeIfPending();
    void _persistServiceChangeVersionIfReady();
};
