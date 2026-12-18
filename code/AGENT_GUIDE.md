# Agent Guide — esp32c6-alarm-clock-V2

Orientation for AI agents working on this firmware. Read this before editing. A
static-analysis bug catalog lives in **`BUGS.md`** (fixed items are struck through
with ✅). This guide tells you how the thing is actually wired so you don't break it.

---

## 1. What this is

A battery-powered **ESP32-C6 alarm clock** with:
- 128×128 grayscale **SSD1327 OLED** (Adafruit-GFX based)
- **AS1115** 7-segment LED "clock" display
- 3 physical buttons + a 7-key **AT42QT2120** capacitive touch panel + APDS9960 (gesture/proximity)
- MCP23018 **I²C GPIO expander** that multiplexes buttons, charger control, LEDs, and the interrupt line
- SHT4x (temp/humidity), BMP280 (pressure/altitude), VEML6030 (ambient light), APDS9960 (color/proximity)
- Buzzer, Wi-Fi (Open-Meteo weather + NTP time), OTA, LittleFS persistence, and a light-sleep power manager.

Target MCU: **ESP32-C6 (RISC-V, single core, `ARDUINO_RUNNING_CORE=1`)**. 4 MB flash.

---

## 2. Build / flash

- **PlatformIO** project (`platformio.ini`), env `esp32c6`, board `esp32-c6-devkitm-1`.
- Frameworks: **espidf + arduino** hybrid. ESP-IDF v5.5.2, Arduino-esp32 3.3.5.
- `src/CMakeLists.txt` glob-compiles every `src/**/*.{c,cpp,h}` into one IDF component.
  There are **no per-directory include paths** — that's why some headers do
  `#include "defines.h"` (relies on the component root being on the include path) while
  others use `"../../defines.h"`. Both styles work; don't "fix" one to match the other blindly.
- Partitions: `partition.csv` (factory app + littlefs + nvs + coredump).
- USB CDC on boot is enabled (`ARDUINO_USB_CDC_ON_BOOT=1`), monitor at 115200.
- **Do not try to compile from this repo state** unless asked; the task that produced
  `BUGS.md` was static-only. If you do build, expect many `-Wunused` warnings (they are
  enabled but not errors).

Secrets live in `src/confidential.h` (Wi-Fi creds, LAN IPs, weather coords). A sanitized
`confidential-template.h` exists. **Never commit real values; never paste them into logs.**

---

## 3. Boot sequence (`src/main.cpp`)

`setup()` order matters:
```
initHardware()          // Serial, I2C, OLED, MCP expander, buttons, touch, buzzer,
                        //   LED display, all sensors, gesture task, RTC time, LittleFS,
                        //   CPU freq + esp_pm light-sleep config
createWifiTask()        // async Wi-Fi connect (retries every 30s)
checkForRunOta()        // if UP button held OR ota flag set -> blocking OTA loop forever
createLedDisplayTask()  // TimeTask (clock) + LedTask (brightness)
createDimmingTask()     // dimmingTask + oledWakeupTask  (the display power managers)
initialzeAlarmArray(); readAlarms()
createAlarmTask()       // checkAlarmsTask (fires checkAlarms() each minute change)
initMenus()             // builds menu data + spawns menuTask
createTempTask(); createPressureTask(); createLightTask()   // chart sampling tasks
createBatteryTask()     // manageBattery (power/sleep state machine)
oled.invertDisplay(false)
loop(): delay(10000)    // loopTask is otherwise idle; everything runs in RTOS tasks
```

**Weather + NTP tasks are NOT created here.** They are created lazily from the Wi-Fi
event handler `WiFiEvent()` on `ARDUINO_EVENT_WIFI_STA_GOT_IP` (guarded by `tasksLaunched`).
If Wi-Fi never associates, time comes from RTC and weather stays unavailable.

---

## 4. Task map & priorities

FreeRTOS task priorities (higher = more important). Several tasks **suspend/resume each
other** — this is the single most dangerous area of the codebase (see `BUGS.md` battery
section). Keep a mental stack of who suspends whom.

| Task | Priority | File | Role |
|---|---|---|---|
| `WiFiTask` | 10 | WiFi/WiFi.cpp | connect/retry loop |
| `buttonTask` | 12 | buttons/buttons.cpp | debounces MCP button interrupts; **self-suspends** until next IRQ |
| `touchTask` | 12 | touch/touch.cpp | scans touch; **self-suspends** when idle |
| `GestureTask` | 12 | gestures/gestures.cpp | gesture/proximity; **self-suspends** until MCP APDS IRQ |
| `TimeTask` | 1 | LedDisplay | updates LED clock each minute |
| `LedTask` | 0 | LedDisplay | brightness ramp (currently broken, BUGS #7) |
| `menuTask` | 3 | oledDisplay/interface.cpp | main UI loop; **suspended by alarm & by enableSleep** |
| `Battery` | 3 | battery/battery.cpp | power + light-sleep state machine |
| `DimTask` (dimmingTask) | 1 | sensors/lightSensor | ambient-light dimming; suspended/resumed by oledWakeupTask & enableSleep |
| `InputOledTask` (oledWakeupTask) | 3 | sensors/lightSensor | wakes OLED on input, fades in/out; **yields all input while `batterySleepMode`** (see §4) |
| `Alarms` | 1 | alarms/alarms.cpp | minute tick -> checkAlarms |
| `ringAlarm` | 4 | alarms/alarms.cpp | transient; suspends menuTask while ringing |
| `TempTask`/`PressureTask`/`lightTask` | 1 | sensors/* | chart ring-buffer sampling |
| `Syncing Weather` | 1 | weather/weather.cpp | periodic Open-Meteo sync |
| `SyncTimeTask` | 1 | NTP/NTP.cpp | NTP resync |
| `OLED_Orbit_Task` | 1 | display/display.cpp | 1px display offset every hour |
| `httpOnTask`/`httpOffTask`/`httpToggleTask` | 1 | alarms/alarms.cpp | transient one-shot light-hub HTTP calls spawned by `ringAlarm` (`httpOffTask` waits 5 min first, then self-deletes) |
| `LED_Off_Task` | 1 | hardware/hardware.cpp | auto-turns-off the MCP room LEDs after `AUTO_OFF_DELAY_MS` (3 min); driven by task notifications (CMD_CANCEL/CMD_RESTART) from `toggleLeds()` |

### The suspend/resume contract (READ BEFORE TOUCHING SLEEP CODE)
- `enableSleep()` (battery.cpp) suspends **5** tasks: `oledWakeupTaskHandle`, `TimeTask`,
  `dimmingTaskHandle`, `alarmTaskHandle`, `menuTaskHandle`.
- `wakeUpAndRestoreState()` must resume **all of them**. It now resumes TimeTask, alarm,
  and (if `!ringing`) menu + oledWakeup + dimming. **If you add a task to the suspend list,
  you MUST add a matching resume here or it will stay dead after a battery wake.**
- FreeRTOS `vTaskSuspend`/`vTaskResume` are **not ref-counted**: suspending an already
  suspended task is a no-op and one resume brings it back regardless of how many suspends
  happened. So the bug class is "suspended but never resumed on some path", not "double resume".
- `ringAlarm` independently suspends/resumes `menuTaskHandle`. `oledWakeupTask` independently
  suspends/resumes `dimmingTaskHandle`. These overlap with `enableSleep` — be careful.
- **Display-ownership rule (added by the B8 fix, keep it):** while `batterySleepMode` is
  true, the **Battery task owns the display**. `oledWakeupTask` sees `batterySleepMode`
  and yields all input (`continue`), and `dimmingTask` skips `dimOledDisplay()`/
  `dimLedDisplay()` entirely. The Battery task is then responsible for refreshing
  `displayHoldUntil` and calling `fadeIn()` on every input while awake. If you change
  either side of this rule, re-test the "display off 1 s after waking on battery" scenario.
- Note also that `oledWakeupTask` **resumes `dimmingTask` itself** on the idle path
  (`eTaskGetState == eSuspended`), so a dimmingTask suspended by `enableSleep` can come
  back without a full battery wake. Harmless today, but another thread in the bookkeeping.

---

## 5. Hardware abstraction quirks

### MCP23018 expander (`hardware/mcp23018/`)
- I²C address `0x27`. All buttons/charger/LEDs/interrupt route through it.
- `rM.gpioExpander` is the single instance; `rM` is `RTC_DATA_ATTR` so it **survives light
  sleep**. It contains a `std::mutex` (invalid across deep sleep, fine for light sleep).
- **Pin numbering is the expander's pins, NOT ESP GPIOs.** `BACK_PIN 0`, `MENU_PIN 1`,
  `UP_PIN 2`, `DOWN_PIN 3`, `MCP_5V 4`, `MCP_CHARGER_CONTROL_PIN 5`, `MCP_INTERRUPT_PIN 5`
  (⚠️ same expander pin used as both charger control and the ESP interrupt source — see
  BUGS #21/#46), `APDS9960_INT 6`, LED pins 8–11.
- `buttonRead(pin)` returns `!digitalRead(pin)` — buttons are **active-low with pull-ups**.
  `BUT_CLICK_STATE` is `HIGH` (i.e. "pressed").
- Interrupt flow: MCP pin change -> ESP `MCP_INTERRUPT_PIN` (GPIO5) -> `manageGpioExpanderInt()`
  ISR -> sets `interruptedButton=Unknown`, resumes `buttonTask` -> `buttonTask` calls
  `manageInterrupts()` to read cause. **The 5V cause returns early and can swallow a
  simultaneous button press (BUGS #44).**

### I²C (`hardware/i2c/`)
- Single shared `Wire` bus, `initI2C()` with retry. All sensor/expander access must go
  through `lockI2C()`/`unlockI2C()` (a mutex, 500 ms default timeout). `readRegister` etc.
  silently return 0 on lock failure — **check return values when correctness matters.**
- `deInitI2C()` sets `i2cInitCount=10` to permanently disable re-init for the session.

### Display (`hardware/display/`)
- `OrbitSSD1327` clamps out-of-range `drawPixel` instead of discarding (draws at y=-1 smears
  row 0 — BUGS #68). `OLED_MANAGER` wraps power/contrast with `oledMutex`, but **drawing
  (`clearDisplay`/`print`) happens outside the mutex** — concurrent tasks can tear the
  framebuffer (BUGS #49).
- `enable()` sends DISPLAYON but **does not restore contrast**; `fadeIn()` is the only contrast
  restore (callers: `oledWakeupTask`, `wakeUpAndRestoreState`, the input-wake branch of
  `manageBattery`). `enableSleep`->`fadeOut` sets `dimmed=true` and drops contrast to MIN.
  **Any new wake path must call `fadeIn()` or the screen is invisible.**
- Contrast thresholds and night variants are in `defines.h` (`MIN/MAX_CONTRAST[_NIGHT]`).
- **The OLED auto-off can be driven by mmWave presence, not just light level:**
  `dimOledDisplay()` also disables the panel when `mmwaveState == 0` and the device is on
  the configured home network (`WiFi.SSID() == SSID1`). `mmwaveState` comes from
  `getMmwaveState()` (lightSensor.cpp), which polls the light hub's `GET /api/state`
  and reads the `presence` field; it returns `3` on fetch/parse error (fail-open).
- `checkForNight()` indexes `alarms[weekday()-1]` to derive "night" from the weekday alarm
  — a live instance of the `[-1]` Sunday bug class (BUGS #1). Night caps LED brightness at
  `LED_BRIGHTNESS_MAX_NIGHT`.

### Buttons / touch / gestures
- Button states are the `inkButtonStates` enum (`None/Back/Menu/Up/Down/Long*`).
- A **hall switch** (`HALL_SWITCH`, GPIO 12) exists as an extra "stop alarm" input; `ringAlarm`
  polls `readHallSwitch()` each loop — but it is currently a **stub that always returns false**
  (BUGS #35). Wire it up there if the hardware feature is ever needed.
- `useButton()` consumes (clears) the pending state; `useAllButtons()` **peeks without
  clearing**; `useButtonBack()` consumes only Back/LongBack (and is called twice in
  `shouldExitLoop()`, which breaks LongBack — BUGS #8).
- `inputDetected` is a **global flag** set by button/touch/gesture drivers **and held true
  for the whole duration of `ringAlarm`** (so a ringing alarm counts as "input" to the
  battery state machine) and cleared by `manageBattery`/`oledWakeupTask`. `enableSleep()`
  deliberately does not clear it (B3 fix). It's racy by design — don't add more writers
  without thinking about who clears it.
- `combinations.cpp` detects multi-button chords but `executeCombination()` is empty, so
  2-button presses are silently swallowed (BUGS #25).

---

## 6. UI / menu system (`src/oledDisplay/`)

- `menuData data` is the global menu state. `interface.cpp` has `initMenus()`, `showMenu()`,
  `loopMenu()` (driven by `menuTask`), and a submenu stack `menuStack[MAX_STACK_SIZE]`.
  ⚠️ `MAX_STACK_SIZE` is **1** but `pushSubmenu()` bounds-checks `< 9` -> **buffer overflow on
  the 2nd nested push (BUGS #3)**. Don't add deep submenu nesting without fixing that.
- Menu entries are `entryMenu{ text, function, loopFunction, submenu, font }`. A `function`
  runs once on confirm; a `loopFunction` runs until `shouldExitLoop()`/`exitLoopFunction`.
- `showMainPage()` (mainPage.cpp) is the watch-face/screensaver carousel (6 pages + a
  "toaster" screensaver). It's driven from `startIdleAnimation()` while the menu is idle.
- **`weekday()`/`month()` conventions are a minefield.** TimeLib `weekday()` returns 0–6
  (0=Sunday) and `month()` returns 0–11. Much of the code assumes 1–7 / 1–12 and does
  `[x-1]`, producing `[-1]` accesses on Sunday/January (BUGS #1 — the single most pervasive
  bug class). **When touching date code, decide the convention explicitly and be consistent.**
- Alarm day array `Alarm.days[7]` is documented "Monday–Sunday" in the header but indexed
  Sunday-first at runtime (BUGS #10).

### Alarm ringing & light-hub control (`alarms/alarms.cpp` + `sensors/lightSensor`)
- `ringAlarm` (priority 4, transient) suspends `menuTask`, plays melodies on the buzzer
  (melody picked by time-of-day and touch state), toggles the room LEDs every 2 s,
  redraws its own screen every 100 ms, and **auto-exits after 30 minutes** without input.
- Input has a 1 s grace period at start. First input silences it; if the alarm has
  `lightOn` and Wi-Fi is up, a small **light option screen** (Turn OFF Light / Keep Prev
  State) is shown, then a matching light-hub call is made.
- **Light hub integration** ("cyd_milighthub" API, host = `LIGHT_IP` from confidential.h):
  - `GET {LIGHT_IP}api/state` -> JSON `{"on":..., "presence":...}` — used by
    `fetchInitialLightState()` (alarm) and `getMmwaveState()` (dimming).
  - `GET {LIGHT_IP}api/cmd?cmd=on|off|toggle` — `sendOn/Off/TogglePostRequest()` (despite
    the names they are GET requests; the `instant` parameter is ignored).
  - Everything is gated on `WiFi.SSID() == SSID1`; other networks are silently skipped.

---

## 7. Power / battery (`src/battery/battery.cpp`)

State machine in `manageBattery()` (Battery task, priority 3, ticks every 100 ms via
`ulTaskNotifyTake`):
- `powerConnected` polled via `checkPower()` (re-polled every 15 s — was once-per-boot, B1).
  On AC: full restore (`wakeUpAndRestoreState()` + extra resume of oledWakeup/dimming),
  Wi-Fi restarted/recreated. On power loss: Wi-Fi torn down (`turnOffWifi` + `esp_wifi_stop`),
  charger pin off, `inputDetected` cleared.
- **`waitingForPower` window:** after power loss the device stays awake for
  `BATTERY_WAIT_TIMEOUT` (30 s), watching for any input (buttons/touch/`inputDetected`/`ringing`).
  Input in this window wakes the display immediately (`wakeUpAndRestoreState`).
- **`batterySleepMode`:** `enableSleep()` fades out + disables OLED/LED, disables sensors,
  suspends 5 tasks, sets EXT1 wake (touch IRQ + MCP IRQ) **plus a timer to the next alarm**
  (`initSleep()` -> `getTimeUntilNextAlarm()`), then light-sleeps. Wake -> `wakeUpAndRestoreState()`
  + `syncTimeLibWithRTC()` + `checkAlarms()`.
- **Awake-session timers after a sleep wake** (all in `defines.h`, all `millis()`-based):
  - `GPIO_WAKUP_TIME` (30 s): how long an input-woken session stays awake.
  - `TIMER_WAKUP_TIME` (5 s): alarm-timer wake only gets a short grace window.
  - `MAX_AWAKE_HARD_LIMIT` (300 s): hard cap; force re-sleep no matter what.
  - Each input while awake refreshes `wakeupTime` and holds the display via
    `displayHoldUntil = millis() + DISPLAY_HOLD_DELAY` (30 s) so the dimming logic doesn't
    kill it (B8 fix).
- `enableSleep()` has a **double input check** (before and after suspending tasks) and
  cancels itself via `wakeUpAndRestoreState()` if input appeared meanwhile; it also recovers
  from `esp_light_sleep_start()` failure. `enableSleep()` deliberately does **not** clear
  `inputDetected` (B3) — consumers clear it.
- Charger control is hysteresis on `BATT_TARGET_VOLTAGE`/`BATT_HYSTERESIS` via
  `MCP_CHARGER_CONTROL_PIN` (`controlCharger()`, called on the 15 s tick while on AC).
- Battery voltage: external ADC path via `readVoltage()` polynomial on
  `VOLTAGE_DIVIDER_PIN` + `ADC_OFFSET` calibration; percentage is clamped 0–100.
- **Fixed recently (see BUGS.md "Battery deep-dive", marked ✅):** task suspend/resume
  asymmetry, missing `fadeIn()` on wake, `checkPower()` polling, 3 s vs 30 s timeout, the
  `inputDetected` wipe, and B8 (display off ~1 s after every input-wake — fixed via the
  display-ownership rule in §4). **B4–B7 remain** (design-level / alarm-side).

When editing sleep code, re-verify the suspend/resume contract in §4 and that every wake path
restores display contrast.

---

## 8. Persistence

- **Alarms:** `Flash/Flash.cpp` writes `/alarms.dat` on LittleFS. ⚠️ hour/minute are written as
  `int16_t` but the struct fields are `int` (BUGS #22), the EOF guard is 11 bytes vs a 14-byte
  record (BUGS #42), and slot indices are compacted on save/load (BUGS #52).
- **OTA flag:** NVS via `Preferences` namespace `"ota"`.
- `rtcMem` (`RTC_DATA_ATTR`) carries the MCP expander state across light sleep.

---

## 9. Conventions & gotchas for agents

1. **Match the existing style.** The code is pragmatic C++ with `Serial.println` debugging
   everywhere, `bool x == true` comparisons, and global state. Don't introduce heavy refactors
   or new frameworks; make minimal, local changes (that's what this repo's bug-fix pass did).
2. **Mark fixes.** Battery fixes are annotated with `// BUGFIX (…)` comments — keep that habit.
3. **Cross out bugs in `BUGS.md`** when you fix one (strikethrough + ✅ + one-line note), so
   the catalog stays trustworthy.
4. **Beware the three recurring bug classes:**
   - `weekday()/month()` off-by-one (`[-1]` on Sunday/January) — BUGS #1.
   - Task suspend/resume bookkeeping — §4 + battery section.
   - Shared globals without locking (`inputDetected`, `powerConnected`, `lightLevel`,
     `buttonPressed`, OLED framebuffer) — racy under the multitask design.
5. **Don't trust return values that are ignored** (`lockI2C`, `file.read`, `http` codes are
   sometimes unchecked). Add checks when your change depends on them.
6. **Preprocessor traps:** `#ifdef START_SOUND` is always true (macro defined);
   `MCP_GPIO_EXPANDER_DISABLE` is never defined so its `#if … == true` guard is dead
   (BUGS #23). `GESTURES_ENABLED false` correctly selects the proximity path in C++.
7. **No tests exist.** There is no CI and no test harness; verification is by reading and,
   if asked, building/flashing on real hardware. `backtrace.txt` is a real crash log
   (LoadProhibited) consistent with the NULL-task-handle / OOB bug classes.
8. **Icons are generated** (`icons/generated_icons/*`, built by `icons/build_icons.sh`).
   Don't hand-edit them; regenerate if icon changes are needed.

---

## 10. Where to look first for common tasks

| Task | Start here |
|---|---|
| Add/fix an alarm behavior | `alarms/alarms.cpp` (`checkAlarm`, `ringAlarm`) + `oledDisplay/menus/alarmMenu.cpp` |
| Display rendering / a new page | `oledDisplay/mainPage.cpp`, `oledDisplay/interface.cpp` (`showMenu`) |
| Power / sleep / wake | `battery/battery.cpp`, `hardware/sensors/lightSensor/lightSensor.cpp` (dimming) |
| A sensor reading | the matching `hardware/sensors/*` + remember `lockI2C()` |
| Buttons / touch input | `hardware/input/buttons/buttons.cpp`, `hardware/input/touch/touch.cpp` |
| Wi-Fi / weather / time | `WiFi/WiFi.cpp`, `weather/weather.cpp`, `NTP/NTP.cpp` |
| Alarm light control / mmWave presence | `alarms/alarms.cpp` (`ringAlarm`, `send*Request`), `hardware/sensors/lightSensor/lightSensor.cpp` (`getMmwaveState`, `dimOledDisplay`) |
| Room LEDs (MCP pins 8–11) | `hardware/hardware.cpp` (`turnOnLeds`/`turnOffLeds`/`toggleLeds` + `ledAutoOffTask`) |
| Persistence | `Flash/Flash.cpp` |
| Known bugs & their status | `BUGS.md` |