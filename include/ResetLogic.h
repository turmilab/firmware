#pragma once

#include <cstddef>
#include <cstdint>

namespace ResetLogic {

constexpr const char* kWifiResetCommand = "reset-wifi";
constexpr const char* kFactoryResetCommand = "factory-reset";

constexpr const char* kWifiResetOkStatus = "reset-ok";
constexpr const char* kWifiResetFailStorageStatus = "reset-fail:storage";
constexpr const char* kFactoryResetOkStatus = "factory-reset-ok";
constexpr const char* kFactoryResetFailStorageStatus = "factory-reset-fail:storage";

enum class Command : uint8_t {
    None,
    WifiReset,
    FactoryReset,
};

// Parses a raw write to CONF_WIFI_RESET_UUID. Requires an exact byte match;
// embedded NULs, trailing whitespace, or unknown strings return Command::None.
Command parseCommand(const uint8_t* data, size_t len);

class IResetActions {
public:
    virtual ~IResetActions() = default;

    // Clears staged and persisted WiFi credentials ("credentials" and
    // "nvs.net80211") and disconnects WiFi. Returns false on NVS storage error.
    virtual bool clearWifiCredentials() = 0;

    // Clears the "device" NVS namespace and restores the live device name
    // (GAP, GATT, and scan response) to the default "Turmi".
    virtual bool resetDeviceName() = 0;

    // Clears the "schedule" and "separator" NVS namespaces and restores
    // display settings and their GATT values to defaults.
    virtual bool resetDisplaySettings() = 0;

    // Clears the "pair_keys" NVS namespace (forward-compatible for TUF-14).
    virtual bool clearPairKeys() = 0;

    // Removes all persisted Bluedroid BLE bonds.
    virtual void removeAllBleBonds() = 0;

    // Notifies the client on CONF_WIFI_RESET_UUID.
    virtual void notifyStatus(const char* status) = 0;

    // Allows the GATT notification to leave the radio before bond removal or
    // disconnect tears down the encrypted link.
    virtual void waitForNotifyDelivery() = 0;

    // Disconnects the active BLE peer so advertising restarts with "Turmi",
    // or restarts advertising directly when no peer is connected.
    virtual void disconnectBleClient() = 0;
};

// Executes a parsed reset command. Never touches gatt_cache/version.
// Returns true when the command completed without storage errors.
bool execute(Command command, IResetActions& actions);

} // namespace ResetLogic
