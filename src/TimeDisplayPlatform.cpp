#include "TimeDisplayPlatform.h"
#include "NvsClear.h"

#include <Arduino.h>
#include <Preferences.h>

uint32_t ArduinoMonotonicClock::nowMs() const {
    return millis();
}

void ArduinoMonotonicClock::delayMs(uint32_t durationMs) {
    delay(durationMs);
}

void PreferencesDisplaySettings::loadSchedule(TimeDisplayLogic::Schedule& schedule) {
    Preferences prefs;
    prefs.begin("schedule", true);
    const uint8_t enabled = prefs.getUChar("en", schedule.enabled);
    const uint8_t onHour = prefs.getUChar("onH", schedule.days[0].onHour);
    const uint8_t onMinute = prefs.getUChar("onM", schedule.days[0].onMinute);
    const uint8_t offHour = prefs.getUChar("offH", schedule.days[0].offHour);
    const uint8_t offMinute = prefs.getUChar("offM", schedule.days[0].offMinute);
    const uint8_t saver = prefs.getUChar("saver", schedule.saverBrightness);
    uint8_t daysBuf[TimeDisplayLogic::kScheduleDaysBlobLength] = {};
    size_t daysLen = 0;
    if (prefs.getBytesLength("days") == TimeDisplayLogic::kScheduleDaysBlobLength) {
        daysLen = prefs.getBytes("days", daysBuf, sizeof(daysBuf));
    }
    prefs.end();

    TimeDisplayLogic::applyLegacyScheduleFallback(
        enabled, onHour, onMinute, offHour, offMinute, saver,
        daysLen == sizeof(daysBuf) ? daysBuf : nullptr, daysLen, schedule);
    Serial.printf("Schedule loaded: enabled=%u saver=%u mon=%u %02u:%02u-%02u:%02u\n",
                  schedule.enabled, schedule.saverBrightness,
                  schedule.days[0].active, schedule.days[0].onHour, schedule.days[0].onMinute,
                  schedule.days[0].offHour, schedule.days[0].offMinute);
}

void PreferencesDisplaySettings::saveSchedule(const TimeDisplayLogic::Schedule& schedule) {
    uint8_t daysBuf[TimeDisplayLogic::kScheduleDaysBlobLength];
    TimeDisplayLogic::encodeScheduleDays(schedule, daysBuf);

    Preferences prefs;
    prefs.begin("schedule", false);
    prefs.putUChar("en", schedule.enabled);
    prefs.putUChar("onH", schedule.days[0].onHour);
    prefs.putUChar("onM", schedule.days[0].onMinute);
    prefs.putUChar("offH", schedule.days[0].offHour);
    prefs.putUChar("offM", schedule.days[0].offMinute);
    prefs.putUChar("saver", schedule.saverBrightness);
    prefs.putBytes("days", daysBuf, sizeof(daysBuf));
    prefs.end();
}

void PreferencesDisplaySettings::loadSeparator(TimeDisplayLogic::SeparatorConfig& config) {
    Preferences prefs;
    prefs.begin("separator", true);
    config.mode = prefs.getUChar("mode", config.mode);
    config.intervalSeconds = prefs.getUChar("ival", config.intervalSeconds);
    prefs.end();
    Serial.printf("Separator loaded: mode=%u interval=%us\n", config.mode, config.intervalSeconds);
}

void PreferencesDisplaySettings::saveSeparator(const TimeDisplayLogic::SeparatorConfig& config) {
    Preferences prefs;
    prefs.begin("separator", false);
    prefs.putUChar("mode", config.mode);
    prefs.putUChar("ival", config.intervalSeconds);
    prefs.end();
}

bool PreferencesDisplaySettings::clearSchedule() {
    return NvsClear::clearNamespace("schedule");
}

bool PreferencesDisplaySettings::clearSeparator() {
    return NvsClear::clearNamespace("separator");
}
