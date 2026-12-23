#pragma once

#include "ILedStrip.h"
#include "TimeDisplayLogic.h"

#include <cstddef>
#include <cstdint>
#include <time.h>

class IMonotonicClock {
public:
    virtual ~IMonotonicClock() = default;
    virtual uint32_t nowMs() const = 0;
    virtual void delayMs(uint32_t durationMs) = 0;
};

class IDisplaySettingsStore {
public:
    virtual ~IDisplaySettingsStore() = default;
    virtual void loadSchedule(TimeDisplayLogic::Schedule& schedule) = 0;
    virtual void saveSchedule(const TimeDisplayLogic::Schedule& schedule) = 0;
    virtual void loadSeparator(TimeDisplayLogic::SeparatorConfig& config) = 0;
    virtual void saveSeparator(const TimeDisplayLogic::SeparatorConfig& config) = 0;
    virtual bool clearSchedule() = 0;
    virtual bool clearSeparator() = 0;
};

class TimeDisplay {
public:
    TimeDisplay(ILedStrip& strip, IMonotonicClock& clock, IDisplaySettingsStore& settings);

    // Call every loop tick. Renders BCD time display, or advances rainbow if active.
    // Applies pending brightness. Outside the active schedule window, blanks LEDs
    // when saverBrightness is 0 or dims hours and minutes at min(saver, daytime)
    // without touching stored daytime brightness.
    void update(const tm& time);

    // Stores brightness - applied on next update() call.
    void setBrightness(uint8_t brightness);

    // Applies and persists a 5-byte legacy or 42-byte v2 schedule payload.
    // Silently ignores malformed payloads (other lengths or values out of range).
    void setSchedule(const uint8_t* payload, size_t len);

    // Loads the persisted schedule from the injected settings store. Call once in setup().
    void loadSchedule();
    void getScheduleBytes(uint8_t out[TimeDisplayLogic::kSchedulePayloadV2Length]) const;

    // Applies and persists a 2-byte separator config payload:
    //   [mode, intervalSeconds] mode: 0=off, 1=on, 2=blink
    //   intervalSeconds: 1-60 (full on/off cycle length when mode==blink)
    // Silently ignores malformed payloads.
    void setSeparatorConfig(const uint8_t* payload, size_t len);

    // Loads the persisted separator config from the injected settings store. Call once in setup().
    void loadSeparatorConfig();
    void getSeparatorConfigBytes(uint8_t out[2]) const;

    // Resets schedule, separator, and brightness to defaults and clears the
    // schedule and separator namespaces in the settings store.
    bool resetSettings();

    // Blocking rainbow animation (original style). Accepts an optional callback
    // invoked each color cycle (~2.5 s) so the caller can keep BLE dispatch alive.
    void playRainbow(uint32_t durationMs = 60000, void (*onTick)() = nullptr);
    void cancelRainbow();

    // Show OTA update progress on LEDs (0-100%). Fills LEDs proportionally in teal.
    void showOtaProgress(uint8_t percent);

    bool isScheduleActive(const tm& time) const;

private:
    ILedStrip& _strip;
    IMonotonicClock& _clock;
    IDisplaySettingsStore& _settings;
    TimeDisplayLogic::BrightnessState _brightness;
    uint8_t _appliedBrightness;
    volatile bool _rainbowCancelled;
    TimeDisplayLogic::SeparatorConfig _separator;
    TimeDisplayLogic::Schedule _schedule;

    static uint32_t _colorWheel(uint8_t position);
    void _showFrame(const TimeDisplayLogic::Frame& frame);
};
