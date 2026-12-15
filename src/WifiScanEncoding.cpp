#include "WifiScanEncoding.h"

#include <algorithm>

namespace WifiScanEncoding {

size_t encode(const ScanNetwork* networks, size_t count, uint8_t* buffer) {
    size_t n = std::min(count, kMaxNetworks);
    size_t offset = 0;

    for (size_t i = 0; i < n; i++) {
        const std::string& ssid = networks[i].ssid;
        size_t ssidLen = std::min(ssid.size(), kMaxSsidLength);

        buffer[offset++] = static_cast<uint8_t>(ssidLen);
        for (size_t j = 0; j < ssidLen; j++) {
            buffer[offset++] = static_cast<uint8_t>(ssid[j]);
        }
        for (size_t j = ssidLen; j < kMaxSsidLength; j++) {
            buffer[offset++] = 0x00;
        }
        buffer[offset++] = static_cast<uint8_t>(networks[i].rssi);
    }

    for (size_t i = 0; i < n; i++) {
        buffer[offset++] = static_cast<uint8_t>(networks[i].authMode);
    }

    return offset;
}

} // namespace WifiScanEncoding
