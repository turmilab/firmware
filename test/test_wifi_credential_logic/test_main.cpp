// Host-side unit tests for WifiCredentialLogic (stage 1 of the WiFi
// credential security plan: persist only the derived WPA2 PSK, never the
// plaintext passphrase). Run with `pio test -e native`.
//
// The PBKDF2 test vectors are IEEE 802.11i Annex H.4 ("password"/"IEEE") and
// a second one independently computed with Python's hashlib.pbkdf2_hmac
// (ssid "ThisIsASSID", passphrase "ThisIsAPassword") so this suite does not
// rely on a single memorized value.
#include <unity.h>

#include "WifiCredentialLogic.h"
#include "WifiCredentialStore.h"

#include <map>
#include <string>
#include <vector>

using WifiCredentialLogic::CredentialFormat;

namespace {

// In-memory IWifiCredentialStore for the migration tests below: no NVS, no
// Arduino, just plain fields plus call tracking so a test can assert which
// destructive operations did or did not happen.
class FakeWifiCredentialStore : public IWifiCredentialStore {
public:
    std::string ssid;
    std::string password;
    bool passwordPresent = false;
    bool pskPresent = false;
    std::string storedPsk;

    bool removePasswordCalled = false;
    bool commitCalled = false;

    bool hasPassword() const override { return passwordPresent; }
    bool hasPsk() const override { return pskPresent; }
    std::string getSsid() const override { return ssid; }
    std::string getPassword() const override { return password; }

    void putPsk(const std::string& pskHex) override {
        storedPsk = pskHex;
        pskPresent = true;
    }
    void removePassword() override {
        removePasswordCalled = true;
        passwordPresent = false;
    }
    void commit() override { commitCalled = true; }
};

} // namespace

void test_classify_exact_64_lowercase_hex_is_raw_psk(void) {
    const std::string psk(64, 'a');
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::RawPsk),
                          static_cast<int>(WifiCredentialLogic::classify(psk)));
}

void test_classify_64_chars_but_not_all_hex_is_invalid(void) {
    std::string notHex(64, 'a');
    notHex[0] = 'g'; // outside [0-9a-f]
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Invalid),
                          static_cast<int>(WifiCredentialLogic::classify(notHex)));

    std::string upperHex(64, 'A'); // uppercase hex does not count as the raw-PSK format
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Invalid),
                          static_cast<int>(WifiCredentialLogic::classify(upperHex)));
}

void test_classify_8_to_63_chars_is_passphrase_regardless_of_content(void) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Passphrase),
                          static_cast<int>(WifiCredentialLogic::classify(std::string(8, 'x'))));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Passphrase),
                          static_cast<int>(WifiCredentialLogic::classify(std::string(63, 'x'))));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Passphrase),
                          static_cast<int>(WifiCredentialLogic::classify("sp@ce! ok?"))); // arbitrary printable ASCII
}

void test_classify_out_of_range_lengths_are_invalid(void) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Invalid),
                          static_cast<int>(WifiCredentialLogic::classify(std::string(7, 'x'))));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Invalid),
                          static_cast<int>(WifiCredentialLogic::classify("")));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(CredentialFormat::Invalid),
                          static_cast<int>(WifiCredentialLogic::classify(std::string(65, 'x'))));
}

void test_pbkdf2_matches_ieee_802_11i_annex_h_vector(void) {
    std::string pskHex;
    TEST_ASSERT_TRUE(WifiCredentialLogic::derivePskHex("password", "IEEE", pskHex));
    TEST_ASSERT_EQUAL_STRING(
        "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", pskHex.c_str());
}

void test_pbkdf2_matches_second_independently_computed_vector(void) {
    std::string pskHex;
    TEST_ASSERT_TRUE(WifiCredentialLogic::derivePskHex("ThisIsAPassword", "ThisIsASSID", pskHex));
    TEST_ASSERT_EQUAL_STRING(
        "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af", pskHex.c_str());
}

void test_resolve_passes_raw_psk_through_unchanged(void) {
    const std::string psk(64, 'f');
    std::string resolved;
    TEST_ASSERT_TRUE(WifiCredentialLogic::resolvePskHex(psk, "AnySsid", resolved));
    TEST_ASSERT_EQUAL_STRING(psk.c_str(), resolved.c_str());
}

void test_resolve_derives_from_passphrase(void) {
    std::string resolved;
    TEST_ASSERT_TRUE(WifiCredentialLogic::resolvePskHex("password", "IEEE", resolved));
    TEST_ASSERT_EQUAL_STRING(
        "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", resolved.c_str());
}

void test_resolve_rejects_invalid_format(void) {
    std::string resolved;
    TEST_ASSERT_FALSE(WifiCredentialLogic::resolvePskHex("short", "IEEE", resolved));
    TEST_ASSERT_FALSE(WifiCredentialLogic::resolvePskHex(std::string(64, 'z'), "IEEE", resolved));
}

void test_migration_noop_when_no_credentials_stored(void) {
    FakeWifiCredentialStore store;
    TEST_ASSERT_TRUE(WifiCredentialLogic::migrateIfNeeded(store));
    TEST_ASSERT_FALSE(store.pskPresent);
    TEST_ASSERT_FALSE(store.removePasswordCalled);
    TEST_ASSERT_FALSE(store.commitCalled);
}

void test_migration_noop_when_already_migrated(void) {
    FakeWifiCredentialStore store;
    store.ssid = "home";
    store.passwordPresent = true;
    store.password = "legacy-plaintext";
    store.pskPresent = true; // already migrated
    store.storedPsk = std::string(64, '1');

    TEST_ASSERT_TRUE(WifiCredentialLogic::migrateIfNeeded(store));
    TEST_ASSERT_EQUAL_STRING(std::string(64, '1').c_str(), store.storedPsk.c_str());
    TEST_ASSERT_FALSE(store.removePasswordCalled); // legacy key left alone, not re-touched
    TEST_ASSERT_FALSE(store.commitCalled);
}

void test_migration_derives_psk_from_legacy_passphrase_and_erases_it(void) {
    FakeWifiCredentialStore store;
    store.ssid = "IEEE";
    store.passwordPresent = true;
    store.password = "password";

    TEST_ASSERT_TRUE(WifiCredentialLogic::migrateIfNeeded(store));
    TEST_ASSERT_TRUE(store.pskPresent);
    TEST_ASSERT_EQUAL_STRING(
        "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", store.storedPsk.c_str());
    TEST_ASSERT_TRUE(store.removePasswordCalled);
    TEST_ASSERT_FALSE(store.passwordPresent);
    TEST_ASSERT_TRUE(store.commitCalled);
}

void test_migration_passes_through_a_legacy_raw_psk_unchanged(void) {
    FakeWifiCredentialStore store;
    store.ssid = "home";
    store.passwordPresent = true;
    store.password = std::string(64, 'c');

    TEST_ASSERT_TRUE(WifiCredentialLogic::migrateIfNeeded(store));
    TEST_ASSERT_EQUAL_STRING(std::string(64, 'c').c_str(), store.storedPsk.c_str());
    TEST_ASSERT_TRUE(store.removePasswordCalled);
    TEST_ASSERT_TRUE(store.commitCalled);
}

void test_migration_leaves_password_in_place_when_ssid_missing(void) {
    FakeWifiCredentialStore store;
    store.passwordPresent = true;
    store.password = "password";
    // ssid left empty

    TEST_ASSERT_FALSE(WifiCredentialLogic::migrateIfNeeded(store));
    TEST_ASSERT_FALSE(store.pskPresent);
    TEST_ASSERT_TRUE(store.passwordPresent); // retried on next boot
    TEST_ASSERT_FALSE(store.removePasswordCalled);
    TEST_ASSERT_FALSE(store.commitCalled);
}

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_classify_exact_64_lowercase_hex_is_raw_psk);
    RUN_TEST(test_classify_64_chars_but_not_all_hex_is_invalid);
    RUN_TEST(test_classify_8_to_63_chars_is_passphrase_regardless_of_content);
    RUN_TEST(test_classify_out_of_range_lengths_are_invalid);
    RUN_TEST(test_pbkdf2_matches_ieee_802_11i_annex_h_vector);
    RUN_TEST(test_pbkdf2_matches_second_independently_computed_vector);
    RUN_TEST(test_resolve_passes_raw_psk_through_unchanged);
    RUN_TEST(test_resolve_derives_from_passphrase);
    RUN_TEST(test_resolve_rejects_invalid_format);
    RUN_TEST(test_migration_noop_when_no_credentials_stored);
    RUN_TEST(test_migration_noop_when_already_migrated);
    RUN_TEST(test_migration_derives_psk_from_legacy_passphrase_and_erases_it);
    RUN_TEST(test_migration_passes_through_a_legacy_raw_psk_unchanged);
    RUN_TEST(test_migration_leaves_password_in_place_when_ssid_missing);
    return UNITY_END();
}
