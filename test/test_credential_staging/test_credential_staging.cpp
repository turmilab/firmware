#include <unity.h>

#include "CredentialStaging.h"

// Intent: the last-sent WiFi credentials must not stay in memory after they
// were handed to the connectivity layer (also after a long write, which
// reaches the callback as one assembled value).

void setUp(void) {}
void tearDown(void) {}

void test_take_returns_staged_pair_and_wipes_it(void) {
    CredentialStaging staging;
    staging.stageSsid("Heimnetz");
    staging.stagePassword("correct horse battery");
    TEST_ASSERT_TRUE(staging.ready());

    CredentialStaging::Credentials got = staging.take();
    TEST_ASSERT_EQUAL_STRING("Heimnetz", got.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("correct horse battery", got.password.c_str());

    TEST_ASSERT_FALSE(staging.ready());
    TEST_ASSERT_FALSE(staging.holdsSecret());
    CredentialStaging::Credentials again = staging.take();
    TEST_ASSERT_EQUAL_STRING("", again.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("", again.password.c_str());
}

void test_ready_only_after_password_write(void) {
    CredentialStaging staging;
    staging.stageSsid("Heimnetz");
    TEST_ASSERT_FALSE(staging.ready());
    TEST_ASSERT_TRUE(staging.holdsSecret());
}

void test_long_password_is_taken_whole_and_wiped(void) {
    CredentialStaging staging;
    std::string longPassword(200, 'k');
    staging.stageSsid("Netz");
    staging.stagePassword(longPassword);
    CredentialStaging::Credentials got = staging.take();
    TEST_ASSERT_EQUAL_UINT32(200, got.password.size());
    TEST_ASSERT_FALSE(staging.holdsSecret());
}

void test_second_cycle_does_not_see_first_password(void) {
    CredentialStaging staging;
    staging.stageSsid("Erstes");
    staging.stagePassword("geheim-eins");
    staging.take();

    staging.stageSsid("Zweites");
    staging.stagePassword("");
    CredentialStaging::Credentials got = staging.take();
    TEST_ASSERT_EQUAL_STRING("Zweites", got.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("", got.password.c_str());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_take_returns_staged_pair_and_wipes_it);
    RUN_TEST(test_ready_only_after_password_write);
    RUN_TEST(test_long_password_is_taken_whole_and_wiped);
    RUN_TEST(test_second_cycle_does_not_see_first_password);
    return UNITY_END();
}
