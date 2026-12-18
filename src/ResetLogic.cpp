#include "ResetLogic.h"

#include <cstring>

namespace ResetLogic {

namespace {

bool matchesExact(const uint8_t* data, size_t len, const char* expected) {
    if (data == nullptr) return false;
    const size_t expectedLen = std::strlen(expected);
    return len == expectedLen && std::memcmp(data, expected, expectedLen) == 0;
}

} // namespace

Command parseCommand(const uint8_t* data, size_t len) {
    if (matchesExact(data, len, kWifiResetCommand)) {
        return Command::WifiReset;
    }
    if (matchesExact(data, len, kFactoryResetCommand)) {
        return Command::FactoryReset;
    }
    return Command::None;
}

bool execute(Command command, IResetActions& actions) {
    switch (command) {
    case Command::WifiReset: {
        const bool ok = actions.clearWifiCredentials();
        actions.notifyStatus(ok ? kWifiResetOkStatus : kWifiResetFailStorageStatus);
        return ok;
    }

    case Command::FactoryReset: {
        // Attempt every namespace erase without short-circuiting so a single
        // storage error does not leave other secrets behind.
        const bool wifiOk = actions.clearWifiCredentials();
        const bool deviceOk = actions.resetDeviceName();
        const bool displayOk = actions.resetDisplaySettings();
        const bool pairKeysOk = actions.clearPairKeys();
        if (!(wifiOk && deviceOk && displayOk && pairKeysOk)) {
            actions.notifyStatus(kFactoryResetFailStorageStatus);
            return false;
        }

        // Notify before removing bonds: Bluedroid's BTA_DmRemoveDevice can
        // drop an active encrypted ACL link, which would swallow the notify.
        actions.notifyStatus(kFactoryResetOkStatus);
        actions.waitForNotifyDelivery();
        actions.removeAllBleBonds();
        actions.disconnectBleClient();
        return true;
    }

    case Command::None:
    default:
        return false;
    }
}

} // namespace ResetLogic
