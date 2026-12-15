#include <unity.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "WifiCredentialLogic.h"
#include "WifiScanEncoding.h"

using WifiCredentialLogic::ApAuthMode;
using WifiScanEncoding::encode;
using WifiScanEncoding::kMaxBufferLength;
using WifiScanEncoding::kMaxNetworks;
using WifiScanEncoding::kMaxSsidLength;
using WifiScanEncoding::kRecordSize;
using WifiScanEncoding::ScanNetwork;

namespace {

void test_single_network_record_layout_matches_pre_auth_mode_wire_format(void) {
    ScanNetwork networks[1] = {{"Home", -42, ApAuthMode::Wpa2Psk}};
    uint8_t buffer[kMaxBufferLength] = {0};

    size_t written = encode(networks, 1, buffer);

    // Record: length byte, SSID, zero padding, RSSI, matching the layout
    // existing (pre-auth-mode) clients parse.
    TEST_ASSERT_EQUAL_UINT16(kRecordSize + 1, written);
    TEST_ASSERT_EQUAL_UINT8(4, buffer[0]);
    TEST_ASSERT_EQUAL_UINT8('H', buffer[1]);
    TEST_ASSERT_EQUAL_UINT8('o', buffer[2]);
    TEST_ASSERT_EQUAL_UINT8('m', buffer[3]);
    TEST_ASSERT_EQUAL_UINT8('e', buffer[4]);
    for (size_t i = 5; i < 1 + kMaxSsidLength; i++) {
        TEST_ASSERT_EQUAL_UINT8(0x00, buffer[i]);
    }
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(static_cast<int8_t>(-42)), buffer[kRecordSize - 1]);

    // Additive trailing auth-mode byte, appended after every fixed-size
    // record.
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ApAuthMode::Wpa2Psk), buffer[kRecordSize]);
}

void test_multiple_networks_keep_fixed_size_records_then_trailing_auth_block(void) {
    ScanNetwork networks[3] = {
        {"Open", -50, ApAuthMode::Open},
        {"Secure", -60, ApAuthMode::Wpa2Psk},
        {"Transition", -70, ApAuthMode::Wpa2Wpa3Psk},
    };
    uint8_t buffer[kMaxBufferLength] = {0};

    size_t written = encode(networks, 3, buffer);

    TEST_ASSERT_EQUAL_UINT16(kRecordSize * 3 + 3, written);

    // An old client that only consumes complete kRecordSize-byte records
    // still finds the records at the same offsets as before.
    TEST_ASSERT_EQUAL_UINT8(4, buffer[0 * kRecordSize]);
    TEST_ASSERT_EQUAL_UINT8(6, buffer[1 * kRecordSize]);
    TEST_ASSERT_EQUAL_UINT8(10, buffer[2 * kRecordSize]);

    // Trailing auth-mode bytes, one per network, same order, after the
    // records block.
    size_t trailerStart = kRecordSize * 3;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ApAuthMode::Open), buffer[trailerStart + 0]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ApAuthMode::Wpa2Psk), buffer[trailerStart + 1]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ApAuthMode::Wpa2Wpa3Psk), buffer[trailerStart + 2]);
}

void test_ssid_longer_than_max_is_truncated(void) {
    std::string longSsid(kMaxSsidLength + 5, 'x');
    ScanNetwork networks[1] = {{longSsid, -30, ApAuthMode::Wep}};
    uint8_t buffer[kMaxBufferLength] = {0};

    size_t written = encode(networks, 1, buffer);

    TEST_ASSERT_EQUAL_UINT16(kRecordSize + 1, written);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(kMaxSsidLength), buffer[0]);
    for (size_t i = 0; i < kMaxSsidLength; i++) {
        TEST_ASSERT_EQUAL_UINT8('x', buffer[1 + i]);
    }
}

void test_network_count_above_cap_is_dropped(void) {
    ScanNetwork networks[kMaxNetworks + 2];
    for (size_t i = 0; i < kMaxNetworks + 2; i++) {
        networks[i] = {"n", static_cast<int8_t>(-i), ApAuthMode::Open};
    }
    uint8_t buffer[kMaxBufferLength] = {0};

    size_t written = encode(networks, kMaxNetworks + 2, buffer);

    TEST_ASSERT_EQUAL_UINT16(kRecordSize * kMaxNetworks + kMaxNetworks, written);
}

void test_zero_networks_encodes_nothing(void) {
    uint8_t buffer[kMaxBufferLength] = {0};
    size_t written = encode(nullptr, 0, buffer);
    TEST_ASSERT_EQUAL_UINT16(0, written);
}

} // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_single_network_record_layout_matches_pre_auth_mode_wire_format);
    RUN_TEST(test_multiple_networks_keep_fixed_size_records_then_trailing_auth_block);
    RUN_TEST(test_ssid_longer_than_max_is_truncated);
    RUN_TEST(test_network_count_above_cap_is_dropped);
    RUN_TEST(test_zero_networks_encodes_nothing);
    return UNITY_END();
}
