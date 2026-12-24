#include "battery.h"
#include "rtcMem/rtcMem.h"
#include "esp_pm.h"
#include "esp_wifi.h"
#include <mutex>

int batteryPercentage;
float batteryVoltage;

bool powerConnected = false;
bool charging = false;
bool wentToSleep = false;

bool batterySleepMode = false;
bool wokeUp = true;

TaskHandle_t batteryTaskHandle = NULL;

void enableSleep();
void initSleep();
void enableAllSensors();
void disableAllSensors();
void manageBattery(void *parameter);
void controlCharger();
void wakeUpAndRestoreState();

void enableAllSensors()
{
  enableColorSensor();
  enableLightSensor();
  enablePressureSensor();
  enableTempSensor();
  setTouchNormalPower();
  rM.gpioExpander.setDefaultPinStates();
}

void disableAllSensors()
{
  disableColorSensor();
  disableLightSensor();
  disablePressureSensor();
  disableTempSensor();
  setTouchLowPower();
  rM.gpioExpander.enterLowPowerState();
}

void wakeUpAndRestoreState()
{
  enableAllSensors();

  vTaskResume(TimeTask);
  vTaskResume(alarmTaskHandle);

  if (!ringing)
  {
    vTaskResume(menuTaskHandle);
    // BUGFIX (core asymmetry): oledWakeupTask and dimmingTask are suspended by
    // enableSleep() but were only ever resumed on the AC-reconnect path, so after
    // a battery wake they stayed suspended and the OLED could never come back up.
    vTaskResume(oledWakeupTaskHandle);
    vTaskResume(dimmingTaskHandle);
  }

  oledMana.enable();
  // BUGFIX (display never turns on): enable() only sends DISPLAYON and does not
  // touch SETCONTRAST, so the panel came back up stuck at MIN_CONTRAST left behind
  // by the fadeOut() in enableSleep(). fadeIn() restores the contrast.
  oledMana.fadeIn();
  enableLedDisplay();

  wokeUp = true;
}

void createBatteryTask()
{
  xTaskCreate(
      manageBattery,
      "Battery",
      4096,
      NULL,
      3,
      &batteryTaskHandle);
}

bool checkPower()
{
  int chargingState = rM.gpioExpander.digitalRead(MCP_5V);

  Serial.print("Charging State: ");
  Serial.println(chargingState);

  powerConnected = (chargingState == HIGH);

  return powerConnected;
}

void manageBattery(void *parameter)
{
  // BUGFIX: use the BAT_CHE_INTERVAL constant instead of a hard-coded 15000
  // that duplicated it (a change to the constant would not have taken effect).
  const unsigned long batCheInterval = BAT_CHE_INTERVAL;

  unsigned long lastRunBatChe = 0;
  unsigned long batterySettingsTime = 0;
  unsigned long wakeupTime = 0;
  unsigned long initialWakeupTime = 0;

  bool setPowerSettings = true;
  bool waitingForPower = false;
  bool waitForInput = false;

  powerConnected = checkPower();
  batteryVoltage = getBatteryVoltage();
  controlCharger();

  while (true)
  {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));

    unsigned long now = millis();

    if (now - lastRunBatChe >= batCheInterval)
    {
      lastRunBatChe = now;

      batteryVoltage = getBatteryVoltage();
      // BUGFIX (B1): powerConnected was only read once before the loop, so a
      // missed MCP 5V interrupt meant USB plug-in was never detected. Re-poll it
      // here (the MCP interrupt remains the fast path; this is the safety net).
      powerConnected = checkPower();

      if (powerConnected)
      {
        controlCharger();
      }
    }

    if (powerConnected)
    {
      if (!setPowerSettings)
      {
        Serial.println("Setting power settings (AC Mode)");

        batterySleepMode = false;
        waitingForPower = false;
        waitForInput = false;
        setPowerSettings = true;

        wakeUpAndRestoreState();
        vTaskResume(oledWakeupTaskHandle);
        vTaskResume(dimmingTaskHandle);

        esp_wifi_start();
      }

      if (!WiFi.isConnected() && !WifiTaskRunning)
      {
        esp_wifi_start();

        Serial.println("Launching WiFi task");

        createWifiTask();
      }

      continue;
    }

    if (setPowerSettings)
    {
      Serial.println("Setting battery settings (Low-Power DFS Mode)");

      turnOffWifi();
      esp_wifi_stop();
      esp_wifi_deinit();

      rM.gpioExpander.setPinState(
          MCP_CHARGER_CONTROL_PIN,
          false);

      batterySettingsTime = now;

      waitingForPower = true;
      setPowerSettings = false;
      // BUGFIX (battery-init display flash/off): batterySleepMode was left false
      // for the whole 30 s waitingForPower window, so the display-ownership
      // guards in oledWakeupTask ("yield while batterySleepMode") and dimmingTask
      // ("skip dimming while batterySleepMode") did not apply. oledWakeupTask
      // grabbed the input and boosted brightness while dimmingTask -- kept
      // running because the repeated wakeUpAndRestoreState() calls below kept
      // resuming it -- faded the panel out / disabled it ~1 s later: the display
      // flashed on input and went off (dark room) or straight back down
      // (bright room). Mark battery mode active from the moment the battery
      // settings are applied so those tasks yield, exactly as they do once the
      // sleep state machine is running.
      batterySleepMode = true;
      waitForInput = false;
      // Seed the awake-window timers: the batterySleepMode section is skipped
      // while waitingForPower is true (see the gating below), so when the grace
      // window ends these must not make the 5 s TIMER_WAKUP_TIME fire
      // immediately (wakeupTime/initialWakeupTime start at 0).
      wakeupTime = now;
      initialWakeupTime = now;

      maxBrightness = false;
      inputDetected = false;
    }

    if (waitingForPower)
    {
      bool input =
          (useAllButtons() != None) ||
          useAllTouch().touched ||
          inputDetected ||
          ringing;

      if (input)
      {
        inputDetected = false;

        // BUGFIX (battery-init display flash/off): refresh the auto-off hold.
        // displayHoldUntil was never set in this window, so shouldTurnOffOled()
        // (and dimLedDisplay's hold check) had no protection and could kill the
        // display ~1 s after the wake even though the grace window is still open.
        displayHoldUntil = millis() + DISPLAY_HOLD_DELAY;

        // BUGFIX (battery-init display flash/off): run the full wake sequence
        // only on the FIRST input of the session. It used to run on every 100 ms
        // poll while any input was peeked, and every wakeUpAndRestoreState()
        // call resumed dimmingTask -- which oledWakeupTask had deliberately
        // suspended for its brightness hold -- re-arming the dim/disable fight.
        if (!waitForInput)
        {
          waitForInput = true;

          wakeUpAndRestoreState();

          setLedIntensity(2);
          showCurrentTime();
        }
        else if (oledMana.dimmed || !oledMana.ScreenEnabled)
        {
          oledMana.enable();
          oledMana.fadeIn();
        }

        batterySettingsTime = now;
      }

      // BUGFIX (B2): was hard-coded to 3000, ignoring BATTERY_WAIT_TIMEOUT (30000),
      // so the device slept ~3s after power loss instead of the intended 30s window.
      if (now - batterySettingsTime >= BATTERY_WAIT_TIMEOUT)
      {
        waitingForPower = false;
        batterySleepMode = true;

        Serial.println("Battery mode active");

        syncESP32RTC();

        bool pendingInput =
            (useAllButtons() != None) ||
            useAllTouch().touched ||
            inputDetected ||
            ringing;

        if (!pendingInput)
        {
          enableSleep();

          now = millis();
          wakeupTime = now;
          initialWakeupTime = now;
          waitForInput = false;

          continue;
        }

        wakeupTime = now;
        initialWakeupTime = now;
        waitForInput = true;
      }
    }

    // BUGFIX (battery-init display flash/off): while the 30 s waitingForPower
    // grace window is running, do NOT fall into the batterySleepMode section:
    // its 5 s TIMER_WAKUP_TIME would cut the BATTERY_WAIT_TIMEOUT (30 s)
    // power-wait window short. The waitingForPower block above owns the window;
    // this section takes over once it ends (waitingForPower == false).
    if (!batterySleepMode || waitingForPower)
    {
      continue;
    }

    now = millis();

    bool input =
        (useAllButtons() != None) ||
        useAllTouch().touched ||
        inputDetected ||
        ringing;

    if (input)
    {
      inputDetected = false;

      // BUGFIX (display turns off ~1 s after an input-wake): the Battery task owns
      // the display while batterySleepMode is active, so it must also HOLD it on.
      // Refresh the auto-off hold and restore contrast if the panel got dimmed,
      // on EVERY input (not just the first of the session), so the display stays
      // visible for the whole awake window instead of fading out a second later.
      displayHoldUntil = millis() + DISPLAY_HOLD_DELAY;

      if (!waitForInput)
      {
        Serial.println("Input detected during battery mode");

        wakeUpAndRestoreState();

        waitForInput = true;

        setLedIntensity(2);
        showCurrentTime();
      }
      else if (oledMana.dimmed || !oledMana.ScreenEnabled)
      {
        oledMana.enable();
        oledMana.fadeIn();
      }

      wakeupTime = now;
    }

    if (now - initialWakeupTime >= MAX_AWAKE_HARD_LIMIT)
    {
      Serial.println("Hard 5-minute awake limit reached");

      waitForInput = false;

      enableSleep();

      now = millis();
      wakeupTime = now;
      initialWakeupTime = now;

      continue;
    }

    if (!waitForInput)
    {
      if (now - wakeupTime >= TIMER_WAKUP_TIME)
      {
        Serial.println("No input with timer, going back to sleep");

        enableSleep();

        now = millis();
        wakeupTime = now;
        initialWakeupTime = now;

        continue;
      }
    }
    else
    {
      if (now - wakeupTime >= GPIO_WAKUP_TIME)
      {
        Serial.println("No input with active session, going back to sleep");

        waitForInput = false;

        enableSleep();

        now = millis();
        wakeupTime = now;
        initialWakeupTime = now;

        continue;
      }
    }
  }
}

void controlCharger()
{
  bool newChargingState = charging;

  if (charging && batteryVoltage >= BATT_TARGET_VOLTAGE)
  {
    newChargingState = false;

    Serial.println("Charging stopped (target voltage reached).");
  }
  else if (!charging &&
           batteryVoltage <= (BATT_TARGET_VOLTAGE - BATT_HYSTERESIS))
  {
    newChargingState = true;

    Serial.println("Charging started (voltage dropped).");
  }

  if (newChargingState != charging)
  {
    charging = newChargingState;

    if (charging)
    {
      rM.gpioExpander.setPinPullUp(
          MCP_CHARGER_CONTROL_PIN,
          true);
    }
    else
    {
      rM.gpioExpander.setPinPullUp(
          MCP_CHARGER_CONTROL_PIN,
          false);
    }

    rM.gpioExpander.setPinState(
        MCP_CHARGER_CONTROL_PIN,
        charging);
  }

  Serial.print("Battery Voltage: ");
  Serial.print(batteryVoltage);
  Serial.print(" V - Charging: ");
  Serial.println(charging ? "ON" : "OFF");
}

uint64_t pinToMask(uint8_t pin)
{
  return ((uint64_t)1 << pin);
}

void initSleep()
{
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);

  esp_sleep_enable_ext1_wakeup(
      (1ULL << TOUCH_INTERRUPT) |
          (1ULL << MCP_INTERRUPT_PIN),
      ESP_EXT1_WAKEUP_ANY_LOW);

  long secondsToNextAlarm = getTimeUntilNextAlarm();

  if (secondsToNextAlarm > 0)
  {
    uint64_t sleepMicros =
        (uint64_t)secondsToNextAlarm * 1000000ULL;

    esp_sleep_enable_timer_wakeup(sleepMicros);

    Serial.printf(
        "Timer wakeup set for next alarm in %ld seconds.\n",
        secondsToNextAlarm);
  }
  else
  {
    Serial.println("No active alarms found. GPIO wake only.");
  }
}

void enableSleep()
{
  bool pendingInput =
      (useAllButtons() != None) ||
      useAllTouch().touched ||
      inputDetected ||
      ringing;

  if (pendingInput)
  {
    Serial.println("Sleep cancelled: input detected");
    wakeUpAndRestoreState();
    return;
  }
  if (!oledMana.dimmed)
  {
    oledMana.fadeOut();
  }

  oledMana.disable();
  disableLedDisplay();
  disableAllSensors();

  initSleep();

  wokeUp = false;

  vTaskSuspend(oledWakeupTaskHandle);
  vTaskSuspend(TimeTask);
  vTaskSuspend(dimmingTaskHandle);
  vTaskSuspend(alarmTaskHandle);
  vTaskSuspend(menuTaskHandle);

  pendingInput =
      (useAllButtons() != None) ||
      useAllTouch().touched ||
      inputDetected ||
      ringing;

  if (pendingInput)
  {
    wakeUpAndRestoreState();
    return;
  }

  Serial.println("Entering light sleep...");

  esp_err_t result = esp_light_sleep_start();

  wokeUp = true;

  if (result != ESP_OK)
  {
    Serial.printf(
        "Light sleep failed: %d\n",
        result);

    wakeUpAndRestoreState();
    return;
  }

  esp_sleep_wakeup_cause_t cause =
      esp_sleep_get_wakeup_cause();

  if (cause == ESP_SLEEP_WAKEUP_TIMER)
  {
    Serial.println("Light sleep wake: TIMER");
  }
  else if (cause == ESP_SLEEP_WAKEUP_EXT1)
  {
    uint64_t pins =
        esp_sleep_get_ext1_wakeup_status();

    Serial.printf(
        "Light sleep wake: EXT1 0x%llX\n",
        pins);
  }
  else
  {
    Serial.printf(
        "Light sleep wake: cause %d\n",
        cause);
  }

  wakeUpAndRestoreState();

  syncTimeLibWithRTC();
  checkAlarms();

  // BUGFIX (B3): do NOT clear inputDetected here. It holds the input that woke us
  // (e.g. the button press); clearing it made manageBattery miss the wake and go
  // straight back to sleep. The consumers (manageBattery / oledWakeupTask) clear
  // it themselves once they have handled it.

  delay(200);
}

double readVoltage(byte pin)
{
  // BUGFIX (ADC): configure the ADC explicitly instead of silently relying on
  // the Arduino core default. On ESP32-C6, ADC_11db is the deprecated alias
  // for 12 dB attenuation (the widest range), which is what the battery
  // divider needs. analogSetWidth() is NOT compiled for ESP32-C6, so the bit
  // width stays at the core default (12-bit). Done once via a static guard.
  static bool adcConfigured = false;
  if (!adcConfigured)
  {
    analogSetAttenuation(ADC_11db);
    adcConfigured = true;
  }

  // BUGFIX (ADC): use the ESP-IDF calibrated reading (analogReadMilliVolts)
  // instead of a hand-rolled 4th-order polynomial. The polynomial was copied
  // from a different chip's ADC curve and is wrong for the ESP32-C6; the
  // calibration driver compensates for the 1000-1200 mV Vref spread.
  // (Noise filtering is done over TIME in getBatteryVoltage(), not here -- this
  // returns a single calibrated reading.)
  return (double)analogReadMilliVolts(pin);
}

float getBatteryVoltage()
{
  // Overtime moving average: smooth the battery voltage across readings taken
  // over time -- NOT across samples taken within one instant. A new raw sample
  // is only taken every VOLTAGE_SAMPLE_INTERVAL_MS (so the values in the window
  // are spread over time), and the last VOLTAGE_AVG_SAMPLES of them are averaged.
  // Mutex-protected: the battery task (charger loop) and the UI tasks both call
  // this, potentially concurrently.
  static float history[VOLTAGE_AVG_SAMPLES];
  static int count = 0;
  static int index = 0;
  static unsigned long lastSampleMs = 0;
  static bool seeded = false;
  static std::mutex avgMut;

  std::lock_guard<std::mutex> lock(avgMut);

  unsigned long now = millis();
  if (!seeded || (now - lastSampleMs) >= VOLTAGE_SAMPLE_INTERVAL_MS)
  {
    double milliVolts = readVoltage(VOLTAGE_DIVIDER_PIN);
    // Calibration offset: SUBTRACTED from the calibrated millivolt reading
    // before the divider scaling (see defines.h / BUGS.md #95).
    milliVolts -= ADC_OFFSET;
    float rawVoltage = (float)(milliVolts / ADC_VOLTAGE_DIVIDER);

    history[index] = rawVoltage;
    index = (index + 1) % VOLTAGE_AVG_SAMPLES;
    if (count < VOLTAGE_AVG_SAMPLES)
    {
      count++;
    }
    lastSampleMs = now;
    seeded = true;
  }

  float sum = 0.0;
  for (int i = 0; i < count; i++)
  {
    sum += history[i];
  }
  return sum / count;
}

int getBatteryPercentage()
{
  // BUGFIX (#36): read a fresh voltage instead of the global batteryVoltage,
  // which is only refreshed every 15 s by the battery task (and was 0 before
  // the first battery-task run / after deep-sleep wake), making the UI show 0%.
  float voltage = getBatteryVoltage();

  int percentage =
      ((voltage - MIN_VOLTAGE) /
       (MAX_VOLTAGE - MIN_VOLTAGE)) *
      100.0;

  percentage = min(percentage, 100);

  if (percentage < 0)
  {
    percentage = 0;
  }

  return percentage;
}
