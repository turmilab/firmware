#pragma once

#include <cstddef>
#include <cstdint>
#include <time.h>

namespace TimeDisplayLogic {

constexpr uint8_t kLedCount = 41;
constexpr uint8_t kSeparatorA = 11;
constexpr uint8_t kSeparatorB = 26;

constexpr size_t kScheduleDayCount = 7;
constexpr size_t kScheduleLegacyPayloadLength = 5;
constexpr size_t kScheduleDaysBlobLength = kScheduleDayCount * 5;
constexpr size_t kSchedulePayloadV2Length = 42;
constexpr uint8_t kSchedulePayloadVersionV2 = 2;

constexpr uint32_t kColorWarmWhite = (255u << 16) | (243u << 8) | 170u;
constexpr uint32_t kColorRed = (255u << 16);
constexpr uint32_t kColorOff = 0;
constexpr uint32_t kColorTeal = (4u << 16) | (94u << 8) | 135u;

enum class SeparatorMode : uint8_t {
    Off = 0,
    On = 1,
    Blink = 2,
};

// Plain C++11 aggregate so brace initialization works under ESP-IDF's gnu++11.
struct DayWindow {
    uint8_t active;
    uint8_t onHour;
    uint8_t onMinute;
    uint8_t offHour;
    uint8_t offMinute;
};

struct Schedule {
    uint8_t enabled = 0;
    uint8_t saverBrightness = 0;
    // Monday (0) through Sunday (6).
    DayWindow days[kScheduleDayCount] = {
        {1, 8, 0, 23, 0},
        {1, 8, 0, 23, 0},
        {1, 8, 0, 23, 0},
        {1, 8, 0, 23, 0},
        {1, 8, 0, 23, 0},
        {1, 8, 0, 23, 0},
        {1, 8, 0, 23, 0},
    };
};

struct SeparatorConfig {
    uint8_t mode = static_cast<uint8_t>(SeparatorMode::Blink);
    uint8_t intervalSeconds = 1;
};

struct Frame {
    uint32_t pixels[kLedCount] = {};
};

struct BrightnessState {
    uint8_t current = 100;
    uint8_t pending = 100;
    bool changed = false;
};

bool decodeSchedulePayload(const uint8_t* payload, size_t len, Schedule& schedule);
void encodeSchedulePayload(const Schedule& schedule, uint8_t out[kSchedulePayloadV2Length]);
bool decodeScheduleDays(const uint8_t* data, size_t len, DayWindow outDays[kScheduleDayCount]);
void encodeScheduleDays(const Schedule& schedule, uint8_t out[kScheduleDaysBlobLength]);
void applyLegacyScheduleFallback(uint8_t enabled,
                                 uint8_t onHour,
                                 uint8_t onMinute,
                                 uint8_t offHour,
                                 uint8_t offMinute,
                                 uint8_t saverBrightness,
                                 const uint8_t* daysBlob,
                                 size_t daysLen,
                                 Schedule& schedule);
bool decodeSeparatorPayload(const uint8_t* payload, size_t len, SeparatorConfig& config);

bool isScheduleActive(const Schedule& schedule, const tm& time);
uint8_t effectiveBrightness(const Schedule& schedule, const tm& time, uint8_t daytimeBrightness);
bool isSeparatorOn(const SeparatorConfig& config, uint32_t nowMs);

// Returns true and copies the new value to appliedBrightness when a pending
// brightness value was consumed. This keeps daytime brightness tracking
// independent from whether the current schedule blanks or dims the display.
bool takePendingBrightness(BrightnessState& state, uint8_t& appliedBrightness);

void renderTime(const Schedule& schedule,
                const SeparatorConfig& separator,
                const tm& time,
                uint32_t nowMs,
                Frame& frame);
void renderOtaProgress(uint8_t percent, Frame& frame);
void clear(Frame& frame);

} // namespace TimeDisplayLogic
