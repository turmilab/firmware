#pragma once

#include "WifiCredentialLogic.h"

#include <cstddef>
#include <cstdint>
#include <string>

// Encodes WiFi scan results for BLEConfigInterface's scanList characteristic.
// Pure function, no Arduino/ESP-IDF dependency - host-testable, see
// test/test_wifi_scan_encoding.
//
// Wire format. The first kRecordSize * count bytes are one fixed-size record
// per network, in scan order, unchanged from the pre-auth-mode firmware:
//   byte 0:      SSID length in bytes (0..kMaxSsidLength; the SSID is
//                truncated to kMaxSsidLength if longer)
//   bytes 1..20: SSID bytes, zero-padded to kMaxSsidLength
//   byte 21:     RSSI, the signed dBm value cast to uint8_t
// That block is followed, additively, by one trailing byte per network, same
// order, holding the network's WifiCredentialLogic::ApAuthMode numeric value
// (see that enum, mirrored from ESP-IDF's wifi_auth_mode_t, for the mapping).
// A client that parses only complete kRecordSize-byte records and stops once
// fewer than kRecordSize bytes remain - the shape required to parse the
// pre-auth-mode payload, which carried no explicit network count - reads
// exactly the same SSID/RSSI data as before and leaves this trailing block
// unconsumed, so existing clients keep working unmodified.
namespace WifiScanEncoding {

constexpr size_t kMaxSsidLength = 20;
constexpr size_t kMaxNetworks = 20;
constexpr size_t kRecordSize = 1 + kMaxSsidLength + 1; // length + SSID + RSSI
constexpr size_t kMaxBufferLength = kRecordSize * kMaxNetworks + kMaxNetworks;

struct ScanNetwork {
    std::string ssid;
    int8_t rssi;
    WifiCredentialLogic::ApAuthMode authMode;
};

// Encodes up to kMaxNetworks of `networks` (any further entries are dropped,
// matching the existing 20-network cap) into `buffer`, which must be at
// least kMaxBufferLength bytes. Returns the number of bytes written.
size_t encode(const ScanNetwork* networks, size_t count, uint8_t* buffer);

} // namespace WifiScanEncoding
