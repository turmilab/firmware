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

#include <cstring>
#include <map>
#include <set>
#include <string>

using WifiCredentialLogic::ApAuthMode;
using WifiCredentialLogic::Credential;
using WifiCredentialLogic::CredentialFormat;
using WifiCredentialLogic::LoadedCredential;
using WifiCredentialLogic::ScanVerdict;

namespace {

const char* const kIeeePsk = "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e";

// In-memory IWifiCredentialStore: no NVS, no Arduino. Keys listed in
// failingWrites behave like an NVS write that does not succeed.
class FakeWifiCredentialStore : public IWifiCredentialStore {
public:
    std::map<CredentialKey, std::string> values;
    std::set<CredentialKey> failingWrites;
    int writes = 0;

    bool has(CredentialKey key) const override { return values.count(key) != 0; }
    std::string get(CredentialKey key) const override {
        return has(key) ? values.at(key) : std::string();
    }
    bool put(CredentialKey key, const std::string& value) override {
        if (failingWrites.count(key)) return false;
        ++writes;
        values[key] = value;
        return true;
    }
    void remove(CredentialKey key) override {
        writes += static_cast<int>(values.erase(key));
    }

    // What the pre-PSK firmware writes
    void putLegacy(const std::string& ssid, const std::string& password) {
        values[CredentialKey::Ssid] = ssid;
        values[CredentialKey::Password] = password;
    }
};

// Boots the device with `store` and finishes the migration scan, if any.
Credential boot(FakeWifiCredentialStore& store, ScanVerdict verdict) {
    const LoadedCredential loaded = WifiCredentialLogic::load(store);
    return loaded.needsScan ? WifiCredentialLogic::migrate(store, verdict) : loaded.credential;
}

// Confirmed state: the PSK connected at least once, so the legacy password
// is gone (see confirmConnected()).
void assertOnlyPskStored(const FakeWifiCredentialStore& store, const std::string& ssid, const std::string& psk) {
    TEST_ASSERT_FALSE(store.has(CredentialKey::Password));
    TEST_ASSERT_EQUAL_STRING(psk.c_str(), store.get(CredentialKey::Psk).c_str());
    TEST_ASSERT_EQUAL_STRING(ssid.c_str(), store.get(CredentialKey::PskSsid).c_str());
    TEST_ASSERT_EQUAL_STRING(ssid.c_str(), store.get(CredentialKey::Ssid).c_str());
}

// Pending state: a PSK was derived and stored, but a connection with it has
// not been confirmed yet, so the legacy password is deliberately still kept
// as the fallback (see WifiCredentialLogic.h / confirmConnected()).
void assertPendingPsk(const FakeWifiCredentialStore& store, const Credential& credential,
                      const std::string& ssid, const std::string& psk, const std::string& password) {
    TEST_ASSERT_EQUAL_STRING(ssid.c_str(), credential.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING(psk.c_str(), credential.secret.c_str());
    TEST_ASSERT_EQUAL_STRING(password.c_str(), credential.fallback.c_str());
    TEST_ASSERT_EQUAL_STRING(password.c_str(), store.get(CredentialKey::Password).c_str());
    TEST_ASSERT_EQUAL_STRING(psk.c_str(), store.get(CredentialKey::Psk).c_str());
    TEST_ASSERT_EQUAL_STRING(ssid.c_str(), store.get(CredentialKey::PskSsid).c_str());
    TEST_ASSERT_EQUAL_STRING(ssid.c_str(), store.get(CredentialKey::Ssid).c_str());
}

void assertConnectsWith(const Credential& credential, const std::string& ssid, const std::string& secret) {
    TEST_ASSERT_EQUAL_STRING(ssid.c_str(), credential.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING(secret.c_str(), credential.secret.c_str());
}

void assertFormat(CredentialFormat expected, const std::string& value) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(expected),
                          static_cast<int>(WifiCredentialLogic::classify(value)));
}

} // namespace

void test_classify_64_hex_in_either_case_is_raw_psk(void) {
    assertFormat(CredentialFormat::RawPsk, std::string(64, 'a'));
    assertFormat(CredentialFormat::RawPsk, std::string(64, 'A'));
}

void test_classify_values_that_can_never_connect_are_invalid(void) {
    std::string notHex(64, 'a');
    notHex[0] = 'g';
    assertFormat(CredentialFormat::Invalid, notHex);
    assertFormat(CredentialFormat::Invalid, std::string(65, 'x'));
}

void test_classify_8_to_63_chars_is_passphrase_regardless_of_content(void) {
    assertFormat(CredentialFormat::Passphrase, std::string(8, 'x'));
    assertFormat(CredentialFormat::Passphrase, std::string(63, 'x'));
    assertFormat(CredentialFormat::Passphrase, "sp@ce! ok?");
}

void test_classify_short_values_are_unconvertible(void) {
    assertFormat(CredentialFormat::Unconvertible, "");
    assertFormat(CredentialFormat::Unconvertible, "abcde");
    assertFormat(CredentialFormat::Unconvertible, std::string(7, 'x'));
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

void test_resolve_lowercases_a_raw_psk(void) {
    std::string resolved;
    TEST_ASSERT_TRUE(WifiCredentialLogic::resolvePskHex(std::string(64, 'F'), "AnySsid", resolved));
    TEST_ASSERT_EQUAL_STRING(std::string(64, 'f').c_str(), resolved.c_str());
}

void test_resolve_derives_from_passphrase(void) {
    std::string resolved;
    TEST_ASSERT_TRUE(WifiCredentialLogic::resolvePskHex("password", "IEEE", resolved));
    TEST_ASSERT_EQUAL_STRING(kIeeePsk, resolved.c_str());
}

void test_resolve_rejects_unconvertible_and_invalid_values(void) {
    std::string resolved;
    TEST_ASSERT_FALSE(WifiCredentialLogic::resolvePskHex("short", "IEEE", resolved));
    TEST_ASSERT_FALSE(WifiCredentialLogic::resolvePskHex(std::string(64, 'z'), "IEEE", resolved));
}

void test_auth_mode_decides_which_form_is_stored(void) {
    const struct {
        ApAuthMode mode;
        ScanVerdict verdict;
    } cases[] = {
        {ApAuthMode::Open, ScanVerdict::Unsupported},
        {ApAuthMode::Wep, ScanVerdict::Unsupported},
        {ApAuthMode::WpaPsk, ScanVerdict::Unsupported},
        {ApAuthMode::Wpa2Psk, ScanVerdict::PskCapable},
        {ApAuthMode::WpaWpa2Psk, ScanVerdict::PskCapable},
        {ApAuthMode::Wpa2Enterprise, ScanVerdict::Unsupported},
        {ApAuthMode::Wpa3Psk, ScanVerdict::SaeOnly},
        {ApAuthMode::Wpa2Wpa3Psk, ScanVerdict::PskCapable},
    };
    for (const auto& c : cases) {
        TEST_ASSERT_EQUAL_INT(static_cast<int>(c.verdict),
            static_cast<int>(WifiCredentialLogic::addAccessPoint(ScanVerdict::NotFound, c.mode)));
    }
}

void test_a_wpa3_only_access_point_wins_over_others_with_the_same_ssid(void) {
    ScanVerdict verdict = WifiCredentialLogic::addAccessPoint(ScanVerdict::NotFound, ApAuthMode::Wpa3Psk);
    verdict = WifiCredentialLogic::addAccessPoint(verdict, ApAuthMode::Wpa2Psk);
    verdict = WifiCredentialLogic::addAccessPoint(verdict, ApAuthMode::Open);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(ScanVerdict::SaeOnly), static_cast<int>(verdict));
}

void test_only_a_raw_psk_in_the_sta_password_field_requires_pmf_disabled(void) {
    uint8_t field[64];
    std::memset(field, 'a', sizeof(field));
    TEST_ASSERT_TRUE(WifiCredentialLogic::requiresPmfDisabled(field, sizeof(field)));

    for (const std::string& password : {std::string(), std::string("password"), std::string(63, 'a')}) {
        std::memset(field, 0, sizeof(field));
        std::memcpy(field, password.data(), password.size());
        TEST_ASSERT_FALSE(WifiCredentialLogic::requiresPmfDisabled(field, sizeof(field)));
    }
}

void test_boot_without_credentials_writes_nothing(void) {
    FakeWifiCredentialStore store;
    const LoadedCredential loaded = WifiCredentialLogic::load(store);
    TEST_ASSERT_TRUE(loaded.credential.ssid.empty());
    TEST_ASSERT_FALSE(loaded.needsScan);
    TEST_ASSERT_EQUAL_INT(0, store.writes);
}

void test_migration_derives_a_psk_but_keeps_the_password_until_confirmed(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("IEEE", "password");

    const Credential migrated = boot(store, ScanVerdict::PskCapable);
    assertPendingPsk(store, migrated, "IEEE", kIeeePsk, "password");

    TEST_ASSERT_TRUE(WifiCredentialLogic::confirmConnected(store, "IEEE", kIeeePsk));
    assertOnlyPskStored(store, "IEEE", kIeeePsk);
    assertConnectsWith(boot(store, ScanVerdict::NotFound), "IEEE", kIeeePsk);
}

void test_migration_stores_a_legacy_raw_psk_of_either_case_pending_confirmation(void) {
    for (const char c : {'c', 'C'}) {
        FakeWifiCredentialStore store;
        store.putLegacy("home", std::string(64, c));

        const Credential migrated = boot(store, ScanVerdict::PskCapable);
        assertPendingPsk(store, migrated, "home", std::string(64, 'c'), std::string(64, c));
    }
}

void test_migration_leaves_storage_untouched_and_retries_when_ssid_not_found(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("IEEE", "password");

    assertConnectsWith(boot(store, ScanVerdict::NotFound), "IEEE", "password");
    TEST_ASSERT_EQUAL_INT(0, store.writes);
    TEST_ASSERT_TRUE(WifiCredentialLogic::load(store).needsScan);

    const Credential migrated = boot(store, ScanVerdict::PskCapable);
    assertPendingPsk(store, migrated, "IEEE", kIeeePsk, "password");
}

void test_wpa3_only_network_keeps_the_passphrase_and_is_rescanned_each_boot(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("IEEE", "password");

    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT_TRUE(WifiCredentialLogic::load(store).needsScan);
        assertConnectsWith(boot(store, ScanVerdict::SaeOnly), "IEEE", "password");
        TEST_ASSERT_EQUAL_STRING("password", store.get(CredentialKey::Password).c_str());
        TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
    }
}

void test_a_network_that_becomes_psk_capable_is_migrated_on_a_later_boot(void) {
    for (const ScanVerdict earlier : {ScanVerdict::SaeOnly, ScanVerdict::Unsupported}) {
        FakeWifiCredentialStore migratedStore;
        migratedStore.putLegacy("IEEE", "password");
        boot(migratedStore, earlier);

        FakeWifiCredentialStore provisionedStore;
        WifiCredentialLogic::persist(provisionedStore, "IEEE", "password", earlier);

        for (FakeWifiCredentialStore* store : {&migratedStore, &provisionedStore}) {
            const Credential migrated = boot(*store, ScanVerdict::PskCapable);
            assertPendingPsk(*store, migrated, "IEEE", kIeeePsk, "password");
        }
    }
}

void test_open_and_short_wep_credentials_are_used_as_stored_without_scanning(void) {
    for (const char* password : {"", "abcde"}) {
        FakeWifiCredentialStore store;
        store.putLegacy("cafe", password);

        const LoadedCredential loaded = WifiCredentialLogic::load(store);
        TEST_ASSERT_FALSE(loaded.needsScan);
        assertConnectsWith(loaded.credential, "cafe", password);
        TEST_ASSERT_EQUAL_INT(0, store.writes);
    }
}

void test_passphrase_shaped_wep_keys_are_kept_as_stored(void) {
    for (const char* password : {"abcdefghijklm", "0123456789", "0123456789abcdef0123456789"}) {
        FakeWifiCredentialStore store;
        store.putLegacy("old-router", password);

        assertConnectsWith(boot(store, ScanVerdict::Unsupported), "old-router", password);
        TEST_ASSERT_EQUAL_STRING(password, store.get(CredentialKey::Password).c_str());
        TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
        TEST_ASSERT_TRUE(WifiCredentialLogic::load(store).needsScan);
    }
}

void test_provisioning_an_open_network_replaces_a_stored_psk(void) {
    FakeWifiCredentialStore store;
    WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::PskCapable);

    WifiCredentialLogic::persist(store, "cafe", "", ScanVerdict::NotFound);

    TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
    assertConnectsWith(boot(store, ScanVerdict::NotFound), "cafe", "");
}

void test_provisioning_an_unseen_network_is_migrated_on_a_later_boot(void) {
    FakeWifiCredentialStore store;
    assertConnectsWith(
        WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::NotFound), "IEEE", "password");

    const Credential migrated = boot(store, ScanVerdict::PskCapable);
    assertPendingPsk(store, migrated, "IEEE", kIeeePsk, "password");
}

void test_switching_from_a_stored_psk_to_a_wpa3_network_keeps_only_the_passphrase(void) {
    FakeWifiCredentialStore store;
    WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::PskCapable);

    WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::SaeOnly);

    TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
    assertConnectsWith(boot(store, ScanVerdict::SaeOnly), "IEEE", "password");
    TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
}

void test_provisioning_a_raw_psk_for_a_wpa3_only_network_is_rejected(void) {
    FakeWifiCredentialStore store;
    WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::PskCapable);
    const auto stored = store.values;
    const int writes = store.writes;

    for (const char c : {'c', 'C'}) {
        assertConnectsWith(
            WifiCredentialLogic::persist(store, "wpa3-home", std::string(64, c), ScanVerdict::SaeOnly),
            "IEEE", kIeeePsk);
        TEST_ASSERT_TRUE(store.values == stored);
        TEST_ASSERT_EQUAL_INT(writes, store.writes);
    }
}

void test_rejected_raw_psk_leaves_an_unprovisioned_device_unprovisioned(void) {
    FakeWifiCredentialStore store;

    const Credential credential = WifiCredentialLogic::persist(
        store, "wpa3-home", std::string(64, 'c'), ScanVerdict::SaeOnly);

    TEST_ASSERT_TRUE(credential.ssid.empty());
    TEST_ASSERT_EQUAL_INT(0, store.writes);
}

void test_migration_leaves_a_raw_psk_untouched_on_a_wpa3_only_network(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("wpa3-home", std::string(64, 'C'));
    const auto stored = store.values;

    assertConnectsWith(boot(store, ScanVerdict::SaeOnly), "wpa3-home", std::string(64, 'C'));
    TEST_ASSERT_TRUE(store.values == stored);
    TEST_ASSERT_EQUAL_INT(0, store.writes);
}

void test_failed_psk_write_never_erases_the_password(void) {
    for (const CredentialKey failing : {CredentialKey::Psk, CredentialKey::PskSsid}) {
        FakeWifiCredentialStore store;
        store.putLegacy("IEEE", "password");
        store.failingWrites.insert(failing);

        assertConnectsWith(boot(store, ScanVerdict::PskCapable), "IEEE", "password");
        TEST_ASSERT_EQUAL_STRING("password", store.get(CredentialKey::Password).c_str());
        TEST_ASSERT_TRUE(WifiCredentialLogic::load(store).needsScan);
    }
}

// (a) a PSK was derived and stored, matching the still-present password, but
// no connection with it has been confirmed yet (e.g. power lost right after
// storing it) - this must survive a reboot as the pending state, not be
// treated as a leftover to clean up immediately.
void test_boot_with_a_matching_password_and_psk_stays_pending_until_confirmed(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("IEEE", "password");
    store.values[CredentialKey::Psk] = kIeeePsk;
    store.values[CredentialKey::PskSsid] = "IEEE";

    const LoadedCredential loaded = WifiCredentialLogic::load(store);

    TEST_ASSERT_FALSE(loaded.needsScan);
    assertPendingPsk(store, loaded.credential, "IEEE", kIeeePsk, "password");

    TEST_ASSERT_TRUE(WifiCredentialLogic::confirmConnected(store, "IEEE", kIeeePsk));
    assertOnlyPskStored(store, "IEEE", kIeeePsk);
}

void test_confirm_connected_keeps_the_password_when_the_fallback_connected_instead(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("IEEE", "password");
    store.values[CredentialKey::Psk] = kIeeePsk;
    store.values[CredentialKey::PskSsid] = "IEEE";

    // The PSK kept failing, so the fallback (the legacy password itself)
    // connected instead - migration is not confirmed, retry later.
    TEST_ASSERT_FALSE(WifiCredentialLogic::confirmConnected(store, "IEEE", "password"));
    TEST_ASSERT_EQUAL_STRING("password", store.get(CredentialKey::Password).c_str());
    TEST_ASSERT_EQUAL_STRING(kIeeePsk, store.get(CredentialKey::Psk).c_str());
}

void test_confirm_connected_is_a_no_op_without_a_pending_psk(void) {
    FakeWifiCredentialStore store;
    TEST_ASSERT_FALSE(WifiCredentialLogic::confirmConnected(store, "IEEE", "password"));

    store.putLegacy("IEEE", "password");
    TEST_ASSERT_FALSE(WifiCredentialLogic::confirmConnected(store, "IEEE", "password"));

    // A PSK for a different SSID must not confirm this one.
    store.values[CredentialKey::Psk] = kIeeePsk;
    store.values[CredentialKey::PskSsid] = "other-ssid";
    TEST_ASSERT_FALSE(WifiCredentialLogic::confirmConnected(store, "IEEE", kIeeePsk));
    TEST_ASSERT_TRUE(store.has(CredentialKey::Password));
}

// (b) migration fails, then the user provisions new credentials
void test_provisioning_after_a_failed_migration_keeps_the_new_password_pending(void) {
    FakeWifiCredentialStore store;
    store.putLegacy("old-home", "old-passphrase");
    boot(store, ScanVerdict::NotFound);

    const Credential provisioned =
        WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::PskCapable);

    // The new provisioning's own password is pending confirmation, same as
    // any fresh PSK derivation - nothing about the old, unrelated "old-home"
    // credential lingers under these single-slot keys.
    assertPendingPsk(store, provisioned, "IEEE", kIeeePsk, "password");

    TEST_ASSERT_TRUE(WifiCredentialLogic::confirmConnected(store, "IEEE", kIeeePsk));
    assertOnlyPskStored(store, "IEEE", kIeeePsk);
}

// (c) OTA downgrade writes new credentials, then re-upgrade
void test_reupgrade_prefers_downgrade_credentials_over_a_stale_psk(void) {
    for (const char* ssid : {"new-home", "old-home"}) {
        FakeWifiCredentialStore store;
        WifiCredentialLogic::persist(store, "old-home", "old-passphrase", ScanVerdict::PskCapable);
        store.putLegacy(ssid, "password");

        const LoadedCredential loaded = WifiCredentialLogic::load(store);
        TEST_ASSERT_TRUE(loaded.needsScan);
        TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
        assertConnectsWith(loaded.credential, ssid, "password");

        const Credential migrated = WifiCredentialLogic::migrate(store, ScanVerdict::PskCapable);
        std::string expected;
        TEST_ASSERT_TRUE(WifiCredentialLogic::derivePskHex("password", ssid, expected));
        assertPendingPsk(store, migrated, ssid, expected, "password");

        TEST_ASSERT_TRUE(WifiCredentialLogic::confirmConnected(store, ssid, expected));
        assertOnlyPskStored(store, ssid, expected);
    }
}

void test_wifi_reset_by_downgraded_firmware_drops_the_psk(void) {
    FakeWifiCredentialStore store;
    WifiCredentialLogic::persist(store, "IEEE", "password", ScanVerdict::PskCapable);
    store.values.erase(CredentialKey::Ssid);

    TEST_ASSERT_TRUE(WifiCredentialLogic::load(store).credential.ssid.empty());
    TEST_ASSERT_FALSE(store.has(CredentialKey::Psk));
}

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_classify_64_hex_in_either_case_is_raw_psk);
    RUN_TEST(test_classify_values_that_can_never_connect_are_invalid);
    RUN_TEST(test_classify_8_to_63_chars_is_passphrase_regardless_of_content);
    RUN_TEST(test_classify_short_values_are_unconvertible);
    RUN_TEST(test_pbkdf2_matches_ieee_802_11i_annex_h_vector);
    RUN_TEST(test_pbkdf2_matches_second_independently_computed_vector);
    RUN_TEST(test_resolve_lowercases_a_raw_psk);
    RUN_TEST(test_resolve_derives_from_passphrase);
    RUN_TEST(test_resolve_rejects_unconvertible_and_invalid_values);
    RUN_TEST(test_auth_mode_decides_which_form_is_stored);
    RUN_TEST(test_a_wpa3_only_access_point_wins_over_others_with_the_same_ssid);
    RUN_TEST(test_only_a_raw_psk_in_the_sta_password_field_requires_pmf_disabled);
    RUN_TEST(test_boot_without_credentials_writes_nothing);
    RUN_TEST(test_migration_derives_a_psk_but_keeps_the_password_until_confirmed);
    RUN_TEST(test_migration_stores_a_legacy_raw_psk_of_either_case_pending_confirmation);
    RUN_TEST(test_migration_leaves_storage_untouched_and_retries_when_ssid_not_found);
    RUN_TEST(test_wpa3_only_network_keeps_the_passphrase_and_is_rescanned_each_boot);
    RUN_TEST(test_a_network_that_becomes_psk_capable_is_migrated_on_a_later_boot);
    RUN_TEST(test_open_and_short_wep_credentials_are_used_as_stored_without_scanning);
    RUN_TEST(test_passphrase_shaped_wep_keys_are_kept_as_stored);
    RUN_TEST(test_provisioning_an_open_network_replaces_a_stored_psk);
    RUN_TEST(test_provisioning_an_unseen_network_is_migrated_on_a_later_boot);
    RUN_TEST(test_switching_from_a_stored_psk_to_a_wpa3_network_keeps_only_the_passphrase);
    RUN_TEST(test_provisioning_a_raw_psk_for_a_wpa3_only_network_is_rejected);
    RUN_TEST(test_rejected_raw_psk_leaves_an_unprovisioned_device_unprovisioned);
    RUN_TEST(test_migration_leaves_a_raw_psk_untouched_on_a_wpa3_only_network);
    RUN_TEST(test_failed_psk_write_never_erases_the_password);
    RUN_TEST(test_boot_with_a_matching_password_and_psk_stays_pending_until_confirmed);
    RUN_TEST(test_confirm_connected_keeps_the_password_when_the_fallback_connected_instead);
    RUN_TEST(test_confirm_connected_is_a_no_op_without_a_pending_psk);
    RUN_TEST(test_provisioning_after_a_failed_migration_keeps_the_new_password_pending);
    RUN_TEST(test_reupgrade_prefers_downgrade_credentials_over_a_stale_psk);
    RUN_TEST(test_wifi_reset_by_downgraded_firmware_drops_the_psk);
    return UNITY_END();
}
