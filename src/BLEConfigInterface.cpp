#include "BLEConfigInterface.h"
#include "ConnectivityManager.h"
#include "TimeDisplay.h"
#include "ConnectivityState.h"
#include "GitHubRootCerts.h"
#include "OtaSigningKey.h"
#include "OtaImageVerifier.h"
#include "OtaUpdater.h"
#include "BleAuthFailurePolicy.h"
#include "DeviceNameLogic.h"
#include "NvsClear.h"

#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <BLEAdvertising.h>
#include <BLESecurity.h>
#include <Preferences.h>
#include <esp_gap_ble_api.h>
#include <esp_idf_version.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Update.h>
#include <Arduino.h>
#include <mbedtls/md.h>
#include <algorithm>
#include <new>

#if !defined(CONFIG_BLUEDROID_ENABLED)
#error "Service Changed handling requires the Bluedroid BLE stack"
#endif
#if !defined(CONFIG_BT_GATTS_SEND_SERVICE_CHANGE_AUTO) || !CONFIG_BT_GATTS_SEND_SERVICE_CHANGE_AUTO
#error "Service Changed handling requires CONFIG_BT_GATTS_SEND_SERVICE_CHANGE_AUTO"
#endif
// The hand-written Bluedroid mirrors below were verified against IDF 4.4.7
// (libbt.a disassembly: btu_bta_alarm_process reads p_cback at offset 8 and
// btu_task_post returns bool, true on success). Re-verify before bumping.
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(4, 4, 7)
#error "Service Changed BTU mirrors were verified against IDF 4.4.7 only"
#endif

// Bluedroid's automatic Service Changed path is internal to the IDF GATT
// stack: gatt_proc_srv_chg() marks every persisted bond pending and indicates
// to connected peers. The public esp_ble_gatts_send_service_change_indication()
// is unavailable in this mode, and rebuilding the prebuilt framework is out of
// scope. gatt_proc_srv_chg() mutates BTU-owned state (bond list, TCB, gatt_cb)
// so it must run on the BTU task; the prototypes below are hand-written because
// the framework ships no Bluedroid headers. They mirror IDF 4.4
// components/bt/host/bluedroid/stack/btu/btu_task.c (btu_task_post with
// SIG_BTU_BTA_ALARM runs btu_bta_alarm_process, which calls p_tle->p_cback(p_tle))
// and the leading fields of TIMER_LIST_ENT in stack/btu.h (p_cback at offset 8 on 32-bit Xtensa).
// btu_task_post returns true when the message was queued.
extern "C" void gatt_proc_srv_chg(void);
extern "C" bool btu_task_post(uint32_t sig, void* param, uint32_t timeout);

namespace {
constexpr uint32_t kSigBtuBtaAlarm = 3;

struct BtuTimerEntry {
    void* next;
    void* prev;
    void (*callback)(BtuTimerEntry*);
};
static_assert(sizeof(void*) == 4 && offsetof(BtuTimerEntry, callback) == 8, "TIMER_LIST_ENT::p_cback offset");

void serviceChangedOnBtuTask(BtuTimerEntry*) {
    gatt_proc_srv_chg();
}

BtuTimerEntry g_serviceChangedEntry = {nullptr, nullptr, serviceChangedOnBtuTask};
}

// BLE UUIDs
#define SERVICE_UUID          "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define CONF_STATE_UUID       "4fafff01-1fb5-459e-8fcc-c5c9c331914b"
#define CONF_SSID_UUID        "4fafff02-1fb5-459e-8fcc-c5c9c331914b"
#define CONF_PASSWORD_UUID    "4fafff03-1fb5-459e-8fcc-c5c9c331914b"
#define SCAN_STATE_UUID       "4fafff04-1fb5-459e-8fcc-c5c9c331914b"
#define SCAN_LIST_UUID        "4fafff05-1fb5-459e-8fcc-c5c9c331914b"
#define BRIGHTNESS_UUID       "4fafff06-1fb5-459e-8fcc-c5c9c331914b"
#define FIRMWARE_VERSION_UUID "4fafff07-1fb5-459e-8fcc-c5c9c331914b"
#define OTA_CONTROL_UUID      "4fafff08-1fb5-459e-8fcc-c5c9c331914b"
#define RAINBOW_UUID          "4fafff09-1fb5-459e-8fcc-c5c9c331914b"
#define SCHEDULE_UUID         "4fafff0a-1fb5-459e-8fcc-c5c9c331914b"
#define SEPARATOR_CONFIG_UUID "4fafff0b-1fb5-459e-8fcc-c5c9c331914b"
#define CONF_WIFI_RESET_UUID  "4fafff0c-1fb5-459e-8fcc-c5c9c331914b"
#define DEVICE_NAME_UUID      "4fafff0d-1fb5-459e-8fcc-c5c9c331914b"
#define DEVICE_NAME_CONTROL_UUID "4fafff0e-1fb5-459e-8fcc-c5c9c331914b"

namespace {
constexpr const char* kDeviceNameNvsNamespace = "device";
constexpr const char* kDeviceNameNvsKey = "name";
constexpr const char* kGattChangeNvsNamespace = "gatt_cache";
constexpr const char* kGattChangeNvsKey = "version";
constexpr const char* kPairKeysNvsNamespace = "pair_keys";
constexpr uint32_t kFactoryResetNotifySettleMs = 200;
}

// --- BLE Callback Classes (private to this translation unit) ---

class ServerCallbacks : public BLEServerCallbacks {
public:
    explicit ServerCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onConnect(BLEServer* pServer) override {
        _owner._setClientConnected(true);
    }

    void onDisconnect(BLEServer* pServer) override {
        _owner._setClientConnected(false);
    }

private:
    BLEConfigInterface& _owner;
};

class SSIDCallbacks : public BLECharacteristicCallbacks {
public:
    explicit SSIDCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        _owner._stageSSID(value.c_str(), value.length());
        // Stays readable (iOS triggers pairing with the read) but returns empty.
        pChar->setValue("");
    }

private:
    BLEConfigInterface& _owner;
};

class PasswordCallbacks : public BLECharacteristicCallbacks {
public:
    explicit PasswordCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        _owner._stagePassword(value.c_str(), value.length());
        // The BLE library keeps the written value in RAM until restart; empty it.
        pChar->setValue("");
    }

private:
    BLEConfigInterface& _owner;
};

class ScanStateCallbacks : public BLECharacteristicCallbacks {
public:
    explicit ScanStateCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        if (String(value.c_str()) == "scan-start") {
            _owner._stageScanRequest();
        }
    }

private:
    BLEConfigInterface& _owner;
};

class BrightnessCallbacks : public BLECharacteristicCallbacks {
public:
    explicit BrightnessCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        if (value.length() > 0) {
            uint8_t brightness = static_cast<uint8_t>(value[0]);
            _owner._stageBrightness(constrain(brightness, 0, 255));
        }
    }

private:
    BLEConfigInterface& _owner;
};

class OtaControlCallbacks : public BLECharacteristicCallbacks {
public:
    explicit OtaControlCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        if (value.length() > 0) {
            _owner._stageOtaUrl(value.c_str(), value.length());
        }
    }

private:
    BLEConfigInterface& _owner;
};

class RainbowCallbacks : public BLECharacteristicCallbacks {
public:
    explicit RainbowCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        if (value.length() > 0) {
            _owner._stageRainbow(static_cast<uint8_t>(value[0]) == 1);
        }
    }

private:
    BLEConfigInterface& _owner;
};

class ScheduleCallbacks : public BLECharacteristicCallbacks {
public:
    explicit ScheduleCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        _owner._stageSchedule(pChar, reinterpret_cast<const uint8_t*>(value.data()), value.length());
    }

private:
    BLEConfigInterface& _owner;
};

class SeparatorConfigCallbacks : public BLECharacteristicCallbacks {
public:
    explicit SeparatorConfigCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        std::string value = pChar->getValue();
        if (value.length() >= 2) {
            _owner._stageSeparatorConfig(reinterpret_cast<const uint8_t*>(value.data()), value.length());
        }
    }

private:
    BLEConfigInterface& _owner;
};

class WifiResetCallbacks : public BLECharacteristicCallbacks {
public:
    explicit WifiResetCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        const std::string value = pChar->getValue();
        const ResetLogic::Command command = ResetLogic::parseCommand(
            reinterpret_cast<const uint8_t*>(value.data()), value.size());
        if (command != ResetLogic::Command::None) {
            _owner._stageResetCommand(command);
        }
    }

private:
    BLEConfigInterface& _owner;
};

class DeviceNameCallbacks : public BLECharacteristicCallbacks {
public:
    explicit DeviceNameCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    void onWrite(BLECharacteristic* pChar) override {
        const std::string value = pChar->getValue();
        _owner._stageDeviceName(reinterpret_cast<const uint8_t*>(value.data()), value.size());
    }

private:
    BLEConfigInterface& _owner;
};

// Observes pairing/encryption outcomes so an ESP32-side stale bond heals itself
// (see BleAuthFailurePolicy.h). Runs on the Bluetooth task and acts there
// directly instead of staging for tick(): the bluedroid calls only post messages
// to the stack, and acting before the peer retries is what makes the next
// connection pair cleanly.
//
// The remaining overrides keep the library's behaviour without callbacks:
// security requests are accepted, and with ESP_IO_CAP_NONE ("Just Works") no
// passkey or numeric-comparison event is ever raised.
class SecurityCallbacks : public BLESecurityCallbacks {
public:
    explicit SecurityCallbacks(BLEConfigInterface& owner) : _owner(owner) {}

    uint32_t onPassKeyRequest() override { return 0; }
    void onPassKeyNotify(uint32_t) override {}
    bool onSecurityRequest() override { return true; }
    bool onConfirmPIN(uint32_t) override { return true; }

    void onAuthenticationComplete(esp_ble_auth_cmpl_t auth) override {
        char addr[18];
        snprintf(addr, sizeof(addr), "%02x:%02x:%02x:%02x:%02x:%02x",
            auth.bd_addr[0], auth.bd_addr[1], auth.bd_addr[2],
            auth.bd_addr[3], auth.bd_addr[4], auth.bd_addr[5]);

        if (auth.success) {
            Serial.printf("BLE: Authentication succeeded, peer=%s addr_type=%u auth_mode=0x%02x\n",
                addr, auth.addr_type, auth.auth_mode);
            _owner._noteBondedPeerAuthenticated();
            return;
        }

        Serial.printf("BLE: Authentication FAILED, peer=%s addr_type=%u reason=0x%02x (%s)\n",
            addr, auth.addr_type, auth.fail_reason,
            BleAuthFailurePolicy::describeFailReason(auth.fail_reason));

        if (BleAuthFailurePolicy::decide(auth.success, auth.fail_reason)
                != BleAuthFailurePolicy::Action::RemoveBondAndDisconnect) {
            Serial.println("BLE: Keeping bond (failure does not indicate a stale bond)");
            return;
        }

        esp_err_t removeErr = esp_ble_remove_bond_device(auth.bd_addr);
        esp_err_t disconnectErr = esp_ble_gap_disconnect(auth.bd_addr);
        Serial.printf("BLE: Removed stale bond for peer=%s (%s), disconnecting (%s)\n",
            addr, esp_err_to_name(removeErr), esp_err_to_name(disconnectErr));
    }

private:
    BLEConfigInterface& _owner;
};

// --- OTA production adapters ---

class ArduinoOtaHttpTransport : public IOtaHttpTransport {
public:
    bool resolveRedirect(const std::string& url, std::string& resolvedUrl) override {
        WiFiClientSecure client;
        client.setCACert(GITHUB_OTA_ROOT_CA_BUNDLE);

        HTTPClient http;
        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        if (!http.begin(client, String(url.c_str()))) {
            Serial.println("OTA: Could not open URL for redirect resolution: " + String(url.c_str()));
            return false;
        }

        int code = http.GET();
        bool success = false;
        if (code == HTTP_CODE_OK) {
            resolvedUrl = url;
            success = true;
        } else if (code == 301 || code == 302 || code == 307 || code == 308) {
            String location = http.getLocation();
            if (location.length() > 0) {
                resolvedUrl = std::string(location.c_str());
                Serial.println("OTA: Resolved URL: " + location);
                success = true;
            }
        }
        if (!success) {
            Serial.printf("OTA: URL resolution failed, HTTP %d\n", code);
        }
        http.end();
        return success;
    }

    bool fetchSignature(const std::string& url, uint8_t* signatureOut, size_t signatureLen) override {
        WiFiClientSecure client;
        client.setCACert(GITHUB_OTA_ROOT_CA_BUNDLE);

        HTTPClient http;
        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        if (!http.begin(client, String(url.c_str()))) {
            Serial.println("OTA: Could not open signature URL: " + String(url.c_str()));
            return false;
        }

        int code = http.GET();
        if (code != HTTP_CODE_OK) {
            Serial.printf("OTA: Signature fetch failed, HTTP %d\n", code);
            http.end();
            return false;
        }

        int len = http.getSize();
        if (len != static_cast<int>(signatureLen)) {
            Serial.printf("OTA: Signature size mismatch: expected %u, got %d\n",
                static_cast<unsigned>(signatureLen), len);
            http.end();
            return false;
        }

        WiFiClient* stream = http.getStreamPtr();
        size_t received = 0;
        size_t stallCount = 0;
        while (received < signatureLen && stallCount < OtaUpdater::kDefaultMaxStalls) {
            size_t available = stream->available();
            if (available == 0) {
                ++stallCount;
                delay(100);
                continue;
            }
            stallCount = 0;
            size_t toRead = std::min(available, signatureLen - received);
            int read = stream->readBytes(signatureOut + received, toRead);
            if (read <= 0) break;
            received += static_cast<size_t>(read);
        }
        http.end();

        if (received != signatureLen) {
            Serial.println("OTA: Signature download incomplete");
            return false;
        }
        return true;
    }

    bool beginImage(const std::string& url, int64_t& contentLength) override {
        contentLength = 0;
        _imageClient.setCACert(GITHUB_OTA_ROOT_CA_BUNDLE);
        _imageHttp.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        if (!_imageHttp.begin(_imageClient, String(url.c_str()))) {
            Serial.println("OTA: Could not open firmware URL: " + String(url.c_str()));
            return false;
        }

        _imageOpen = true;
        int code = _imageHttp.GET();
        if (code != HTTP_CODE_OK) {
            Serial.printf("OTA: Firmware fetch failed, HTTP %d\n", code);
            endImage();
            return false;
        }

        int len = _imageHttp.getSize();
        if (len <= 0) {
            Serial.println("OTA: Firmware content length unknown, aborting");
            return true;
        }
        contentLength = static_cast<int64_t>(len);
        return true;
    }

    int readImage(uint8_t* buffer, size_t maxLen) override {
        if (!_imageOpen) return -1;
        WiFiClient* stream = _imageHttp.getStreamPtr();
        size_t available = stream->available();
        if (available == 0) {
            delay(100);
            return 0;
        }
        return stream->readBytes(buffer, std::min(available, maxLen));
    }

    void endImage() override {
        if (_imageOpen) {
            _imageHttp.end();
            _imageOpen = false;
        }
    }

private:
    WiFiClientSecure _imageClient;
    HTTPClient _imageHttp;
    bool _imageOpen = false;
};

class ArduinoOtaUpdateSink : public IOtaUpdateSink {
public:
    bool begin(size_t contentLength) override {
        return Update.begin(contentLength);
    }

    size_t write(uint8_t* data, size_t length) override {
        return Update.write(data, length);
    }

    bool end() override {
        return Update.end();
    }

    void abort() override {
        Update.abort();
    }

    const char* errorString() const override {
        return Update.errorString();
    }
};

class MbedTlsOtaSha256 : public IOtaSha256 {
public:
    ~MbedTlsOtaSha256() override {
        _free();
    }

    bool begin() override {
        _free();
        mbedtls_md_init(&_context);
        _initialized = true;
        if (mbedtls_md_setup(&_context, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0) != 0 ||
            mbedtls_md_starts(&_context) != 0) {
            _free();
            return false;
        }
        _active = true;
        return true;
    }

    bool update(const uint8_t* data, size_t length) override {
        return _active && mbedtls_md_update(&_context, data, length) == 0;
    }

    bool finish(uint8_t* digestOut, size_t digestLen) override {
        if (!_active || digestLen != OtaImageVerifier::kSha256DigestSize) {
            return false;
        }
        int result = mbedtls_md_finish(&_context, digestOut);
        _free();
        return result == 0;
    }

private:
    mbedtls_md_context_t _context;
    bool _initialized = false;
    bool _active = false;

    void _free() {
        if (_initialized) {
            mbedtls_md_free(&_context);
            _initialized = false;
            _active = false;
        }
    }
};

class ArduinoOtaSignatureVerifier : public IOtaSignatureVerifier {
public:
    bool verify(const uint8_t* digest, const uint8_t* signature, size_t signatureLen) override {
        return OtaImageVerifier::verify(digest, signature, signatureLen, OTA_SIGNING_PUBLIC_KEY);
    }
};

class DisplayOtaProgressReporter : public IOtaProgressReporter {
public:
    explicit DisplayOtaProgressReporter(TimeDisplay& display) : _display(display) {}

    void showProgress(uint8_t percent) override {
        _display.showOtaProgress(percent);
    }

private:
    TimeDisplay& _display;
};

class EspRestart : public IOtaRestart {
public:
    void restart() override {
        delay(1000);
        ESP.restart();
    }
};

// --- BLEConfigInterface Implementation ---

BLEConfigInterface::BLEConfigInterface(ConnectivityManager& connectivity, TimeDisplay& display)
    : _connectivity(connectivity)
    , _display(display)
{
    memset(_scanBuffer, 0, sizeof(_scanBuffer));
}

void BLEConfigInterface::begin(const char* firmwareVersion) {
    _firmwareVersion = firmwareVersion;

    Preferences gattChangePreferences;
    gattChangePreferences.begin(kGattChangeNvsNamespace, false);
    const String storedGattVersion = gattChangePreferences.getString(kGattChangeNvsKey, "");
    _serviceChange.begin(storedGattVersion.c_str(), _firmwareVersion.c_str());
    if (_serviceChange.pending()) {
        Serial.printf("BLE: GATT layout marker changed from '%s' to '%s'; waiting for a bonded peer\n",
            storedGattVersion.c_str(), _firmwareVersion.c_str());
    }
    gattChangePreferences.end();

    Preferences namePreferences;
    namePreferences.begin(kDeviceNameNvsNamespace, false);
    const String storedName = namePreferences.getString(kDeviceNameNvsKey, "");
    std::string normalizedName;
    DeviceNameLogic::ValidationError nameError;
    const bool storedNameValid = DeviceNameLogic::validateAndNormalize(
        reinterpret_cast<const uint8_t*>(storedName.c_str()), storedName.length(),
        normalizedName, nameError);
    if (storedNameValid) {
        _deviceName = normalizedName.c_str();
    } else {
        _deviceName = DeviceNameLogic::kDefaultName;
        namePreferences.putString(kDeviceNameNvsKey, _deviceName);
        Serial.printf("BLE: Invalid or missing stored device name, using %s (%s)\n",
            _deviceName.c_str(), DeviceNameLogic::errorCode(nameError));
    }
    namePreferences.end();

    BLEDevice::init(_deviceName.c_str());

    // Require an encrypted, bonded BLE link before the security-sensitive
    // characteristics (WiFi credentials, OTA trigger, WiFi reset) can be used.
    // "Just Works" pairing (no I/O capability) gives link encryption + bonding,
    // defeating passive eavesdropping of the WiFi password and casual
    // unauthorized writes. It does not defend against an active MITM during the
    // pairing handshake — see SECURITY_REVIEW.md for the passkey-display upgrade.
    //
    // Pairing is triggered lazily by the ESP_GATT_PERM_*_ENCRYPTED permissions
    // below, on first access to an encrypted characteristic. We deliberately do
    // NOT call BLEDevice::setEncryptionLevel(): that makes the library force
    // encryption on every connect (esp_ble_set_encryption in the connect event),
    // which produces a second, redundant pairing prompt on top of the
    // permission-triggered one. One trigger = one dialog.
    BLESecurity* pSecurity = new BLESecurity();
    pSecurity->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
    pSecurity->setCapability(ESP_IO_CAP_NONE);
    pSecurity->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    pSecurity->setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    // Only observes auth outcomes; does not change when encryption is requested.
    BLEDevice::setSecurityCallbacks(new SecurityCallbacks(*this));

    _pServer = BLEDevice::createServer();
    _pServer->setCallbacks(new ServerCallbacks(*this));

    static BLEUUID serviceUUID(SERVICE_UUID);
    BLEService* pService = _pServer->createService(serviceUUID, 50, 0);

    _pConfState = pService->createCharacteristic(
        CONF_STATE_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);

    _pSsid = pService->createCharacteristic(
        CONF_SSID_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);

    _pPassword = pService->createCharacteristic(
        CONF_PASSWORD_UUID,
        BLECharacteristic::PROPERTY_WRITE);

    _pScanState = pService->createCharacteristic(
        SCAN_STATE_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);

    _pScanList = pService->createCharacteristic(
        SCAN_LIST_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);

    _pBrightness = pService->createCharacteristic(
        BRIGHTNESS_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_NOTIFY);

    _pFirmwareVersion = pService->createCharacteristic(
        FIRMWARE_VERSION_UUID,
        BLECharacteristic::PROPERTY_READ);

    _pOtaControl = pService->createCharacteristic(
        OTA_CONTROL_UUID,
        BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_NOTIFY);

    _pRainbow = pService->createCharacteristic(
        RAINBOW_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);

    _pSchedule = pService->createCharacteristic(
        SCHEDULE_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);

    _pSeparatorConfig = pService->createCharacteristic(
        SEPARATOR_CONFIG_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);

    _pWifiReset = pService->createCharacteristic(
        CONF_WIFI_RESET_UUID,
        BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_NOTIFY);

    _pDeviceName = pService->createCharacteristic(
        DEVICE_NAME_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);

    _pDeviceNameControl = pService->createCharacteristic(
        DEVICE_NAME_CONTROL_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE
            | BLECharacteristic::PROPERTY_NOTIFY);

    // Bluedroid does not auto-create a CCCD (0x2902) from the NOTIFY property
    // bit; without one, iOS rejects subscription attempts with
    // CBATTErrorInvalidHandle and clients silently fall back to polling.
    _pConfState->addDescriptor(new BLE2902());
    _pScanList->addDescriptor(new BLE2902());
    _pBrightness->addDescriptor(new BLE2902());
    _pOtaControl->addDescriptor(new BLE2902());
    _pWifiReset->addDescriptor(new BLE2902());
    _pDeviceName->addDescriptor(new BLE2902());
    _pDeviceNameControl->addDescriptor(new BLE2902());

    _pSsid->setCallbacks(new SSIDCallbacks(*this));
    _pPassword->setCallbacks(new PasswordCallbacks(*this));
    _pScanState->setCallbacks(new ScanStateCallbacks(*this));
    _pBrightness->setCallbacks(new BrightnessCallbacks(*this));
    _pOtaControl->setCallbacks(new OtaControlCallbacks(*this));
    _pRainbow->setCallbacks(new RainbowCallbacks(*this));
    _pSchedule->setCallbacks(new ScheduleCallbacks(*this));
    _pSeparatorConfig->setCallbacks(new SeparatorConfigCallbacks(*this));
    _pWifiReset->setCallbacks(new WifiResetCallbacks(*this));
    _pDeviceNameControl->setCallbacks(new DeviceNameCallbacks(*this));

    // Gate the security-sensitive characteristics behind link encryption. A peer
    // must pair/bond before it can submit WiFi credentials, trigger an OTA, or
    // reset WiFi. Status/control characteristics stay open for read access.
    const esp_gatt_perm_t encPerm = static_cast<esp_gatt_perm_t>(
        ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED);
    _pSsid->setAccessPermissions(encPerm);
    // Write-only: the password is never readable back.
    _pPassword->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
    _pOtaControl->setAccessPermissions(encPerm);
    _pWifiReset->setAccessPermissions(encPerm);
    _pDeviceNameControl->setAccessPermissions(encPerm);

    // Set initial values
    uint8_t initialBrightness = 100;
    _pBrightness->setValue(&initialBrightness, 1);
    _pFirmwareVersion->setValue(firmwareVersion);
    uint8_t rainbowOff = 0;
    _pRainbow->setValue(&rainbowOff, 1);
    uint8_t scheduleBytes[TimeDisplayLogic::kSchedulePayloadV2Length];
    _display.getScheduleBytes(scheduleBytes);
    portENTER_CRITICAL(&_scheduleMux);
    TimeDisplayLogic::decodeSchedulePayload(scheduleBytes, sizeof(scheduleBytes), _stagedSchedule);
    _scheduleReady = false;
    portEXIT_CRITICAL(&_scheduleMux);
    _pSchedule->setValue(scheduleBytes, sizeof(scheduleBytes));
    uint8_t separatorBytes[2];
    _display.getSeparatorConfigBytes(separatorBytes);
    _pSeparatorConfig->setValue(separatorBytes, 2);
    _pDeviceName->setValue(_deviceName.c_str());
    _pDeviceNameControl->setValue("name-ok");

    pService->start();

    BLEAdvertising* pAdvertising = BLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->setMinPreferred(0x0);
    // Keep the service UUID in the primary advertisement and put only the
    // complete local name in the scan response. The default Arduino BLE
    // configuration copies the service UUID into the scan response too, which
    // leaves too little room for a user name.
    BLEAdvertisementData scanResponseData;
    scanResponseData.setName(_deviceName.c_str());
    pAdvertising->setScanResponseData(scanResponseData);
    BLEDevice::startAdvertising();

    Serial.println("BLE initialized, advertising started");
}

void BLEConfigInterface::tick() {
    _triggerServiceChangeIfPending();
    _persistServiceChangeVersionIfReady();
    _handleAdvertisingRestart();
    _dispatchStagedValues();
    if (_nameAdvertisingRefreshRequested) {
        _nameAdvertisingRefreshRequested = false;
        _refreshAdvertisingName(true);
    }
    _advanceScanStateMachine();
    _syncConfState();
}

bool BLEConfigInterface::isClientConnected() const {
    return _clientConnected;
}

void BLEConfigInterface::_stageSSID(const char* ssid, size_t len) {
    _credentials.stageSsid(std::string(ssid));
    Serial.println("BLE: SSID staged");
}

void BLEConfigInterface::_stagePassword(const char* password, size_t len) {
    _credentials.stagePassword(std::string(password));
    Serial.println("BLE: Password staged, credentials ready");
}

void BLEConfigInterface::_stageScanRequest() {
    _scanRequested = true;
    Serial.println("BLE: Scan requested");
}

void BLEConfigInterface::_stageBrightness(uint8_t value) {
    _pendingBrightnessValue = value;
    _brightnessReady = true;
    Serial.println("BLE: Brightness staged: " + String(value));
}

void BLEConfigInterface::_stageOtaUrl(const char* url, size_t len) {
    _pendingOtaUrl = String(url);
    _otaRequested = true;
    Serial.println("BLE: OTA URL staged: " + _pendingOtaUrl);
}

void BLEConfigInterface::_stageSchedule(BLECharacteristic* pChar, const uint8_t* payload, size_t len) {
    uint8_t canonical[TimeDisplayLogic::kSchedulePayloadV2Length];
    bool accepted = false;
    portENTER_CRITICAL(&_scheduleMux);
    TimeDisplayLogic::Schedule candidate = _stagedSchedule;
    if (TimeDisplayLogic::decodeSchedulePayload(payload, len, candidate)) {
        _stagedSchedule = candidate;
        _scheduleReady = true;
        accepted = true;
    }
    TimeDisplayLogic::encodeSchedulePayload(_stagedSchedule, canonical);
    portEXIT_CRITICAL(&_scheduleMux);

    // Restore or canonicalize the GATT value immediately so a read before the
    // next loop tick never observes a rejected or legacy 5-byte payload.
    if (pChar != nullptr) {
        pChar->setValue(canonical, sizeof(canonical));
    }
    if (accepted) {
        Serial.printf("BLE: Schedule staged (%u bytes, enabled=%u, saver=%u)\n",
            static_cast<unsigned>(len), canonical[0], canonical[6]);
    } else {
        Serial.printf("BLE: Rejected schedule write (%u bytes)\n",
            static_cast<unsigned>(len));
    }
}

void BLEConfigInterface::_stageSeparatorConfig(const uint8_t* payload, size_t len) {
    if (len < 2) return;
    memcpy(_pendingSeparatorConfig, payload, 2);
    _separatorConfigReady = true;
    Serial.printf("BLE: Separator staged: mode=%u interval=%us\n",
        payload[0], payload[1]);
}

void BLEConfigInterface::_stageResetCommand(ResetLogic::Command command) {
    _pendingResetCommand = command;
    Serial.println(command == ResetLogic::Command::FactoryReset
        ? "BLE: Factory reset staged"
        : "BLE: WiFi reset staged");
}

void BLEConfigInterface::_stageDeviceName(const uint8_t* name, size_t len) {
    _pendingDeviceName.assign(reinterpret_cast<const char*>(name), len);
    _deviceNameReady = true;
    Serial.printf("BLE: Device name write staged (%u bytes)\n", static_cast<unsigned>(len));
}

void BLEConfigInterface::_performReset(ResetLogic::Command command) {
    class BleResetActions final : public ResetLogic::IResetActions {
    public:
        explicit BleResetActions(BLEConfigInterface& owner) : _owner(owner) {}

        bool clearWifiCredentials() override {
            _owner._credentials.clear();
            return _owner._connectivity.clearCredentials();
        }

        bool resetDeviceName() override {
            _owner._deviceNameReady = false;
            _owner._pendingDeviceName.clear();
            _owner._nameAdvertisingRefreshRequested = false;

            const bool cleared = NvsClear::clearNamespace(kDeviceNameNvsNamespace);

            _owner._deviceName = DeviceNameLogic::kDefaultName;
            if (_owner._pDeviceName != nullptr) {
                _owner._pDeviceName->setValue(_owner._deviceName.c_str());
                _owner._pDeviceName->notify();
            }
            if (_owner._pDeviceNameControl != nullptr) {
                _owner._pDeviceNameControl->setValue("name-ok");
            }
            _owner._refreshAdvertisingName(false);
            return cleared;
        }

        bool resetDisplaySettings() override {
            portENTER_CRITICAL(&_owner._scheduleMux);
            _owner._scheduleReady = false;
            _owner._stagedSchedule = TimeDisplayLogic::Schedule{};
            portEXIT_CRITICAL(&_owner._scheduleMux);
            _owner._separatorConfigReady = false;
            _owner._brightnessReady = false;

            const bool cleared = _owner._display.resetSettings();
            if (_owner._pSchedule != nullptr) {
                uint8_t scheduleBytes[TimeDisplayLogic::kSchedulePayloadV2Length];
                _owner._display.getScheduleBytes(scheduleBytes);
                _owner._pSchedule->setValue(scheduleBytes, sizeof(scheduleBytes));
            }
            if (_owner._pSeparatorConfig != nullptr) {
                uint8_t separatorBytes[2];
                _owner._display.getSeparatorConfigBytes(separatorBytes);
                _owner._pSeparatorConfig->setValue(separatorBytes, 2);
            }
            if (_owner._pBrightness != nullptr) {
                uint8_t defaultBrightness = TimeDisplayLogic::BrightnessState{}.current;
                _owner._pBrightness->setValue(&defaultBrightness, 1);
                _owner._pBrightness->notify();
            }
            return cleared;
        }

        bool clearPairKeys() override {
            return NvsClear::clearNamespace(kPairKeysNvsNamespace);
        }

        void removeAllBleBonds() override {
            _owner._removeAllBleBonds();
        }

        void notifyStatus(const char* status) override {
            if (_owner._pWifiReset != nullptr) {
                _owner._pWifiReset->setValue(status);
                _owner._pWifiReset->notify();
            }
            Serial.printf("BLE: Reset status notified: %s\n", status);
        }

        void waitForNotifyDelivery() override {
            delay(kFactoryResetNotifySettleMs);
        }

        void disconnectBleClient() override {
            if (_owner._pServer != nullptr && _owner._clientConnected) {
                _owner._pServer->disconnect(_owner._pServer->getConnId());
                Serial.println("BLE: Disconnecting client after factory reset");
            } else {
                _owner._refreshAdvertisingName(true);
            }
        }

    private:
        BLEConfigInterface& _owner;
    };

    Serial.println(command == ResetLogic::Command::FactoryReset
        ? "BLE: Performing factory reset"
        : "BLE: Resetting WiFi credentials");
    BleResetActions actions(*this);
    ResetLogic::execute(command, actions);
}

void BLEConfigInterface::_removeAllBleBonds() {
    int bondCount = esp_ble_get_bond_device_num();
    if (bondCount <= 0) {
        Serial.println("BLE: No stored bonds to remove");
        return;
    }

    esp_ble_bond_dev_t* bonds = new (std::nothrow) esp_ble_bond_dev_t[bondCount];
    if (bonds == nullptr) {
        Serial.println("BLE: Out of memory while listing BLE bonds");
        return;
    }

    const esp_err_t listErr = esp_ble_get_bond_device_list(&bondCount, bonds);
    if (listErr != ESP_OK) {
        Serial.printf("BLE: Could not list BLE bonds (%s)\n", esp_err_to_name(listErr));
        delete[] bonds;
        return;
    }

    for (int i = 0; i < bondCount; ++i) {
        const esp_err_t rmErr = esp_ble_remove_bond_device(bonds[i].bd_addr);
        Serial.printf("BLE: Removed bond %d/%d (%s)\n",
            i + 1, bondCount, esp_err_to_name(rmErr));
    }
    delete[] bonds;
}

void BLEConfigInterface::_stageRainbow(bool active) {
    if (active) {
        _rainbowRequested = true;
        Serial.println("BLE: Rainbow start staged");
    } else {
        _display.cancelRainbow();
        Serial.println("BLE: Rainbow cancelled");
    }
}

bool BLEConfigInterface::isRainbowRequested() {
    return _rainbowRequested;
}

void BLEConfigInterface::acknowledgeRainbow() {
    _rainbowRequested = false;
    uint8_t on = 1;
    _pRainbow->setValue(&on, 1);
}

void BLEConfigInterface::onRainbowComplete() {
    uint8_t off = 0;
    _pRainbow->setValue(&off, 1);
}

void BLEConfigInterface::_setClientConnected(bool connected) {
    _clientConnected = connected;
    if (connected) {
        // Force re-notification of current state so the app gets it immediately
        _lastConfState = 0xFF;
        _serviceChangeRequested = true;
    }
}

void BLEConfigInterface::_noteBondedPeerAuthenticated() {
    _serviceChange.markPeerAuthenticated();
}

void BLEConfigInterface::_triggerServiceChangeIfPending() {
    if (!_serviceChangeRequested) return;
    _serviceChangeRequested = false;
    if (!_serviceChange.shouldTrigger()) return;

    Serial.println("BLE: Posting Service Changed for bonded peers to the BTU task");
    if (!btu_task_post(kSigBtuBtaAlarm, &g_serviceChangedEntry, 0)) {
        Serial.println("BLE: Could not post Service Changed to the BTU task");
        return;
    }
    _serviceChange.markTriggered();
}

void BLEConfigInterface::_persistServiceChangeVersionIfReady() {
    if (!_serviceChange.shouldPersist()) return;

    Preferences gattChangePreferences;
    if (!gattChangePreferences.begin(kGattChangeNvsNamespace, false)) {
        Serial.println("BLE: Could not open GATT change NVS namespace");
        return;
    }

    const size_t written = gattChangePreferences.putString(
        kGattChangeNvsKey, _firmwareVersion.c_str());
    gattChangePreferences.end();
    if (written != _firmwareVersion.length()) {
        Serial.println("BLE: Could not persist GATT layout marker");
        return;
    }

    _serviceChange.markPersisted();
    Serial.printf("BLE: Persisted GATT layout marker '%s'\n", _firmwareVersion.c_str());
}

void BLEConfigInterface::_dispatchStagedValues() {
    if (_deviceNameReady) {
        _deviceNameReady = false;
        _applyDeviceName();
    }

    if (_credentials.ready()) {
        Serial.println("BLE: Dispatching credentials to ConnectivityManager");
        CredentialStaging::Credentials creds = _credentials.take();
        _connectivity.applyCredentials(String(creds.ssid.c_str()), String(creds.password.c_str()));
    }

    if (_brightnessReady) {
        _brightnessReady = false;
        Serial.println("BLE: Dispatching brightness: " + String(_pendingBrightnessValue));
        _display.setBrightness(_pendingBrightnessValue);
    }

    bool dispatchSchedule = false;
    uint8_t scheduleToApply[TimeDisplayLogic::kSchedulePayloadV2Length];
    portENTER_CRITICAL(&_scheduleMux);
    if (_scheduleReady) {
        _scheduleReady = false;
        TimeDisplayLogic::encodeSchedulePayload(_stagedSchedule, scheduleToApply);
        dispatchSchedule = true;
    }
    portEXIT_CRITICAL(&_scheduleMux);
    if (dispatchSchedule) {
        Serial.println("BLE: Dispatching schedule");
        _display.setSchedule(scheduleToApply, sizeof(scheduleToApply));
    }

    if (_separatorConfigReady) {
        _separatorConfigReady = false;
        Serial.println("BLE: Dispatching separator config");
        _display.setSeparatorConfig(_pendingSeparatorConfig, 2);
        if (_pSeparatorConfig) _pSeparatorConfig->setValue(_pendingSeparatorConfig, 2);
    }

    if (_otaRequested) {
        _otaRequested = false;
        Serial.println("BLE: Dispatching OTA update");
        _performOta(_pendingOtaUrl);
    }

    const ResetLogic::Command resetCommand = _pendingResetCommand;
    if (resetCommand != ResetLogic::Command::None) {
        _pendingResetCommand = ResetLogic::Command::None;
        _performReset(resetCommand);
    }
}

void BLEConfigInterface::_applyDeviceName() {
    std::string normalizedName;
    DeviceNameLogic::ValidationError error;
    const bool valid = DeviceNameLogic::validateAndNormalize(
        reinterpret_cast<const uint8_t*>(_pendingDeviceName.data()),
        _pendingDeviceName.size(), normalizedName, error);
    if (!valid) {
        const String status = String("name-fail:") + DeviceNameLogic::errorCode(error);
        _pDeviceNameControl->setValue(status.c_str());
        _pDeviceNameControl->notify();
        Serial.println("BLE: Rejected device name: " + status);
        return;
    }

    Preferences namePreferences;
    namePreferences.begin(kDeviceNameNvsNamespace, false);
    const size_t storedBytes = namePreferences.putString(kDeviceNameNvsKey, normalizedName.c_str());
    namePreferences.end();
    if (storedBytes != normalizedName.size()) {
        _pDeviceNameControl->setValue("name-fail:storage");
        _pDeviceNameControl->notify();
        Serial.println("BLE: Could not persist device name");
        return;
    }

    _deviceName = normalizedName.c_str();
    _pDeviceName->setValue(_deviceName.c_str());
    _pDeviceName->notify();
    _pDeviceNameControl->setValue("name-ok");
    _pDeviceNameControl->notify();
    _nameAdvertisingRefreshRequested = true;
    Serial.println("BLE: Device name changed to " + _deviceName);
}

void BLEConfigInterface::_performOta(const String& url) {
    Serial.println("OTA: Starting update from: " + url);

    // Check WiFi connection
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("OTA: WiFi not connected, aborting");
        _pOtaControl->setValue("ota-fail:wifi_not_connected");
        _pOtaControl->notify();
        return;
    }

    // Notify start via BLE before shutting it down
    _pOtaControl->setValue("ota-start");
    _pOtaControl->notify();
    delay(500);

    // Free BLE memory (~60-80 KB) — required for TLS handshake with GitHub
    Serial.println("OTA: Releasing BLE to free heap for TLS");
    BLEDevice::deinit(true);
    _pServer = nullptr;
    _pConfState = nullptr;
    _pSsid = nullptr;
    _pPassword = nullptr;
    _pScanState = nullptr;
    _pScanList = nullptr;
    _pBrightness = nullptr;
    _pFirmwareVersion = nullptr;
    _pOtaControl = nullptr;
    _pRainbow = nullptr;
    _pSchedule = nullptr;
    _pSeparatorConfig = nullptr;
    _pWifiReset = nullptr;
    _pDeviceName = nullptr;
    _pDeviceNameControl = nullptr;

    Serial.printf("OTA: Free heap after BLE deinit: %u bytes\n", ESP.getFreeHeap());

    Serial.println("OTA: Fetching signature...");
    Serial.println("OTA: Downloading and writing firmware (verifying signature before activation)...");

    ArduinoOtaHttpTransport http;
    ArduinoOtaUpdateSink update;
    MbedTlsOtaSha256 sha256;
    ArduinoOtaSignatureVerifier verifier;
    DisplayOtaProgressReporter progress(_display);
    EspRestart restart;
    OtaUpdater updater(http, update, sha256, verifier, progress, restart);

    OtaUpdater::Result result = updater.perform(std::string(url.c_str()));
    if (result != OtaUpdater::Result::Success) {
        Serial.printf("OTA: Transaction failed (%u)%s\n",
            static_cast<unsigned>(result), updater.updateError());
    } else {
        Serial.println("OTA: Signature verified, update successful, restarting...");
    }
}

void BLEConfigInterface::_advanceScanStateMachine() {
    switch (_scanPhase) {
    case ScanPhase::IDLE:
        if (_scanRequested) {
            _scanRequested = false;
            _pScanState->setValue("scanning");
            _pScanState->notify();
            _scanPhase = ScanPhase::REQUESTED;
            Serial.println("BLE Scan: IDLE -> REQUESTED");
        }
        break;

    case ScanPhase::REQUESTED:
        _connectivity.startAsyncScan();
        _scanPhase = ScanPhase::SCANNING;
        Serial.println("BLE Scan: REQUESTED -> SCANNING");
        break;

    case ScanPhase::SCANNING: {
        int result = _connectivity.checkScanResults();
        if (result >= 0) {
            _encodeScanResults(result);
            _scanDeliveryOffset = 0;
            _lastChunkMs = 0;
            _scanPhase = ScanPhase::DELIVERING;
            Serial.println("BLE Scan: SCANNING -> DELIVERING (" + String(_scanBufferLen) + " bytes)");
        }
        // -1 = still in progress, -2 = no scan (shouldn't happen here)
        break;
    }

    case ScanPhase::DELIVERING:
        if (_scanBufferLen == 0 || _scanDeliveryOffset >= _scanBufferLen) {
            _scanPhase = ScanPhase::COMPLETE;
        } else {
            _deliverNextChunk();
        }
        break;

    case ScanPhase::COMPLETE:
        _pScanState->setValue("scan-end");
        _pScanState->notify();
        _scanPhase = ScanPhase::IDLE;
        Serial.println("BLE Scan: COMPLETE -> IDLE");
        break;
    }
}

void BLEConfigInterface::_encodeScanResults(int networkCount) {
    size_t count = static_cast<size_t>(std::max(networkCount, 0));
    count = std::min(count, WifiScanEncoding::kMaxNetworks);

    WifiScanEncoding::ScanNetwork networks[WifiScanEncoding::kMaxNetworks];
    for (size_t i = 0; i < count; i++) {
        String ssid = WiFi.SSID(i);
        if (ssid.length() > WifiScanEncoding::kMaxSsidLength) {
            ssid = ssid.substring(0, WifiScanEncoding::kMaxSsidLength);
        }
        networks[i].ssid = std::string(ssid.c_str());
        networks[i].rssi = static_cast<int8_t>(WiFi.RSSI(i));
        networks[i].authMode =
            static_cast<WifiCredentialLogic::ApAuthMode>(WiFi.encryptionType(i));
    }

    _scanBufferLen = WifiScanEncoding::encode(networks, count, _scanBuffer);
}

void BLEConfigInterface::_deliverNextChunk() {
    uint32_t now = millis();
    if (now - _lastChunkMs < CHUNK_INTERVAL_MS) return;

    uint16_t remaining = _scanBufferLen - _scanDeliveryOffset;
    uint16_t bytesToSend = min((uint16_t)CHUNK_SIZE, remaining);

    _pScanList->setValue(_scanBuffer + _scanDeliveryOffset, bytesToSend);
    _pScanList->notify();

    _scanDeliveryOffset += bytesToSend;
    _lastChunkMs = now;
}

void BLEConfigInterface::_handleAdvertisingRestart() {
    if (!_clientConnected && _wasConnected) {
        // Client just disconnected — restart advertising
        delay(500);  // brief settle
        _refreshAdvertisingName(false);
        _pServer->startAdvertising();
        Serial.println("BLE: Client disconnected, restarting advertising");
    }
    _wasConnected = _clientConnected;
}

void BLEConfigInterface::_refreshAdvertisingName(bool restartAdvertising) {
    // setDeviceName updates GAP's local name immediately. The scan response is
    // refreshed explicitly because Arduino-ESP32 caches its raw payload.
    const esp_err_t nameResult = esp_ble_gap_set_device_name(_deviceName.c_str());
    if (nameResult != ESP_OK) {
        Serial.printf("BLE: Could not update GAP device name: %s\n",
            esp_err_to_name(nameResult));
    }

    BLEAdvertising* advertising = BLEDevice::getAdvertising();
    if (advertising == nullptr) return;
    BLEAdvertisementData scanResponseData;
    scanResponseData.setName(_deviceName.c_str());
    advertising->setScanResponseData(scanResponseData);
    if (restartAdvertising && !_clientConnected) {
        advertising->stop();
        advertising->start();
        Serial.println("BLE: Advertising restarted with updated device name");
    } else if (_clientConnected) {
        Serial.println("BLE: Updated name will advertise after the current client disconnects");
    }
}

void BLEConfigInterface::_syncConfState() {
    uint8_t current = static_cast<uint8_t>(_connectivity.getState());
    if (current != _lastConfState) {
        _lastConfState = current;
        const char* stateStr = (current >= static_cast<uint8_t>(ConnectivityState::CONNECTED_NO_TIME))
            ? "connected"
            : "not_connected";
        _pConfState->setValue(stateStr);
        _pConfState->notify();
    }
}
