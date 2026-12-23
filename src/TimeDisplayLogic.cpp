#include "TimeDisplayLogic.h"

#include <algorithm>
#include <iterator>

namespace TimeDisplayLogic {
namespace {

constexpr uint8_t kSeparatorModeMax = static_cast<uint8_t>(SeparatorMode::Blink);
constexpr uint8_t kSeparatorIntervalMin = 1;
constexpr uint8_t kSeparatorIntervalMax = 60;

struct BcdSegment {
    uint8_t startIndex;
    uint8_t maxValue;
};

constexpr BcdSegment kSegments[6] = {
    {40, 9}, // seconds ones
    {31, 5}, // seconds tens
    {25, 9}, // minutes ones
    {16, 5}, // minutes tens
    {10, 9}, // hours ones
    {1, 2},  // hours tens
};

bool isValidWindowTime(uint8_t onHour, uint8_t onMinute, uint8_t offHour, uint8_t offMinute) {
    return onHour <= 23 && onMinute <= 59 && offHour <= 23 && offMinute <= 59;
}

int mondayFirstWeekday(int tmWday) {
    const int normalized = ((tmWday % 7) + 7) % 7;
    return (normalized + 6) % 7;
}

} // namespace

bool decodeScheduleDays(const uint8_t* data, size_t len, DayWindow outDays[kScheduleDayCount]) {
    if (data == nullptr || len != kScheduleDaysBlobLength) {
        return false;
    }

    DayWindow parsed[kScheduleDayCount];
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        const uint8_t* entry = data + d * 5;
        if (!isValidWindowTime(entry[1], entry[2], entry[3], entry[4])) {
            return false;
        }
        parsed[d] = {
            static_cast<uint8_t>(entry[0] ? 1 : 0),
            entry[1],
            entry[2],
            entry[3],
            entry[4],
        };
    }

    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        outDays[d] = parsed[d];
    }
    return true;
}

void encodeScheduleDays(const Schedule& schedule, uint8_t out[kScheduleDaysBlobLength]) {
    for (size_t d = 0; d < kScheduleDayCount; ++d) {
        uint8_t* entry = out + d * 5;
        entry[0] = schedule.days[d].active ? 1 : 0;
        entry[1] = schedule.days[d].onHour;
        entry[2] = schedule.days[d].onMinute;
        entry[3] = schedule.days[d].offHour;
        entry[4] = schedule.days[d].offMinute;
    }
}

bool decodeSchedulePayload(const uint8_t* payload, size_t len, Schedule& schedule) {
    if (payload == nullptr) {
        return false;
    }

    if (len == kScheduleLegacyPayloadLength) {
        if (!isValidWindowTime(payload[1], payload[2], payload[3], payload[4])) {
            return false;
        }
        schedule.enabled = payload[0] ? 1 : 0;
        const DayWindow allDays{1, payload[1], payload[2], payload[3], payload[4]};
        for (size_t d = 0; d < kScheduleDayCount; ++d) {
            schedule.days[d] = allDays;
        }
        return true;
    }

    if (len == kSchedulePayloadV2Length) {
        if (payload[5] != kSchedulePayloadVersionV2 ||
            !isValidWindowTime(payload[1], payload[2], payload[3], payload[4])) {
            return false;
        }
        DayWindow parsedDays[kScheduleDayCount];
        if (!decodeScheduleDays(payload + 7, kScheduleDaysBlobLength, parsedDays)) {
            return false;
        }
        schedule.enabled = payload[0] ? 1 : 0;
        schedule.saverBrightness = payload[6];
        for (size_t d = 0; d < kScheduleDayCount; ++d) {
            schedule.days[d] = parsedDays[d];
        }
        return true;
    }

    return false;
}

void encodeSchedulePayload(const Schedule& schedule, uint8_t out[kSchedulePayloadV2Length]) {
    out[0] = schedule.enabled ? 1 : 0;
    out[1] = schedule.days[0].onHour;
    out[2] = schedule.days[0].onMinute;
    out[3] = schedule.days[0].offHour;
    out[4] = schedule.days[0].offMinute;
    out[5] = kSchedulePayloadVersionV2;
    out[6] = schedule.saverBrightness;
    encodeScheduleDays(schedule, out + 7);
}

void applyLegacyScheduleFallback(uint8_t enabled,
                                 uint8_t onHour,
                                 uint8_t onMinute,
                                 uint8_t offHour,
                                 uint8_t offMinute,
                                 uint8_t saverBrightness,
                                 const uint8_t* daysBlob,
                                 size_t daysLen,
                                 Schedule& schedule) {
    schedule = Schedule{};
    schedule.enabled = enabled ? 1 : 0;
    schedule.saverBrightness = saverBrightness;

    if (daysBlob != nullptr && decodeScheduleDays(daysBlob, daysLen, schedule.days)) {
        return;
    }

    if (isValidWindowTime(onHour, onMinute, offHour, offMinute)) {
        const DayWindow legacy{1, onHour, onMinute, offHour, offMinute};
        for (size_t d = 0; d < kScheduleDayCount; ++d) {
            schedule.days[d] = legacy;
        }
    }
}

bool decodeSeparatorPayload(const uint8_t* payload, size_t len, SeparatorConfig& config) {
    if (payload == nullptr || len < 2 || payload[0] > kSeparatorModeMax ||
        payload[1] < kSeparatorIntervalMin || payload[1] > kSeparatorIntervalMax) {
        return false;
    }

    config.mode = payload[0];
    config.intervalSeconds = payload[1];
    return true;
}

bool isScheduleActive(const Schedule& schedule, const tm& time) {
    if (!schedule.enabled) return true;

    const int today = mondayFirstWeekday(time.tm_wday);
    const int yesterday = (today + 6) % 7;
    const int now = time.tm_hour * 60 + time.tm_min;

    const DayWindow& todayWin = schedule.days[today];
    if (todayWin.active) {
        const int on = todayWin.onHour * 60 + todayWin.onMinute;
        const int off = todayWin.offHour * 60 + todayWin.offMinute;
        if (on < off && now >= on && now < off) return true;
        if (on > off && now >= on) return true;
    }

    // Overnight windows belong to their start day, including Sunday into Monday.
    const DayWindow& prevWin = schedule.days[yesterday];
    if (prevWin.active) {
        const int prevOn = prevWin.onHour * 60 + prevWin.onMinute;
        const int prevOff = prevWin.offHour * 60 + prevWin.offMinute;
        if (prevOn > prevOff && now < prevOff) return true;
    }

    return false;
}

uint8_t effectiveBrightness(const Schedule& schedule, const tm& time, uint8_t daytimeBrightness) {
    if (isScheduleActive(schedule, time) || schedule.saverBrightness == 0) {
        return daytimeBrightness;
    }
    return std::min(schedule.saverBrightness, daytimeBrightness);
}

bool isSeparatorOn(const SeparatorConfig& config, uint32_t nowMs) {
    switch (static_cast<SeparatorMode>(config.mode)) {
    case SeparatorMode::Off:
        return false;
    case SeparatorMode::On:
        return true;
    case SeparatorMode::Blink:
    default: {
        uint32_t periodMs = static_cast<uint32_t>(config.intervalSeconds) * 1000u;
        if (periodMs == 0) return true;
        return (nowMs % periodMs) >= (periodMs / 2u);
    }
    }
}

bool takePendingBrightness(BrightnessState& state, uint8_t& appliedBrightness) {
    if (!state.changed) return false;

    state.current = state.pending;
    state.changed = false;
    appliedBrightness = state.current;
    return true;
}

void clear(Frame& frame) {
    std::fill(std::begin(frame.pixels), std::end(frame.pixels), kColorOff);
}

void renderTime(const Schedule& schedule,
                const SeparatorConfig& separator,
                const tm& time,
                uint32_t nowMs,
                Frame& frame) {
    clear(frame);
    const bool active = isScheduleActive(schedule, time);
    if (!active && schedule.saverBrightness == 0) return;

    const uint8_t digits[6] = {
        static_cast<uint8_t>(time.tm_sec % 10),
        static_cast<uint8_t>(time.tm_sec / 10),
        static_cast<uint8_t>(time.tm_min % 10),
        static_cast<uint8_t>(time.tm_min / 10),
        static_cast<uint8_t>(time.tm_hour % 10),
        static_cast<uint8_t>(time.tm_hour / 10),
    };

    // Saver mode renders hours and minutes only (segments 2-5); seconds and separators stay off.
    const size_t firstSegment = active ? 0 : 2;
    for (size_t segment = firstSegment; segment < 6; ++segment) {
        uint8_t count = std::min(digits[segment], kSegments[segment].maxValue);
        for (uint8_t i = 0; i < count; ++i) {
            frame.pixels[kSegments[segment].startIndex - i] = kColorWarmWhite;
        }
    }

    if (active) {
        const uint32_t separatorColor = isSeparatorOn(separator, nowMs) ? kColorRed : kColorOff;
        frame.pixels[kSeparatorA] = separatorColor;
        frame.pixels[kSeparatorB] = separatorColor;
    }
}

void renderOtaProgress(uint8_t percent, Frame& frame) {
    uint8_t ledsToFill = (static_cast<uint16_t>(percent) * kLedCount) / 100;
    for (uint8_t i = 0; i < kLedCount; ++i) {
        frame.pixels[i] = i < ledsToFill ? kColorTeal : kColorOff;
    }
}

} // namespace TimeDisplayLogic
