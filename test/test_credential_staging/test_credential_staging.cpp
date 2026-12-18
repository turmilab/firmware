#include <unity.h>

#include "CredentialStaging.h"

// Intent: after the staged password was handed to the WiFi layer, the staging
// no longer holds it, and a password-only write keeps using the last SSID sent.

void setUp(void) {}
void tearDown(void) {}

void test_take_returns_staged_pair_and_clears_password(void) {
    CredentialStaging staging;
    staging.stageSsid("Heimnetz");
    staging.stagePassword("correct horse battery");
    TEST_ASSERT_TRUE(staging.ready());

    CredentialStaging::Credentials got = staging.take();
    TEST_ASSERT_EQUAL_STRING("Heimnetz", got.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("correct horse battery", got.password.c_str());
    TEST_ASSERT_FALSE(staging.ready());

    CredentialStaging::Credentials again = staging.take();
    TEST_ASSERT_EQUAL_STRING("", again.password.c_str());
}

void test_ready_only_after_password_write(void) {
    CredentialStaging staging;
    staging.stageSsid("Heimnetz");
    TEST_ASSERT_FALSE(staging.ready());
}

void test_second_cycle_without_password_write_has_no_old_password(void) {
    CredentialStaging staging;
    staging.stageSsid("Erstes");
    staging.stagePassword("geheim-eins");
    staging.take();

    staging.stageSsid("Zweites");
    TEST_ASSERT_FALSE(staging.ready());
    TEST_ASSERT_EQUAL_STRING("", staging.take().password.c_str());
}

void test_password_only_write_keeps_last_ssid(void) {
    CredentialStaging staging;
    staging.stageSsid("Heimnetz");
    staging.stagePassword("eins-eins-eins");
    staging.take();

    staging.stagePassword("zwei-zwei-zwei");
    CredentialStaging::Credentials got = staging.take();
    TEST_ASSERT_EQUAL_STRING("Heimnetz", got.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("zwei-zwei-zwei", got.password.c_str());
}

void test_clear_erases_staged_ssid_and_password(void) {
    CredentialStaging staging;
    staging.stageSsid("Heimnetz");
    staging.stagePassword("geheim");
    TEST_ASSERT_TRUE(staging.ready());

    staging.clear();
    TEST_ASSERT_FALSE(staging.ready());
    CredentialStaging::Credentials got = staging.take();
    TEST_ASSERT_EQUAL_STRING("", got.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("", got.password.c_str());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_take_returns_staged_pair_and_clears_password);
    RUN_TEST(test_ready_only_after_password_write);
    RUN_TEST(test_second_cycle_without_password_write_has_no_old_password);
    RUN_TEST(test_password_only_write_keeps_last_ssid);
    RUN_TEST(test_clear_erases_staged_ssid_and_password);
    return UNITY_END();
}
