// Host-side tests for ResetLogic command parsing and reset orchestration
// (TUF-15: separate BLE factory-reset alongside reset-wifi).
// Run with `pio test -e native`.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "ResetLogic.h"

using namespace ResetLogic;

namespace {

struct FakeResetActions : IResetActions {
    bool wifiOk = true;
    bool deviceOk = true;
    bool displayOk = true;
    bool pairKeysOk = true;

    std::vector<std::string> calls;
    std::vector<std::string> notifications;

    bool clearWifiCredentials() override {
        calls.push_back("clearWifiCredentials");
        return wifiOk;
    }

    bool resetDeviceName() override {
        calls.push_back("resetDeviceName");
        return deviceOk;
    }

    bool resetDisplaySettings() override {
        calls.push_back("resetDisplaySettings");
        return displayOk;
    }

    bool clearPairKeys() override {
        calls.push_back("clearPairKeys");
        return pairKeysOk;
    }

    void removeAllBleBonds() override {
        calls.push_back("removeAllBleBonds");
    }

    void notifyStatus(const char* status) override {
        calls.push_back(std::string("notify:") + status);
        notifications.push_back(status);
    }

    void waitForNotifyDelivery() override {
        calls.push_back("waitForNotifyDelivery");
    }

    void disconnectBleClient() override {
        calls.push_back("disconnectBleClient");
    }
};

Command parseStr(const char* s) {
    return parseCommand(reinterpret_cast<const uint8_t*>(s), std::strlen(s));
}

void test_parse_command_accepts_exact_wifi_and_factory_reset(void) {
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(Command::WifiReset),
        static_cast<uint8_t>(parseStr("reset-wifi")));
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(Command::FactoryReset),
        static_cast<uint8_t>(parseStr("factory-reset")));
}

void test_parse_command_rejects_unknown_empty_and_malformed_inputs(void) {
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(Command::None),
        static_cast<uint8_t>(parseCommand(nullptr, 0)));
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(Command::None),
        static_cast<uint8_t>(parseCommand(nullptr, 10)));

    const char* rejected[] = {
        "",
        "reset",
        "reset-wifi ",
        " reset-wifi",
        "reset-wifi\n",
        "RESET-WIFI",
        "factory-reset ",
        "factory-reset\n",
        "FACTORY-RESET",
        "factory-reset-now",
        "wipe",
    };
    for (const char* input : rejected) {
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<uint8_t>(Command::None),
            static_cast<uint8_t>(parseStr(input)));
    }

    const uint8_t embeddedNulWifi[] = {'r','e','s','e','t','-','w','i','f','i','\0','x'};
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(Command::None),
        static_cast<uint8_t>(parseCommand(embeddedNulWifi, sizeof(embeddedNulWifi))));

    const uint8_t embeddedNulFactory[] = {'f','a','c','t','o','r','y','-','r','e','s','e','t','\0'};
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(Command::None),
        static_cast<uint8_t>(parseCommand(embeddedNulFactory, sizeof(embeddedNulFactory))));
}

void test_execute_none_does_nothing(void) {
    FakeResetActions actions;
    TEST_ASSERT_FALSE(execute(Command::None, actions));
    TEST_ASSERT_EQUAL_UINT(0, actions.calls.size());
    TEST_ASSERT_EQUAL_UINT(0, actions.notifications.size());
}

void test_wifi_reset_clears_only_wifi_and_notifies_ok(void) {
    FakeResetActions actions;
    TEST_ASSERT_TRUE(execute(Command::WifiReset, actions));
    TEST_ASSERT_EQUAL_UINT(2, actions.calls.size());
    TEST_ASSERT_EQUAL_STRING("clearWifiCredentials", actions.calls[0].c_str());
    TEST_ASSERT_EQUAL_STRING("notify:reset-ok", actions.calls[1].c_str());
}

void test_wifi_reset_reports_storage_failure(void) {
    FakeResetActions actions;
    actions.wifiOk = false;
    TEST_ASSERT_FALSE(execute(Command::WifiReset, actions));
    TEST_ASSERT_EQUAL_UINT(2, actions.calls.size());
    TEST_ASSERT_EQUAL_STRING("clearWifiCredentials", actions.calls[0].c_str());
    TEST_ASSERT_EQUAL_STRING("notify:reset-fail:storage", actions.calls[1].c_str());
}

void test_factory_reset_wipes_all_targets_notifies_then_removes_bonds_and_disconnects(void) {
    FakeResetActions actions;
    TEST_ASSERT_TRUE(execute(Command::FactoryReset, actions));

    const char* expectedCalls[] = {
        "clearWifiCredentials",
        "resetDeviceName",
        "resetDisplaySettings",
        "clearPairKeys",
        "notify:factory-reset-ok",
        "waitForNotifyDelivery",
        "removeAllBleBonds",
        "disconnectBleClient",
    };
    TEST_ASSERT_EQUAL_UINT(sizeof(expectedCalls) / sizeof(expectedCalls[0]), actions.calls.size());
    for (size_t i = 0; i < actions.calls.size(); ++i) {
        TEST_ASSERT_EQUAL_STRING(expectedCalls[i], actions.calls[i].c_str());
    }
}

void test_factory_reset_storage_failure_still_attempts_all_wipes_and_reports_fail(void) {
    struct FailCase {
        bool wifiOk;
        bool deviceOk;
        bool displayOk;
        bool pairKeysOk;
    };
    const FailCase cases[] = {
        {false, true, true, true},
        {true, false, true, true},
        {true, true, false, true},
        {true, true, true, false},
    };

    for (const FailCase& tc : cases) {
        FakeResetActions actions;
        actions.wifiOk = tc.wifiOk;
        actions.deviceOk = tc.deviceOk;
        actions.displayOk = tc.displayOk;
        actions.pairKeysOk = tc.pairKeysOk;

        TEST_ASSERT_FALSE(execute(Command::FactoryReset, actions));

        const char* expectedCalls[] = {
            "clearWifiCredentials",
            "resetDeviceName",
            "resetDisplaySettings",
            "clearPairKeys",
            "notify:factory-reset-fail:storage",
        };
        TEST_ASSERT_EQUAL_UINT(sizeof(expectedCalls) / sizeof(expectedCalls[0]), actions.calls.size());
        for (size_t i = 0; i < actions.calls.size(); ++i) {
            TEST_ASSERT_EQUAL_STRING(expectedCalls[i], actions.calls[i].c_str());
        }
    }
}

} // namespace

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_parse_command_accepts_exact_wifi_and_factory_reset);
    RUN_TEST(test_parse_command_rejects_unknown_empty_and_malformed_inputs);
    RUN_TEST(test_execute_none_does_nothing);
    RUN_TEST(test_wifi_reset_clears_only_wifi_and_notifies_ok);
    RUN_TEST(test_wifi_reset_reports_storage_failure);
    RUN_TEST(test_factory_reset_wipes_all_targets_notifies_then_removes_bonds_and_disconnects);
    RUN_TEST(test_factory_reset_storage_failure_still_attempts_all_wipes_and_reports_fail);
    return UNITY_END();
}
