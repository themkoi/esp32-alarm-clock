#include "lightSensor.h"

#define AL_ADDR 0x10
SparkFun_Ambient_Light lightMeter(AL_ADDR);

void dimmingTask(void *pvParameters);
void oledWakeupTask(void *pvParameters);
void dimOledDisplay();
void dimLedDisplay(bool checkForOff);

unsigned long displayHoldUntil = 0;

bool maxBrightness = false;

bool dimmingTaskRunning = false;

bool LedDisplayOn = true;

bool inputDetected = false;

TaskHandle_t dimmingTaskHandle;
TaskHandle_t oledWakeupTaskHandle;

void lightTask(void *pvParameters)
{
    unsigned long previousMillisChart = 0;
    while (true)
    {
        unsigned long currentMillis = millis();
        if (currentMillis - previousMillisChart >= INTERVAL_CHARTS)
        {
            getLightLevel();
            for (int i = 0; i < CHART_READINGS - 1; i++)
            {
                lightArray[i] = lightArray[i + 1];
            }
            lightArray[CHART_READINGS - 1] = lightLevel;
            previousMillisChart = currentMillis;
        }
        vTaskDelay(pdMS_TO_TICKS(600000));
    }
}

void createLightTask()
{
    xTaskCreate(
        lightTask,
        "lightTask",
        2048,
        NULL,
        1,
        NULL
    );
}

void createDimmingTask()
{
    Serial.print("creating dimmingTask");
    xTaskCreate(
        dimmingTask,
        "DimTask",
        4096,
        NULL,
        1,
        &dimmingTaskHandle
    );

    xTaskCreate(
        oledWakeupTask,
        "InputOledTask",
        4096,
        NULL,
        3,
        &oledWakeupTaskHandle
    );
}

float lightLevel = 0.0;
int mmwaveState = 0;

void oledWakeupTask(void *pvParameters)
{
    unsigned long lastActionTime = 0;
    while (true)
    {
        if (useAllButtons() != None || useAllTouch().touched == true || inputDetected == true)
        {
            // BUGFIX (battery fade flicker): while the battery sleep state machine
            // (batterySleepMode in battery.cpp) is active the Battery task owns the
            // display state (it fades in on wake and fades out when it sleeps again).
            // If oledWakeupTask grabbed the input too, it suspended dimmingTask and
            // ran its own DIM_DELAY hold followed by fadeOut()/dimOledDisplay() ->
            // the screen faded out and in again. Yield the input here instead and
            // let the Battery task handle it (it clears inputDetected itself).
            if (batterySleepMode)
            {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }

            vTaskSuspend(dimmingTaskHandle);
            Serial.println("Button pressed");
            Serial.println("Setting max brightness");

            inputDetected = true;
            maxBrightness = true;
            lastActionTime = millis();

            oledMana.enable();

            Serial.print("lock mutex");
            showCurrentTime();

            if (checkForNight())
            {
                setLedIntensity(LED_BRIGHTNESS_MAX_NIGHT);
            }
            else
            {
                setLedIntensity(LED_BRIGHTNESS_MAX);
            }
            Serial.print("unlock mutex");

            if (oledMana.dimmed)
            {
                oledMana.fadeIn();
                delay(5);
            }
            inputDetected = false;

            vTaskDelay(pdMS_TO_TICKS(100));

            while (millis() - lastActionTime < DIM_DELAY)
            {
                // BUGFIX (display ownership on power transition): if the Battery
                // task takes over (USB unplugged -> battery mode), stop the hold
                // immediately instead of fading the display out DIM_DELAY seconds
                // later and fighting the Battery task, which now owns the display.
                if (batterySleepMode)
                {
                    break;
                }

                vTaskDelay(pdMS_TO_TICKS(5));

                if (useAllButtons() != None || useAllTouch().touched == true || inputDetected == true)
                {
                    inputDetected = false;
                    lastActionTime = millis();

                    if (!oledMana.ScreenEnabled)
                    {
                        oledMana.enable();
                    }

                    vTaskDelay(pdMS_TO_TICKS(5));
                }
            }

            // BUGFIX (display ownership on power transition): same as above -- if
            // battery mode took over during the hold, skip the post-hold dimming
            // (dimOledDisplay()/fadeOut()/dimLedDisplay()) and let the Battery
            // task own the display from here on.
            if (batterySleepMode)
            {
                continue;
            }

            if (WiFi.isConnected() && WiFi.SSID() == SSID1)
            {
                mmwaveState = getMmwaveState();
            }
            displayHoldUntil = millis() + DISPLAY_HOLD_DELAY;

            getLightLevel();
            dimOledDisplay();
            oledMana.fadeOut();
            dimLedDisplay(false);
        }
        else
        {
            eTaskState dimmingTaskState = eTaskGetState(dimmingTaskHandle);
            if (dimmingTaskState == eSuspended)
            {
                vTaskResume(dimmingTaskHandle);
            }
            delay(10);
        }
    }
}

void dimmingTask(void *pvParameters)
{
    unsigned long previousMillisDimming = 0;
    unsigned long intervalDimming = 1000;

    unsigned long previousMillisLight = 0;

    unsigned long previousMillisState = 0;
    unsigned long intervalState = 30000;

    while (true)
    {
        dimmingTaskRunning = true;
        unsigned long currentMillis = millis();

        if (currentMillis - previousMillisLight >= intervalDimming)
        {
            getLightLevel();
            previousMillisLight = currentMillis;
        }

        if (currentMillis - previousMillisState >= intervalState && WiFi.isConnected() && WiFi.SSID() == SSID1)
        {
            mmwaveState = getMmwaveState();
            previousMillisState = currentMillis;
            delay(100);
        }

        if (currentMillis - previousMillisDimming >= intervalDimming)
        {
            previousMillisDimming = currentMillis;

            // BUGFIX (display turns off ~1 s after an input-wake in battery mode):
            // wakeUpAndRestoreState() fades the display in and resumes this task,
            // but oledWakeupTask yields all input while batterySleepMode is active
            // (see its BUGFIX above) and therefore never sets displayHoldUntil.
            // Running dimOledDisplay()/dimLedDisplay() here killed the display on
            // the first 1 s cycle after every wake (dark-room path AND the inverted
            // keep-on branch). While the battery sleep state machine is active the
            // Battery task owns the display, so skip dimming entirely here.
            if (batterySleepMode)
            {
                maxBrightness = false;
            }
            else
            {
                dimLedDisplay(true);
                dimOledDisplay();
                maxBrightness = false;

                Serial.println("dimming OLED accordingly: " + String(lightLevel));
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool shouldTurnOffOled(int lux)
{
    if (millis() < displayHoldUntil)
    {
        return false;
    }

    static const int onThreshold = OLED_DISABLE_THRESHOLD + 10;
    static bool isDisplayOff = false;

    if (isDisplayOff && lux >= onThreshold)
    {
        isDisplayOff = false;
    }
    else if (!isDisplayOff && lux < OLED_DISABLE_THRESHOLD)
    {
        isDisplayOff = true;
    }

    return isDisplayOff;
}

float previousLightLevel = 0.0;

void dimOledDisplay()
{
    if (shouldTurnOffOled(lightLevel) == true || (mmwaveState == 0 && WiFi.SSID() == SSID1 && mmwaveState != 3 && WiFi.isConnected() == true))
    {
        oledMana.disable();

        if (oledMana.dimmed == false)
        {
            oledMana.fadeOut();
            delay(50);
        }
        delay(50);
    }
    else
    {
        oledMana.enable();

        if (oledMana.dimmed == false)
        {
            oledMana.fadeOut();
        }
    }
}

static int ledLastBrightness = LED_BRIGHTNESS_MIN;

int mapLedWithHysteresis(uint16_t lightLevel)
{
    uint8_t maxBright = !checkForNight()
                            ? LED_BRIGHTNESS_MAX
                            : LED_BRIGHTNESS_MAX_NIGHT;

    lightLevel = constrain(
        lightLevel,
        LED_DIM_THRESHOLD,
        LED_MAP_MAX_LIGHT);

    float normalized =
        (float)(lightLevel - LED_DIM_THRESHOLD) /
        (float)(LED_MAP_MAX_LIGHT - LED_DIM_THRESHOLD);

    normalized =
        log10f(1.0f + normalized * 9.0f);

    uint8_t newBrightness =
        LED_BRIGHTNESS_MIN +
        normalized * (maxBright - LED_BRIGHTNESS_MIN);

    newBrightness = constrain(
        newBrightness,
        LED_BRIGHTNESS_MIN,
        maxBright);

    if (abs(newBrightness - ledLastBrightness) >= LED_HYSTERESIS)
    {
        ledLastBrightness = newBrightness;
    }

    return ledLastBrightness;
}

bool disableHysteresisState = false;

void dimLedDisplay(bool checkForOff)
{
    // BUGFIX (random max brightness): the old `if (lightLevel < 5000)` gate had
    // no else branch — once lightLevel reached >= 5000 (easy with a corrupted
    // sensor read amplified by the driver's compensation polynomial) ALL
    // dimming was skipped and the 7-seg display froze at whatever intensity was
    // set last (often MAX right after an input boost). Clamp into a sane range
    // instead of skipping: values above the mapping ceiling saturate to the same
    // full brightness the gate intended, but the disable/hysteresis bookkeeping
    // keeps running, so the display can never stay frozen. The clamp also keeps
    // the float -> uint16_t conversion in mapLedWithHysteresis() in range.
    const float lux = constrain(lightLevel, 0.0f, 10000.0f);

    if (xSemaphoreTake(LedMut, portMAX_DELAY))
    {
        if (disableHysteresisState)
        {
            if (lux > LED_DISABLE_THRESHOLD + 6)
                disableHysteresisState = false;
        }
        else
        {
            if (lux <= LED_DISABLE_THRESHOLD - 0.5 && checkForNight())
                disableHysteresisState = true;
        }

        if (disableHysteresisState && checkForOff == true)
        {
            if (millis() < displayHoldUntil)
            {
                xSemaphoreGive(LedMut);
                return;
            }
            
            if (lockI2C())
            {
                LedDisplay.clear();
                unlockI2C();
            }
            LedDisplayOn = false;
        }
        else if (lux > LED_DIM_THRESHOLD)
        {
            LedDisplayOn = true;
            uint8_t brightness = mapLedWithHysteresis(lux);
            setLedIntensity(brightness);
            Serial.println("Brightness of Led display " + String(brightness));
        }
        else
        {
            LedDisplayOn = true;
            setLedIntensity(0);
            Serial.println("Brightness of Led display 0");
        }

        xSemaphoreGive(LedMut);
    }
}

bool checkForNight()
{
    if (isWeatherAvailable == false)
    {
        time_t currentTime = now();
        // BUGFIX (random max brightness on Sundays): TimeLib weekday() returns
        // 0-6 with 0 = Sunday, so the old `weekday() - 1` indexed alarms[-1] on
        // Sundays — an out-of-bounds read whose fresh garbage every second made
        // checkForNight() (and thus the LED brightness cap 15<->7 and the OLED
        // fade contrast) flip randomly. Map Sunday to index 6 (indices 0-5 keep
        // their Mon-Sat behavior); no more OOB access.
        int weekdayIndex = (weekday(currentTime) == 0) ? 6 : weekday(currentTime) - 1;

        int currentHour = hour();

        if ((alarms[weekdayIndex].hours == 0 && alarms[weekdayIndex].minutes == 0) && alarms[weekdayIndex].enabled == false)
        {
            if (currentHour >= 23 || currentHour < 10)
            {
                return true;
            }
            else
                return false;
        }
        else
        {
            if (currentHour >= 23 || currentHour < alarms[weekdayIndex].hours)
            {
                return true;
            }
            else
                return false;
        }
    }
    else
    {
        return !currentWeatherData.isDay;
    }
}

int getMmwaveState()
{
    // New light hub API (cyd_milighthub): GET /api/state returns
    // {"on":..., "mmwave":<enabled>, "presence":<state-machine-latched detection>, ...}.
    // "presence" is the filtered mmWave state (set by the hub's state machine).
    String url = String(LIGHT_IP) + "api/state";
    String jsonString;
    const int maxRetries = 3;

    for (int attempt = 0; attempt < maxRetries; ++attempt)
    {
        jsonString = getStringRequest(url);

        if (jsonString.length() > 0)
        {
            break;
        }
        else
        {
            Serial.println("Failed to fetch data, retrying...");
            delay(1000);
        }
    }

    if (jsonString.length() == 0)
    {
        Serial.println("Failed to fetch data after multiple attempts.");
        return 3;
    }

    JsonDocument jsonDoc;
    DeserializationError error = deserializeJson(jsonDoc, jsonString);

    if (error)
    {
        Serial.print("deserializeJson() returned ");
        Serial.println(error.c_str());
        return 3;
    }

    if (!jsonDoc["presence"].is<bool>())
    {
        Serial.println("No presence field in hub state");
        return 3;
    }

    if (jsonDoc["presence"].as<bool>())
    {
        Serial.println("Detected mmWave");
        return 1;
    }

    Serial.println("Not Detected mmWave");
    return 0;
}

float getLightLevel()
{
    static uint32_t lastRead = 0;
    static uint32_t highReadingStart = 0;

    const uint32_t READ_INTERVAL = 400;
    const uint32_t HIGH_CONFIRM_TIME = 2000;
    // BUGFIX (random max brightness): a corrupted/failed VEML6030 read used to
    // poison the EMA: readGain() decode failures return UNKNOWN_ERROR (-1),
    // which the old "lower readings are accepted immediately" rule dragged
    // lightLevel toward, and the driver's datasheet-extrapolated
    // _luxCompensation() polynomial turns a garbage 16-bit value into 10^4-10^8
    // "lux", latching lightLevel >= 5000 and freezing dimLedDisplay() at max.
    // Reject non-finite/negative readings outright and clamp the rest to a
    // physically sane ceiling (the LED mapping saturates at LED_MAP_MAX_LIGHT
    // = 100 lux anyway, so nothing is lost for the UI).
    const float MAX_VALID_LUX = 10000.0f;

    if (millis() - lastRead >= READ_INTERVAL)
    {
        lastRead = millis();

        // BUGFIX: readLight() performs several I2C transactions (gain, integ
        // time, data register) and this function runs from three tasks
        // concurrently; wrap the whole read in the shared I2C mutex so the
        // register reads can't interleave into corrupted values.
        float currentLightLevel = NAN;
        if (lockI2C())
        {
            currentLightLevel = lightMeter.readLight();
            unlockI2C();
        }

        if (isfinite(currentLightLevel) && currentLightLevel >= 0.0f)
        {
            currentLightLevel = constrain(currentLightLevel, 0.0f, MAX_VALID_LUX);
            bool acceptReading = false;

            // Lower readings are accepted immediately
            if (currentLightLevel <= lightLevel)
            {
                acceptReading = true;
                highReadingStart = 0;
            }
            else
            {
                // Higher readings need confirmation
                if (highReadingStart == 0)
                {
                    highReadingStart = millis();
                }
                else if (millis() - highReadingStart >= HIGH_CONFIRM_TIME)
                {
                    acceptReading = true;
                    highReadingStart = 0;
                }
            }

            // Apply exponential moving average
            if (acceptReading)
            {
                lightLevel = (LIGHT_ALPHA * currentLightLevel) +
                             ((1.0f - LIGHT_ALPHA) * lightLevel);
            }
        }
    }

    return lightLevel;
}

void initLightSensor()
{
    if (lightMeter.begin(Wire))
        Serial.println("Ready to sense some light!");
    else
        Serial.println("Could not communicate with the sensor!");

    lightMeter.setGain(1);
    lightMeter.setIntegTime(400);

    Serial.println("Reading settings...");
    Serial.print("Gain: ");
    float gainVal = lightMeter.readGain();
    Serial.print(gainVal, 3);
    Serial.print(" Integration Time: ");
    int timeVal = lightMeter.readIntegTime();
    Serial.println(timeVal);
}

void disableLightSensor()
{
    lightMeter.enablePowSave();
    Serial.println("Placed light sensor into low-power mode.");
}

void enableLightSensor()
{
    lightMeter.disablePowSave();
    delay(10);
    Serial.println("Woke up light sensor and restored normal mode.");
}