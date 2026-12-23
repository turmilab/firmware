// Host-side tests for the pure display decisions and the injected TimeDisplay
// adapters. Run with `pio test -e native`.
#include <unity.h>

#include <array>
#include <cstdint>
#include <initializer_list>

#include "TimeDisplay.h"
#include "TimeDisplayLogic.h"

using namespace TimeDisplayLogic;

namespace {

tm at(int hour, int minute, int second = 0, int wday = 1) {
    tm value = {};
    value.tm_hour = hour;
    value.tm_min = minute;
    value.tm_sec = second;
    value.tm_wday = wday;
    return value;
}

Schedule uniformSchedule(uint8_t enabled,
                         uint8_t onHour,
                         uint8_t onMinute,
                         uint8_t offHour,
                         uint8_t offMinute,
                         uint8_t saverBrightness = 0) {
    Schedule schedule{};
    schedule.enabled = enabled;
    schedule.saverBrightness = saverBrightness;
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        schedule.days[d] = {1, onHour, onMinute, offHour, offMinute};
    }
    return schedule;
}

Frame expectedFrame(std::initializer_list<uint8_t> warmPixels,
                    std::initializer_list<uint8_t> redPixels = {}) {
    Frame frame;
    for (uint8_t index : warmPixels) frame.pixels[index] = kColorWarmWhite;
    for (uint8_t index : redPixels) frame.pixels[index] = kColorRed;
    return frame;
}

void assertFrameEquals(const Frame& actual, const Frame& expected) {
    for (uint8_t i = 0; i < kLedCount; ++i) {
        TEST_ASSERT_EQUAL_UINT32(expected.pixels[i], actual.pixels[i]);
    }
}

struct BcdCase {
    tm time;
    Frame expected;
};

void test_bcd_table_has_exact_pixels(void) {
    const Schedule schedule{};
    const SeparatorConfig separator{static_cast<uint8_t>(SeparatorMode::On), 1};
    const BcdCase cases[] = {
        {at(0, 0, 0), expectedFrame({}, {kSeparatorA, kSeparatorB})},
        {at(23, 59, 59),
         expectedFrame({0, 1, 8, 9, 10,
                        12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25,
                        27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40},
                       {kSeparatorA, kSeparatorB})},
        {at(12, 34, 56),
         expectedFrame({1, 9, 10, 14, 15, 16, 22, 23, 24, 25,
                        27, 28, 29, 30, 31, 35, 36, 37, 38, 39, 40},
                       {kSeparatorA, kSeparatorB})},
    };

    for (const BcdCase& testCase : cases) {
        Frame actual;
        renderTime(schedule, separator, testCase.time, 0, actual);
        assertFrameEquals(actual, testCase.expected);
    }
}

void test_schedule_window_table(void) {
    struct ScheduleCase {
        Schedule schedule;
        tm time;
        bool active;
    };
    const ScheduleCase cases[] = {
        {uniformSchedule(0, 8, 0, 23, 0), at(3, 0), true},
        {uniformSchedule(1, 8, 0, 23, 0), at(8, 0), true},
        {uniformSchedule(1, 8, 0, 23, 0), at(12, 30), true},
        {uniformSchedule(1, 8, 0, 23, 0), at(23, 0), false},
        {uniformSchedule(1, 22, 0, 6, 0), at(22, 0), true},
        {uniformSchedule(1, 22, 0, 6, 0), at(2, 0), true},
        {uniformSchedule(1, 22, 0, 6, 0), at(6, 0), false},
        {uniformSchedule(1, 22, 0, 6, 0), at(12, 0), false},
        {uniformSchedule(1, 8, 0, 8, 0), at(7, 59), false},
        {uniformSchedule(1, 8, 0, 8, 0), at(8, 0), false},
    };

    for (const ScheduleCase& testCase : cases) {
        TEST_ASSERT_EQUAL(testCase.active, isScheduleActive(testCase.schedule, testCase.time));
    }
}

void test_schedule_weekdays_and_midnight_boundaries(void) {
    Schedule schedule{};
    schedule.enabled = 1;
    // Mon-Thu: 07:00-22:30, Fri: 07:00-00:30 (overnight), Sat: inactive, Sun: 22:00-02:00 (overnight)
    for (size_t d = 0; d < 4; ++d) {
        schedule.days[d] = {1, 7, 0, 22, 30};
    }
    schedule.days[4] = {1, 7, 0, 0, 30};  // Friday
    schedule.days[5] = {0, 9, 0, 22, 0};  // Saturday inactive
    schedule.days[6] = {1, 22, 0, 2, 0};  // Sunday

    // tm_wday: 0=Sun, 1=Mon, 2=Tue, 3=Wed, 4=Thu, 5=Fri, 6=Sat
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(7, 0, 0, 1)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(22, 30, 0, 1)));
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(23, 59, 0, 5)));
    // Friday overnight window carries into Saturday even though Saturday is inactive.
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(0, 0, 0, 6)));
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(0, 29, 0, 6)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(0, 30, 0, 6)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(12, 0, 0, 6)));
    // Sunday overnight window carries into Monday (Sun -> Mon).
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(22, 0, 0, 0)));
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(0, 0, 0, 1)));
    TEST_ASSERT_TRUE(isScheduleActive(schedule, at(1, 59, 0, 1)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(2, 0, 0, 1)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(6, 59, 0, 1)));

    // Inactive day after a non-overnight day stays off all day.
    schedule.days[1] = {0, 8, 0, 23, 0}; // Tuesday inactive after Monday 07:00-22:30
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(0, 0, 0, 2)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(12, 0, 0, 2)));
    TEST_ASSERT_FALSE(isScheduleActive(schedule, at(23, 59, 0, 2)));
}

void test_schedule_payload_validation(void) {
    Schedule schedule = uniformSchedule(1, 9, 30, 18, 45, 35);

    // Legacy 5-byte write updates all 7 days and preserves saverBrightness.
    const uint8_t legacy5[] = {1, 7, 5, 22, 59};
    TEST_ASSERT_TRUE(decodeSchedulePayload(legacy5, sizeof(legacy5), schedule));
    TEST_ASSERT_EQUAL_UINT8(1, schedule.enabled);
    TEST_ASSERT_EQUAL_UINT8(35, schedule.saverBrightness);
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        TEST_ASSERT_EQUAL_UINT8(1, schedule.days[d].active);
        TEST_ASSERT_EQUAL_UINT8(7, schedule.days[d].onHour);
        TEST_ASSERT_EQUAL_UINT8(5, schedule.days[d].onMinute);
        TEST_ASSERT_EQUAL_UINT8(22, schedule.days[d].offHour);
        TEST_ASSERT_EQUAL_UINT8(59, schedule.days[d].offMinute);
    }

    // Valid 42-byte v2 payload round-trip.
    uint8_t v2[kSchedulePayloadV2Length] = {};
    v2[0] = 1;
    v2[1] = 7; v2[2] = 0; v2[3] = 22; v2[4] = 30;
    v2[5] = kSchedulePayloadVersionV2;
    v2[6] = 26;
    const DayWindow expectedDays[kScheduleDayCount] = {
        {1, 7, 0, 22, 30},
        {1, 7, 15, 22, 30},
        {1, 7, 30, 22, 30},
        {1, 7, 45, 22, 30},
        {1, 7, 0, 0, 30},
        {0, 9, 0, 23, 0},
        {1, 9, 30, 22, 0},
    };
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        v2[7 + d * 5 + 0] = expectedDays[d].active;
        v2[7 + d * 5 + 1] = expectedDays[d].onHour;
        v2[7 + d * 5 + 2] = expectedDays[d].onMinute;
        v2[7 + d * 5 + 3] = expectedDays[d].offHour;
        v2[7 + d * 5 + 4] = expectedDays[d].offMinute;
    }
    TEST_ASSERT_TRUE(decodeSchedulePayload(v2, sizeof(v2), schedule));
    TEST_ASSERT_EQUAL_UINT8(1, schedule.enabled);
    TEST_ASSERT_EQUAL_UINT8(26, schedule.saverBrightness);
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        TEST_ASSERT_EQUAL_UINT8(expectedDays[d].active, schedule.days[d].active);
        TEST_ASSERT_EQUAL_UINT8(expectedDays[d].onHour, schedule.days[d].onHour);
        TEST_ASSERT_EQUAL_UINT8(expectedDays[d].onMinute, schedule.days[d].onMinute);
        TEST_ASSERT_EQUAL_UINT8(expectedDays[d].offHour, schedule.days[d].offHour);
        TEST_ASSERT_EQUAL_UINT8(expectedDays[d].offMinute, schedule.days[d].offMinute);
    }

    uint8_t encoded[kSchedulePayloadV2Length] = {};
    encodeSchedulePayload(schedule, encoded);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(v2, encoded, kSchedulePayloadV2Length);

    // Reject other lengths, wrong version, and out-of-range times without mutating schedule.
    const Schedule unchanged = schedule;
    const uint8_t wrongLen6[] = {1, 7, 5, 22, 59, 2};
    const uint8_t invalidHour5[] = {1, 24, 0, 23, 0};
    uint8_t wrongVersion42[kSchedulePayloadV2Length];
    std::copy(std::begin(v2), std::end(v2), std::begin(wrongVersion42));
    wrongVersion42[5] = 1;
    uint8_t invalidDayMinute42[kSchedulePayloadV2Length];
    std::copy(std::begin(v2), std::end(v2), std::begin(invalidDayMinute42));
    invalidDayMinute42[7 + 6 * 5 + 4] = 60;

    uint8_t oversized43[kSchedulePayloadV2Length + 1] = {};
    std::copy(std::begin(v2), std::end(v2), std::begin(oversized43));

    TEST_ASSERT_FALSE(decodeSchedulePayload(nullptr, 5, schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(legacy5, 4, schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(wrongLen6, sizeof(wrongLen6), schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(v2, 41, schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(oversized43, sizeof(oversized43), schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(invalidHour5, sizeof(invalidHour5), schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(wrongVersion42, sizeof(wrongVersion42), schedule));
    TEST_ASSERT_FALSE(decodeSchedulePayload(invalidDayMinute42, sizeof(invalidDayMinute42), schedule));
    TEST_ASSERT_EQUAL_UINT8(unchanged.saverBrightness, schedule.saverBrightness);
    TEST_ASSERT_EQUAL_UINT8(unchanged.days[0].onHour, schedule.days[0].onHour);
    TEST_ASSERT_EQUAL_UINT8(unchanged.days[6].offMinute, schedule.days[6].offMinute);
}

void test_schedule_legacy_nvs_migration(void) {
    Schedule migrated{};
    applyLegacyScheduleFallback(1, 6, 30, 22, 15, 0, nullptr, 0, migrated);
    TEST_ASSERT_EQUAL_UINT8(1, migrated.enabled);
    TEST_ASSERT_EQUAL_UINT8(0, migrated.saverBrightness);
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        TEST_ASSERT_EQUAL_UINT8(1, migrated.days[d].active);
        TEST_ASSERT_EQUAL_UINT8(6, migrated.days[d].onHour);
        TEST_ASSERT_EQUAL_UINT8(30, migrated.days[d].onMinute);
        TEST_ASSERT_EQUAL_UINT8(22, migrated.days[d].offHour);
        TEST_ASSERT_EQUAL_UINT8(15, migrated.days[d].offMinute);
    }

    // Valid 35-byte days blob overrides legacy window and preserves saver.
    Schedule withDays = migrated;
    withDays.saverBrightness = 20;
    withDays.days[5] = {0, 10, 0, 20, 0};
    uint8_t blob[kScheduleDaysBlobLength] = {};
    encodeScheduleDays(withDays, blob);

    Schedule loaded{};
    applyLegacyScheduleFallback(1, 6, 30, 22, 15, 20, blob, sizeof(blob), loaded);
    TEST_ASSERT_EQUAL_UINT8(20, loaded.saverBrightness);
    TEST_ASSERT_EQUAL_UINT8(0, loaded.days[5].active);
    TEST_ASSERT_EQUAL_UINT8(10, loaded.days[5].onHour);
    TEST_ASSERT_EQUAL_UINT8(20, loaded.days[5].offHour);

    // Corrupted days blob falls back to legacy window.
    blob[5 * 5 + 1] = 25;
    Schedule fallback{};
    applyLegacyScheduleFallback(1, 6, 30, 22, 15, 15, blob, sizeof(blob), fallback);
    TEST_ASSERT_EQUAL_UINT8(15, fallback.saverBrightness);
    TEST_ASSERT_EQUAL_UINT8(1, fallback.days[5].active);
    TEST_ASSERT_EQUAL_UINT8(6, fallback.days[5].onHour);
}

void test_saver_mode_frame_shows_hours_and_minutes_only(void) {
    const SeparatorConfig separator{static_cast<uint8_t>(SeparatorMode::On), 1};

    const Schedule darkSchedule = uniformSchedule(1, 8, 0, 22, 0, 0);
    Frame darkFrame;
    renderTime(darkSchedule, separator, at(23, 34, 56, 1), 0, darkFrame);
    assertFrameEquals(darkFrame, expectedFrame({}));

    const Schedule saverSchedule = uniformSchedule(1, 8, 0, 22, 0, 25);
    Frame saverFrame;
    renderTime(saverSchedule, separator, at(23, 34, 56, 1), 0, saverFrame);
    // 23:34 hours+minutes only: hour tens=2 (0,1), hour ones=3 (8,9,10),
    // min tens=3 (14,15,16), min ones=4 (22,23,24,25); seconds and separators off.
    assertFrameEquals(saverFrame, expectedFrame({0, 1, 8, 9, 10, 14, 15, 16, 22, 23, 24, 25}));

    // Inside window with saver > 0 still renders full time with seconds and separators.
    Frame activeFrame;
    renderTime(saverSchedule, separator, at(12, 34, 56, 1), 0, activeFrame);
    assertFrameEquals(
        activeFrame,
        expectedFrame({1, 9, 10, 14, 15, 16, 22, 23, 24, 25,
                       27, 28, 29, 30, 31, 35, 36, 37, 38, 39, 40},
                      {kSeparatorA, kSeparatorB}));
}

void test_separator_modes(void) {
    const struct {
        uint8_t mode;
        uint32_t nowMs;
        bool on;
    } cases[] = {
        {static_cast<uint8_t>(SeparatorMode::Off), 999999, false},
        {static_cast<uint8_t>(SeparatorMode::On), 0, true},
        {static_cast<uint8_t>(SeparatorMode::On), 999999, true},
        {static_cast<uint8_t>(SeparatorMode::Blink), 0, false},
    };
    for (const auto& testCase : cases) {
        TEST_ASSERT_EQUAL(testCase.on, isSeparatorOn({testCase.mode, 1}, testCase.nowMs));
    }
}

void test_separator_blink_phase_boundaries_and_intervals(void) {
    const SeparatorConfig oneSecond{static_cast<uint8_t>(SeparatorMode::Blink), 1};
    const SeparatorConfig sixtySeconds{static_cast<uint8_t>(SeparatorMode::Blink), 60};
    const struct {
        SeparatorConfig config;
        uint32_t nowMs;
        bool on;
    } cases[] = {
        {oneSecond, 499, false},
        {oneSecond, 500, true},
        {oneSecond, 999, true},
        {oneSecond, 1000, false},
        {sixtySeconds, 29999, false},
        {sixtySeconds, 30000, true},
        {sixtySeconds, 59999, true},
        {sixtySeconds, 60000, false},
    };
    for (const auto& testCase : cases) {
        TEST_ASSERT_EQUAL(testCase.on, isSeparatorOn(testCase.config, testCase.nowMs));
    }
}

void test_separator_timer_wraparound_preserves_modulo_phase(void) {
    const SeparatorConfig blink{static_cast<uint8_t>(SeparatorMode::Blink), 1};
    // millis() is an unsigned 32-bit counter. The decision remains defined at
    // both sides of wrap and follows the existing absolute-millis phase.
    TEST_ASSERT_FALSE(isSeparatorOn(blink, UINT32_MAX - 800));
    TEST_ASSERT_TRUE(isSeparatorOn(blink, UINT32_MAX - 500));
    TEST_ASSERT_FALSE(isSeparatorOn(blink, 0));
}

void test_separator_payload_validation(void) {
    SeparatorConfig config{static_cast<uint8_t>(SeparatorMode::Off), 60};
    const uint8_t valid[] = {2, 60, 99};
    TEST_ASSERT_TRUE(decodeSeparatorPayload(valid, sizeof(valid), config));
    TEST_ASSERT_EQUAL_UINT8(2, config.mode);
    TEST_ASSERT_EQUAL_UINT8(60, config.intervalSeconds);

    const SeparatorConfig unchanged = config;
    const uint8_t invalidMode[] = {3, 1};
    const uint8_t invalidInterval[] = {1, 0};
    TEST_ASSERT_FALSE(decodeSeparatorPayload(invalidMode, sizeof(invalidMode), config));
    TEST_ASSERT_FALSE(decodeSeparatorPayload(invalidInterval, sizeof(invalidInterval), config));
    TEST_ASSERT_EQUAL_UINT8(unchanged.mode, config.mode);
    TEST_ASSERT_FALSE(decodeSeparatorPayload(valid, 1, config));
}

void test_ota_progress_pixel_table(void) {
    const struct {
        uint8_t percent;
        uint8_t filled;
    } cases[] = {{0, 0}, {1, 0}, {50, 20}, {99, 40}, {100, 41}, {255, 41}};

    for (const auto& testCase : cases) {
        Frame frame;
        renderOtaProgress(testCase.percent, frame);
        for (uint8_t i = 0; i < kLedCount; ++i) {
            const uint32_t expected = i < testCase.filled ? kColorTeal : kColorOff;
            TEST_ASSERT_EQUAL_UINT32(expected, frame.pixels[i]);
        }
    }
}

void test_pending_brightness_decision(void) {
    BrightnessState state;
    uint8_t applied = 0;
    TEST_ASSERT_FALSE(takePendingBrightness(state, applied));
    state.pending = 42;
    state.changed = true;
    TEST_ASSERT_TRUE(takePendingBrightness(state, applied));
    TEST_ASSERT_EQUAL_UINT8(42, applied);
    TEST_ASSERT_EQUAL_UINT8(42, state.current);
    TEST_ASSERT_FALSE(state.changed);
}

struct FakeStrip : ILedStrip {
    std::array<uint32_t, kLedCount> pixels{};
    uint8_t brightness = 0;
    int showCalls = 0;
    int brightnessCalls = 0;

    void setPixelColor(uint16_t index, uint32_t color) override { pixels[index] = color; }
    void show() override { ++showCalls; }
    void setBrightness(uint8_t value) override {
        brightness = value;
        ++brightnessCalls;
    }
    void clear() override { pixels.fill(kColorOff); }
};

struct FakeClock : IMonotonicClock {
    uint32_t now = 0;
    uint32_t nowMs() const override { return now; }
    void delayMs(uint32_t durationMs) override { now += durationMs; }
};

struct FakeSettings : IDisplaySettingsStore {
    Schedule persistedSchedule{};
    SeparatorConfig persistedSeparator{};
    bool scheduleLoaded = false;
    bool separatorLoaded = false;
    int scheduleSaves = 0;
    int separatorSaves = 0;
    int scheduleClears = 0;
    int separatorClears = 0;
    bool clearScheduleOk = true;
    bool clearSeparatorOk = true;

    void loadSchedule(Schedule& schedule) override {
        schedule = persistedSchedule;
        scheduleLoaded = true;
    }
    void saveSchedule(const Schedule& schedule) override {
        persistedSchedule = schedule;
        ++scheduleSaves;
    }
    void loadSeparator(SeparatorConfig& config) override {
        config = persistedSeparator;
        separatorLoaded = true;
    }
    void saveSeparator(const SeparatorConfig& config) override {
        persistedSeparator = config;
        ++separatorSaves;
    }
    bool clearSchedule() override {
        ++scheduleClears;
        if (clearScheduleOk) persistedSchedule = Schedule{};
        return clearScheduleOk;
    }
    bool clearSeparator() override {
        ++separatorClears;
        if (clearSeparatorOk) persistedSeparator = SeparatorConfig{};
        return clearSeparatorOk;
    }
};

void test_time_display_loads_persisted_values_from_fake_store(void) {
    FakeStrip strip;
    FakeClock clock;
    FakeSettings settings;
    settings.persistedSchedule = uniformSchedule(1, 20, 15, 21, 45, 20);
    settings.persistedSeparator = {static_cast<uint8_t>(SeparatorMode::On), 60};
    TimeDisplay display(strip, clock, settings);

    display.loadSchedule();
    display.loadSeparatorConfig();
    uint8_t scheduleBytes[kSchedulePayloadV2Length] = {};
    uint8_t separatorBytes[2] = {};
    display.getScheduleBytes(scheduleBytes);
    display.getSeparatorConfigBytes(separatorBytes);
    TEST_ASSERT_TRUE(settings.scheduleLoaded);
    TEST_ASSERT_TRUE(settings.separatorLoaded);
    const uint8_t expectedHeader[] = {1, 20, 15, 21, 45, kSchedulePayloadVersionV2, 20};
    const uint8_t expectedSeparator[] = {1, 60};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expectedHeader, scheduleBytes, sizeof(expectedHeader));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expectedSeparator, separatorBytes, 2);

    display.update(at(20, 15, 0));
    TEST_ASSERT_EQUAL_UINT32(kColorRed, strip.pixels[kSeparatorA]);
    TEST_ASSERT_EQUAL_UINT32(kColorRed, strip.pixels[kSeparatorB]);
    TEST_ASSERT_EQUAL_UINT32(kColorWarmWhite, strip.pixels[1]);
}

void test_time_display_saver_brightness_min_power_off_and_rainbow_override(void) {
    FakeStrip strip;
    FakeClock clock;
    FakeSettings settings;
    settings.persistedSchedule = uniformSchedule(1, 8, 0, 22, 0, 25);
    TimeDisplay display(strip, clock, settings);
    display.loadSchedule();

    // Outside window: daytime=100, saver=25 -> effective 25.
    display.update(at(23, 15, 45, 1));
    TEST_ASSERT_EQUAL_UINT8(25, strip.brightness);
    TEST_ASSERT_EQUAL_UINT32(kColorOff, strip.pixels[kSeparatorA]);
    TEST_ASSERT_EQUAL_UINT32(kColorOff, strip.pixels[40]);
    TEST_ASSERT_EQUAL_UINT32(kColorWarmWhite, strip.pixels[1]);

    // Daytime lowered below saver -> min(25, 15) = 15.
    display.setBrightness(15);
    display.update(at(23, 15, 45, 1));
    TEST_ASSERT_EQUAL_UINT8(15, strip.brightness);

    // Brightness 0 (power off) wins over saver > 0.
    display.setBrightness(0);
    display.update(at(23, 15, 45, 1));
    TEST_ASSERT_EQUAL_UINT8(0, strip.brightness);

    // Restore daytime 80: outside window stays at 25, rainbow runs at 80, then returns to 25.
    display.setBrightness(80);
    display.update(at(23, 15, 45, 1));
    TEST_ASSERT_EQUAL_UINT8(25, strip.brightness);

    display.playRainbow(10);
    TEST_ASSERT_EQUAL_UINT8(80, strip.brightness);

    display.update(at(23, 16, 0, 1));
    TEST_ASSERT_EQUAL_UINT8(25, strip.brightness);

    // Entering active window restores daytime brightness 80.
    display.update(at(8, 0, 0, 1));
    TEST_ASSERT_EQUAL_UINT8(80, strip.brightness);
}

void test_time_display_blanks_and_restores_brightness_without_persistence_side_effect(void) {
    FakeStrip strip;
    FakeClock clock;
    FakeSettings settings;
    TimeDisplay display(strip, clock, settings);
    const uint8_t schedule[] = {1, 8, 0, 18, 0};
    display.setSchedule(schedule, sizeof(schedule));
    display.setBrightness(42);

    display.update(at(19, 0));
    TEST_ASSERT_EQUAL_UINT8(42, strip.brightness);
    TEST_ASSERT_EQUAL_INT(1, strip.brightnessCalls);
    for (uint32_t pixel : strip.pixels) TEST_ASSERT_EQUAL_UINT32(kColorOff, pixel);

    display.update(at(8, 0));
    TEST_ASSERT_EQUAL_UINT32(kColorWarmWhite, strip.pixels[10]);
    TEST_ASSERT_EQUAL_UINT8(42, strip.brightness);
    TEST_ASSERT_EQUAL_INT(1, strip.brightnessCalls);
    TEST_ASSERT_EQUAL_INT(1, settings.scheduleSaves);
}

void test_time_display_persists_only_valid_payloads(void) {
    FakeStrip strip;
    FakeClock clock;
    FakeSettings settings;
    TimeDisplay display(strip, clock, settings);
    const uint8_t invalidSchedule[] = {1, 24, 0, 23, 0};
    const uint8_t invalidSeparator[] = {3, 1};
    display.setSchedule(invalidSchedule, sizeof(invalidSchedule));
    display.setSeparatorConfig(invalidSeparator, sizeof(invalidSeparator));
    TEST_ASSERT_EQUAL_INT(0, settings.scheduleSaves);
    TEST_ASSERT_EQUAL_INT(0, settings.separatorSaves);
}

// Factory reset clears schedule/separator storage and restores default display
// settings (schedule off 08:00-23:00, separator blink 1s, brightness 100).
void test_time_display_reset_settings_restores_defaults_and_clears_store(void) {
    FakeStrip strip;
    FakeClock clock;
    FakeSettings settings;
    TimeDisplay display(strip, clock, settings);

    uint8_t customSchedule[kSchedulePayloadV2Length] = {};
    customSchedule[0] = 1;
    customSchedule[1] = 20; customSchedule[2] = 15; customSchedule[3] = 21; customSchedule[4] = 45;
    customSchedule[5] = kSchedulePayloadVersionV2;
    customSchedule[6] = 40;
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        customSchedule[7 + d * 5 + 0] = (d == 5) ? 0 : 1; // Saturday inactive
        customSchedule[7 + d * 5 + 1] = 20;
        customSchedule[7 + d * 5 + 2] = 15;
        customSchedule[7 + d * 5 + 3] = 21;
        customSchedule[7 + d * 5 + 4] = 45;
    }
    const uint8_t customSeparator[] = {0, 30};
    display.setSchedule(customSchedule, sizeof(customSchedule));
    display.setSeparatorConfig(customSeparator, sizeof(customSeparator));
    display.setBrightness(25);
    display.update(at(20, 30, 0));

    uint8_t beforeReset[kSchedulePayloadV2Length] = {};
    display.getScheduleBytes(beforeReset);
    TEST_ASSERT_EQUAL_UINT8(40, beforeReset[6]);
    TEST_ASSERT_EQUAL_UINT8(0, beforeReset[7 + 5 * 5]);

    TEST_ASSERT_TRUE(display.resetSettings());
    TEST_ASSERT_EQUAL_INT(1, settings.scheduleClears);
    TEST_ASSERT_EQUAL_INT(1, settings.separatorClears);

    uint8_t scheduleBytes[kSchedulePayloadV2Length] = {};
    uint8_t separatorBytes[2] = {};
    display.getScheduleBytes(scheduleBytes);
    display.getSeparatorConfigBytes(separatorBytes);
    const uint8_t defaultHeader[] = {0, 8, 0, 23, 0, kSchedulePayloadVersionV2, 0};
    const uint8_t defaultDay[] = {1, 8, 0, 23, 0};
    const uint8_t defaultSeparator[] = {2, 1};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(defaultHeader, scheduleBytes, sizeof(defaultHeader));
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        TEST_ASSERT_EQUAL_UINT8_ARRAY(defaultDay, scheduleBytes + 7 + d * 5, 5);
    }
    TEST_ASSERT_EQUAL_UINT8_ARRAY(defaultSeparator, separatorBytes, 2);

    display.update(at(20, 30, 0));
    TEST_ASSERT_EQUAL_UINT8(100, strip.brightness);
}

void test_time_display_reset_settings_reports_store_failure_without_short_circuit(void) {
    FakeStrip strip;
    FakeClock clock;
    FakeSettings settings;
    settings.clearScheduleOk = false;
    TimeDisplay display(strip, clock, settings);

    TEST_ASSERT_FALSE(display.resetSettings());
    TEST_ASSERT_EQUAL_INT(1, settings.scheduleClears);
    TEST_ASSERT_EQUAL_INT(1, settings.separatorClears);
}

} // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    UNITY_BEGIN();
    RUN_TEST(test_bcd_table_has_exact_pixels);
    RUN_TEST(test_schedule_window_table);
    RUN_TEST(test_schedule_weekdays_and_midnight_boundaries);
    RUN_TEST(test_schedule_payload_validation);
    RUN_TEST(test_schedule_legacy_nvs_migration);
    RUN_TEST(test_saver_mode_frame_shows_hours_and_minutes_only);
    RUN_TEST(test_separator_modes);
    RUN_TEST(test_separator_blink_phase_boundaries_and_intervals);
    RUN_TEST(test_separator_timer_wraparound_preserves_modulo_phase);
    RUN_TEST(test_separator_payload_validation);
    RUN_TEST(test_ota_progress_pixel_table);
    RUN_TEST(test_pending_brightness_decision);
    RUN_TEST(test_time_display_loads_persisted_values_from_fake_store);
    RUN_TEST(test_time_display_saver_brightness_min_power_off_and_rainbow_override);
    RUN_TEST(test_time_display_blanks_and_restores_brightness_without_persistence_side_effect);
    RUN_TEST(test_time_display_persists_only_valid_payloads);
    RUN_TEST(test_time_display_reset_settings_restores_defaults_and_clears_store);
    RUN_TEST(test_time_display_reset_settings_reports_store_failure_without_short_circuit);
    return UNITY_END();
}
