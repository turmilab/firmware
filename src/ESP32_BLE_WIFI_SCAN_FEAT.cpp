#include <Arduino.h>
#include <Adafruit_NeoPixel.h>

#define FIRMWARE_VERSION "2.11.0"

#include "NeoPixelAdapter.h"
#include "TimeDisplay.h"
#include "TimeDisplayPlatform.h"
#include "ConnectivityManager.h"
#include "BLEConfigInterface.h"

// #define DEBUG

#define LED_PIN 5
#define LED_COUNT 41

Adafruit_NeoPixel strip(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);
NeoPixelAdapter stripAdapter(strip);
ArduinoMonotonicClock monotonicClock;
PreferencesDisplaySettings displaySettings;
TimeDisplay display(stripAdapter, monotonicClock, displaySettings);
ConnectivityManager connectivity;
BLEConfigInterface ble(connectivity, display);

static time_t lastDisplayUpdate = 0;
static bool midnightRainbowTriggered = false;

void setup() {
    Serial.begin(115200);
    while (!Serial) {
        delay(100);
    }
    Serial.println("*****SETUP START*****");
    Serial.println("Firmware version: " FIRMWARE_VERSION);

    // Initialize LED strip
    strip.begin();
    strip.show();
    strip.setBrightness(100);

    // Initialize modules
    connectivity.begin();
    display.loadSchedule();
    display.loadSeparatorConfig();
    ble.begin(FIRMWARE_VERSION);

    Serial.println("*****SETUP END*****");
}

void loop() {
    delay(100);

    // Tick all modules
    tm currentTime;
    bool hasTime = connectivity.tick(currentTime);

    ble.tick();

    if (ble.isRainbowRequested()) {
        ble.acknowledgeRainbow();
        display.playRainbow(60000, []() { ble.tick(); });
        ble.onRainbowComplete();
    }

    if (hasTime) {
        time_t now = mktime(&currentTime);

        display.update(currentTime);

        if (now != lastDisplayUpdate) {
            lastDisplayUpdate = now;

            // Hourly rainbow — skip when schedule has the display in its off-window
            if (currentTime.tm_min == 0 && currentTime.tm_sec == 0) {
                if (!midnightRainbowTriggered) {
                    if (display.isScheduleActive(currentTime)) {
                        display.playRainbow(60000, []() { ble.tick(); });
                    }
                    midnightRainbowTriggered = true;
                }
            } else {
                midnightRainbowTriggered = false;
            }

#ifdef DEBUG
            char timeStr[30];
            strftime(timeStr, sizeof(timeStr), "%a %d-%m-%y %T", &currentTime);
            Serial.println(timeStr);
#endif
        }
    } else {
        // No valid time yet — still update display for rainbow/separator animation
        tm placeholder = {};
        display.update(placeholder);
    }
}
