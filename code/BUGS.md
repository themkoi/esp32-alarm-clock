# Bug Report — esp32c6-alarm-clock-V2 (`./src`)

Static analysis of every source file in `./src`. Icons folder excluded as requested.
Severity: 🔴 critical (crash / memory corruption / feature broken), 🟠 major (wrong behavior), 🟡 minor (sloppy, latent, or cosmetic).

---

## 🔴 Critical

### 1. `weekday() - 1` off-by-one → out-of-bounds access every Sunday
`weekday()` in TimeLib returns **0–6 (0 = Sunday)**, but the code everywhere assumes 1–7.
- `src/alarms/alarms.cpp` — `checkAlarms()`: `int currentDay = weekday() - 1;` → on Sunday `currentDay == -1` and `alarms[i].days[-1]` is read. Because `days[-1]` overlaps the `enabled` field of the struct, alarms ring on Sundays based on the wrong memory. `getTimeUntilNextAlarm()` has the same bug (`currentDay = -1` makes `nowInSeconds` negative and `targetDay = (-1 + off) % 7` wrong), so "time until next alarm" is also wrong on Sundays.
- `src/hardware/sensors/lightSensor/lightSensor.cpp` — `checkForNight()`: `int weekdayIndex = weekday(currentTime) - 1; alarms[weekdayIndex]...` → on Sunday reads `alarms[-1]` (memory before the array) every second of the dimming loop. Crash / garbage night-mode decision.
- `src/functions.cpp` — `getCurrentMonthName()`: `month()` returns **0–11 (0 = January)**, but code does `months[monthIndex - 1]` → on January reads `months[-1]`. Garbage month name on the main page and alarm screen in January.
- `src/functions.cpp` — `getCurrentWeekdayName()`, `getShortCurrentWeekdayName()`: `weekdays[weekdayIndex - 1]` with weekday 0–6 → `weekdays[-1]` on Sunday (OOB read of a string-literal array → garbage weekday name every Sunday).
- `src/functions.cpp` — `getWeekdayName()`, `getShortWeekdayName()`, `getShorterWeekdayName()`, `getShortestWeekdayName()`: all index `[weekday - 1]` with no validation. Callers pass `weekday()` results (0–6) → Sunday underflow. (`getShortNextDay()` is the one function that handles this correctly-ish, but see #2.)

### 2. `getShortNextDay()` returns "Err" on Sundays
`src/functions.cpp` — `switch (dow)` handles cases 1–7, but `weekday()` returns 0 for Sunday, which falls into `default: return "Err";`. The forecast page (mainPage.cpp `showForecastPage`) shows "Err" instead of "Sun" every Sunday.

### 3. `menuStack` buffer overflow (`MAX_STACK_SIZE == 1` but bound check is `< 9`)
`src/oledDisplay/interface.cpp`:
- `Submenu *menuStack[MAX_STACK_SIZE];` with `MAX_STACK_SIZE = 1` (defines.h), but `pushSubmenu()` checks `if (stackPointer < 9)` and then writes `menuStack[stackPointer]`. The second nested push writes `menuStack[1]` — out of bounds — corrupting adjacent globals. The guard does not match the array size at all.

### 4. `addMenuEntry()` uses the wrong (and out-of-bounds) stack slot
`src/oledDisplay/interface.cpp` — `addMenuEntry()` for the submenu branch reads `Submenu *prevSubmenu = menuStack[stackPointer + 1];` to check `maxMenus`. The currently displayed submenu is at `menuStack[stackPointer]`; `+1` is wrong and, when `stackPointer == 0` (the normal case), reads `menuStack[1]` out of bounds. Garbage `maxMenus` → random add success/failure.

### 5. `showSideText()` — `values[CELL_VERTICAL_COUNT]` overflow is *latent*, not active (corrected)
`src/oledDisplay/menus/charts.cpp` — `float values[CELL_VERTICAL_COUNT] = {0};` (size 3). The sampling loop steps by `stepper = bothSize / CELL_VERTICAL_COUNT`, so it runs ~3 times and `valuesCount` stays ≤ 3 — **with the current constants (`CHART_READINGS=55`, `CELL_VERTICAL_COUNT=3`) there is no overflow**. However the code is one constant-change away from a stack overflow: the guard `if (int(round(stepper)) == 0) stepper = 1;` does not bound the iteration count, and any future direct call with a smaller `bothSize`/larger cell count, or a floating-point edge where `3*stepper < bothSize`, writes `values[3]` out of bounds. Downgraded from critical to fragile-latent. (Also note the debug prints label `bothList[0]` as "Highest" and `bothList[bothSize-1]` as "Lowest" but the list was sorted ascending — comments are backwards.)

### 6. `manageKeys()` triggers page cycling when no key is pressed
`src/oledDisplay/mainPage.cpp` — `int keyPressed = -1; ... if (keyPressed <= 2) cyclePagesUp();` — the sentinel `-1` satisfies `<= 2`, so whenever the screensaver page is touched with **no** touch key active (or `manageKeys` is otherwise called with an empty `butoonsPressed[]`), it cycles pages anyway. Missing `keyPressed >= 0` check.

### ~~7. LED display brightness ramp never executes~~ — ✅ FIXED (`updateIntensity()` ramps from the real `currentIntensity` now; see #90)
`src/hardware/LedDisplay/LedDisplay.cpp` — `updateIntensity()`:
```cpp
currentIntensity = targetIntensity;          // <-- assigned BEFORE the loop
for (int i = currentIntensity; i != targetIntensity; i += step) { ... }
```
`currentIntensity` is set equal to `targetIntensity` first, so the loop body never runs; there is no fade/step ramp at all, and the loop's intent (incremental `setIntensity` calls) is dead code. Also `currentIntensity` is never given a defined initial value semantics (relies on zero-init).

### 8. `LongBack` can never exit a loop-function (double consumption)
`src/oledDisplay/interface.cpp` — `shouldExitLoop()`:
```cpp
useButtonBack() == Back || useButtonBack() == LongBack
```
`useButtonBack()` *consumes* the state on the first call. When the pending state is `LongBack`, the first call consumes it and returns `LongBack` (fails the `== Back` test), and the second call now sees `None` → returns false. So holding Back does not exit loop functions; only a short Back press does. Store the result once.

### 9. `refreshAlarmsSubmenu()` `memset`s objects containing `String`
`src/oledDisplay/menus/alarmMenu.cpp` — `memset(alarmsSubmenu->entries, 0, sizeof(entryMenu) * alarmsSubmenu->maxMenus);` — `entryMenu` contains `String text`, which owns a heap buffer. Zeroing the pointer leaks the old allocation and leaves the objects in an inconsistent state. Should assign empty Strings instead.

---

## 🟠 Major

### 10. Alarm day-of-week layout inconsistency (Monday-first vs Sunday-first)
`src/alarms/alarms.h` documents `days[7]` as "Monday to Sunday", but runtime code indexes with `weekday() - 1` (Sunday = 0, see #1) and the UI (`getAlarmEntryName`, `manageAlarms` day row via `getShorterWeekdayName(i + 1)` → "Su,Mo,Tu...") treats index 0 as Sunday. At least one of these is wrong; combined with #1 the whole day-selection feature misfires on Sunday and displays are inconsistent with what actually rings.

### 11. Alarm ring melody selection looks inverted
`src/alarms/alarms.cpp` — `ringAlarm()`: during 11:00–21:00 `selectedType = 0` → **quietMelody**; at night (22:00–10:59) `selectedType = 1` → the loud `melody1` (or `melody2` when touched). An alarm clock plays its loudest melody during the quietest hours — almost certainly the day/night mapping is swapped.

### 12. `checkAlarm()` can never ring two alarms at the same time
`src/alarms/alarms.cpp` — once `ringing == true` and `lastRingingHour/Minute` match the current time, the second alarm with the same HH:MM is skipped for the whole minute (`ringing == false || lastRingingMinute != currentMinutes || ...`). If two alarms share a time (e.g. weekdays + weekends on the same day/hour), one is silently dropped; also `lastRingingMinute/Hour` is a single global pair, so it blocks *any* alarm in that minute.

### 13. `syncDailyWeather()` / `syncCurrentWeather()` leak on failure
`src/weather/weather.cpp` — both functions `new` the struct and `return false` early when the HTTP fetch fails, without `delete` → heap leak every 30 s retry cycle, indefinitely while offline.

### 14. `checkForRunOta()` hangs forever without Wi-Fi and mis-parses the IP
`src/WiFi/ota.cpp`:
- `while (WiFi.status() != WL_CONNECTED) { delay(100); }` — if the UP button was held at boot (or OTA flag set) and no network is available, the device is bricked into this loop with no timeout/escape.
- `ipAddress.substring(ipAddress.length() - 2).toInt()` takes the last two *characters* of the IP string: for `192.168.88.105` it yields `"05"` → 5, and for an IP like `10.0.0.7` → `"0.7"` → 0. The LED display gets a wrong number.

### 15. Weather/time tasks are only ever created from the Wi-Fi event handler
`src/WiFi/WiFi.cpp` — `createWeatherTask()`/`createTimeTask()` run only inside `WiFiEvent()` on `ARDUINO_EVENT_WIFI_STA_GOT_IP`, and only if `WiFi.onEvent` was registered (`readOtaValue() == false`). If `readOtaValue()` is true when `connectToWiFi` runs, the event handler is never attached and NTP/weather never start for the whole session. Also, a 4 s + 1 s blocking `vTaskDelay` inside a Wi-Fi event callback is unsafe practice (blocks the event loop / can trip the event task watchdog).

### 16. Menu task suspend/resume counting can wedge the menu permanently
`src/alarms/alarms.cpp` (`ringAlarm` suspends `menuTaskHandle`) + `src/battery/battery.cpp` (`enableSleep()` suspends `menuTaskHandle`, `wakeUpAndRestoreState()` resumes it only `if (!ringing)`). If an alarm rings and then the battery manager puts the device to sleep (or vice-versa), the menu task gets suspended twice but resumed once → menu task stays suspended forever. Same pattern applies to `TimeTask`, `alarmTaskHandle`, `oledWakeupTaskHandle`, `dimmingTaskHandle`.

### 17. `dimOledDisplay()` else-branch logic is inverted / dead
`src/hardware/sensors/lightSensor/lightSensor.cpp`:
```cpp
oledMana.enable();
if (oledMana.dimmed == false) { oledMana.fadeOut(); }
```
`fadeOut()` returns immediately when `!dimmed`, and `fadeIn()` returns immediately when `!dimmed` — so this condition makes `fadeOut` a no-op exactly when it could work, and the intended "un-dim" path (`fadeIn`) is never called here. In the `if` branch, `oledMana.disable()` powers the panel off and *then* `fadeOut()` sends contrast commands to a dead display.

### 18. `convertWindDirection()` coverage gaps
`src/oledDisplay/menus/menus.cpp` — bands are 22.5–112.5 ("E"), 112.5–202.5 ("S"), 202.5–292.5 ("W"), and 292.5–337.5 returns `"-"`. The 292.5–337.5 wedge should be "NW"/"W" — returning `"-"` is wrong for 45° of compass directions; the E/S/W bands are also not centered correctly (E should end at 67.5+22.5=… i.e. 168.75 for 4-band, or the code intends 8 bands but implements 4 with a garbage tail).

### 19. `updateWeatherMenuDates()` off-by-one in day offset
`src/oledDisplay/menus/menus.cpp` — comment says "Indices 2 through 7 map to forecast days (+1 to +6)" but `int dayOffset = i - 1;` gives +1…+6 for indices 2…7 — wait, index 2 → dayOffset 1 → *tomorrow*, which matches `showCast1` → `displayWeatherCast(1)`. However the loop uses `getShortWeekdayName(weekday(targetTime))`, which underflows on Sunday (see #1), and the *text* is generated with `dayOffset = i - 1` while `displayWeatherCast(dayIndex)` uses `getNextDayName(dayIndex)` = `+dayIndex` days — index 2's label says "+1 day" but showCast1 shows... consistent only by accident; verify carefully — the label and the displayed weekday are computed from different conventions (see #1/#2), so on Sunday-adjacent days the labels disagree with the rendered pages.

### 20. `initSleep()` timer wakeup skips alarms that are 0 seconds away, and can sleep past an alarm
`src/battery/battery.cpp` — `if (secondsToNextAlarm > 0)`: `getTimeUntilNextAlarm()` returns `-1` for none but can legitimately return `0` (alarm in the current minute) → treated as "no alarms". More importantly, `getTimeUntilNextAlarm()` is computed from a possibly-wrong `currentDay` (#1) on Sundays, so the sleep timer wakes at the wrong time.

### 21. Charger-control pin collides with the expander interrupt pin
`src/defines.h` — `MCP_CHARGER_CONTROL_PIN 5` and `MCP_INTERRUPT_PIN 5` are the same expander pin (MCP pin 5 drives the ESP GPIO5 interrupt line, and is also toggled as charger control in `battery.cpp`). When `controlCharger()` toggles pin 5, it also generates the external interrupt the button task waits on (`manageGpioExpanderInt`), producing spurious wakeups / interrupt storms. Needs confirmation against the schematic, but as coded the two roles share one pin.

### 22. `readAlarms()`/`saveAlarms()` write `int` fields as 2 bytes
`src/Flash/Flash.cpp` — `alarms[i].hours` and `.minutes` are `int` (4 bytes) but are written/read with `sizeof(int16_t)` (2 bytes). On read, only the low half of the `int` is overwritten; the high half keeps whatever was there. Works by luck on little-endian with zero-initialized globals, but any heap-stale `Alarm` (e.g. after `addNewAlarm` on a reused slot with garbage) yields corrupted values. Types should match.

---

## 🟡 Minor / latent

### 23. Preprocessor conditionals are misleading / the disable switch never works (corrected)
`src/hardware/mcp23018/mcp23018.cpp:161` — `#if MCP_GPIO_EXPANDER_DISABLE == true && DEBUG == true`: `MCP_GPIO_EXPANDER_DISABLE` is never defined, so it expands to `0`, and `0 == true(1)` is **false** → the early-`return false` never triggers. So the intended "disable expander" switch is dead code and can never be turned on by defining the macro to anything other than `1` (and even then only when `DEBUG` is also truthy). The real fragility: `#if true == true` (line ~246) makes `dumpAllRegisters()` run unconditionally on every init (serial spam), and `#ifdef START_SOUND` in hardware.cpp is always true because the macro is defined — the "uncomment to enable" comment is wrong, the boot sound always plays. (Note: `#if GESTURES_ENABLED == true` is fine because in C++ `true`/`false` are real keywords evaluating to 1/0, so `false == true` is correctly false.)

### 24. `deInitButtonTask()` will panic on NULL task handle
`src/hardware/input/buttons/buttons.cpp` — `eTaskGetState(buttonTask)` with no NULL check; the in-file comment even records the exact `assert failed: eTaskGetState ... (pxTCB)` panic from this. `backtrace.txt` in the repo shows a real LoadProhibited crash consistent with this class of bug. Currently unused, but a landmine.

### 25. Combinations feature silently swallows button presses
`src/hardware/input/buttons/combinations.cpp` — `executeCombination()` is empty (its only statement is a `return;`), yet `endCombinations()` returns true for *any* two-button press and `longButtonCheck()` then returns without setting any button state. Accidental double-presses are simply discarded; the "combination" machinery does nothing.

### 26. `longButtonCheck()` timing types
`src/hardware/input/buttons/buttons.cpp` — `int startime = millis(); int elapsedtime = ...;` — `int` (signed 32-bit) overflows after ~24.9 days of uptime; `delay(BUTTON_TASK_DELAY / ADD_BUTTON_DELAY)` divides by `ADD_BUTTON_DELAY` (currently 1) → divide-by-zero if ever set to 0.

### 27. Gesture/proximity task: self-suspension depends on MCP interrupt path only
`src/hardware/input/gestures/gestures.cpp` — `loopGestureTask()` ends with `vTaskSuspend(NULL)`; it is only resumed via `resumeGestureTask()` from `mcp23018::manageInterrupts()` when the APDS int line is seen on MCP pin 6. If `setGestureInterrupt`/proximity interrupt isn't armed (e.g. after `disableColorSensor()` → `enableColorSensor()` races), the task sleeps forever and `useProximity()` always returns "not detected". Also `apds.setProxGain()` / `apds.setProxPulse()` (colorDistSensor.cpp) don't match the Adafruit_APDS9960 API names (`setProximityGain`/`setProximityPulse`) — likely from a patched library, worth verifying.

### 28. Chart sensor tasks: interval mismatch
`src/hardware/sensors/tempSensor/tempSensor.cpp`, `pressureSensor.cpp`, `lightSensor.cpp` — the chart shift/read is gated by `INTERVAL_CHARTS` (1 570 909 ms ≈ 26.2 min) but the task sleeps only 600 000 ms (10 min), so samples actually land every ~30 min. Also the first sample only arrives after the first `INTERVAL_CHARTS` window (`previousMillisChart = 0`), leaving the chart full of 0.00 placeholders for half an hour+ after boot. Error sentinels (`-999`, `-1`) get pushed into the chart arrays and plotted.

### 29. `loopGraph()` ignores its `yMin`, `yMax`, `readValue` parameters
`src/oledDisplay/menus/charts.cpp` — dead parameters; `fpsCalc()`'s second measurement loop never calls `checkExit()` → the FPS test cannot be exited once started (runs 100 frames ×2 + 10 s of `delay()`).

### 30. `createScaledArray()` divides by zero when `cellVerticalCount == 1`
`src/oledDisplay/menus/charts.cpp` — the guard is `if (cellVerticalCount < 1 ...)` but the indexing math divides by `(cellVerticalCount - 1)`.

### 31. `showMenu()` page count can show "1/0"
`src/oledDisplay/interface.cpp` — for an empty submenu `pageNumber` computes to 0 → header prints "1/0". Also `handleConfirm()` executes both `submenu` push and `function`/`loopFunction` if an entry has both, and assigns `data.currentButton` twice when entering a submenu (first `mainMenuLastSelectedIndex`, then 0).

### 32. `exitSubmenu()` back-to-main doesn't restore the main-menu cursor
`src/oledDisplay/interface.cpp` — `mainMenuLastSelectedIndex` is saved on push but never restored on exit to the main menu, so the highlight jumps to the last submenu selection index. Also the `lastInputTime = lastInputTime - 10001111;` "make it stale" hack relies on unsigned wraparound and is one large subtraction away from misbehavior.

### 33. Alarm submenu capacity mismatch
`src/oledDisplay/menus/alarmMenu.cpp` — `createSubmenu("Alarms", MAX_ALARMS + 1)` (31 slots) but `addEntryToSubmenu()` caps at `MAX_MENU_ITEMS` (30). With 30 alarms + the "Add New Alarm" entry, the 30th alarm can never be added to the menu. defines.h even warns about this ("change this too ... or theres a panic").

### 34. `createAlarmsMenu()` double instance / shadowed local
`src/oledDisplay/menus/alarmMenu.cpp` — a global `Submenu *alarmsSubmenu = createAlarmsMenu();` runs at static-init time, then `initMenus()` (interface.cpp) calls `createAlarmsMenu()` again and overwrites the global, leaking the first allocation. Inside `createAlarmsMenu()` a *local* `Submenu *alarmsSubmenu` shadows the global and is always `nullptr`, so the `if (!alarmsSubmenu)` guard is pointless.

### 35. `readHallSwitch()` is a stub that always returns false
`src/hardware/hardware.cpp` — the alarm screen advertises "or Hall Sensor to STOP", and `ringAlarm()` polls `readHallSwitch()`, but it unconditionally `return false;`. The HALL_SWITCH (GPIO12) is never initialized or read.

### ~~36. `getBatteryPercentage()` uses a stale/zero global~~ — ✅ FIXED (`getBatteryPercentage()` now calls `getBatteryVoltage()` directly instead of the stale global)
`src/battery/battery.cpp` — reads the global `batteryVoltage`, which is only refreshed by the battery task every 15 s (and only while `powerConnected`); before the first battery-task run (or right after deep-sleep wake) the UI shows values computed from 0 V → clamped to 0%.

### 37. Dead declarations (no definition anywhere)
- `src/battery/battery.h`: `listenToSleep()`, `extern bool goToSleep;`
- `src/hardware/LedDisplay/LedDisplay.h`: `extern bool LedTaskRunning;`
- `src/hardware/sensors/lightSensor/lightSensor.h`: `int smoothTouchRead(int pin);`
- `src/oledDisplay/menus/menus.h`: `initWeatherMenu();`
- `src/hardware/sensors/colorDistSensor/colorDistSensor.h`: `calculateLuxWithIRCompensation()`
- `src/WiFi/WiFi.h`: `initWifi();`
Any future use → link error; today they're misleading.

### 38. `initMenus()` "Today's cast" entries are one-shot functions, not loop functions
`src/oledDisplay/interface.cpp` — `showCast0..6` are registered in the `function` slot, so the weather page renders once and the menu immediately redraws over it on the next `loopMenu()` tick; they were presumably meant to be `loopFunction`s like the chart entries. Related: mainPage.cpp case 2 calls `currentWeather()` every loop iteration with no throttle (unlike the other pages' 1 s `intervalMenu` gate) → constant redraw/flicker + CPU burn while page 2 is shown.

### 39. Real Wi-Fi credentials committed in `src/confidential.h`
SSID + passwords for three networks, plus LAN IPs, are checked into the repo. The template exists (`confidential-template.h`); `confidential.h` should be gitignored. (Not a code bug, but a security bug.)

### 40. Misc small things
- `src/functions.cpp` `microsecondsToTimeString()` — no zero padding (`1:2:3` instead of `01:02:03`).
- `src/oledDisplay/mainPage.cpp` `manageKeys()` — the `keyPressed >= 4` branch's `if (PageNumberToShow == 0) PageNumberToShow = LastPageShown;` makes the down-cycle a no-op right after wake, and `lastTouched` is written but never read.
- `src/hardware/display/display.cpp` `OrbitSSD1327::drawPixel()` clamps out-of-range coordinates instead of discarding them, so any drawing at negative y (e.g. weather widget at y = -1) double-draws the first row at y = 0.
- `src/hardware/display/display.cpp` `initDisplay()` spins `while(1)` forever if the panel doesn't init — no fallback/reset.
- `src/WiFi/WiFi.cpp` `createWifiTask()` sets `WifiTaskRunning = true` *before* `xTaskCreate`; if creation fails the flag sticks and Wi-Fi can never be retried.
- `src/hardware/input/touch/touch.cpp` `setTouchLowPower()` comment says interval 255 but sets 155.
- `src/alarms/alarms.cpp` `playMelodyStep()` — `1000 / m.durations[noteIdx]` treats duration values (8/12/16) as tempo denominators; a `durations[i] == 0` note would divide by zero.
- `src/alarms/alarms.cpp` `ringAlarm()` spawns a fresh `httpToggleTask` every 10 s for up to 30 minutes (up to 180 tasks) and `httpOffTask` holds a 4 KB task for a 5-minute delay.
- `src/alarms/alarms.cpp` `fetchInitialLightState()` builds `http://192.168.88.74//gateways/...` (double slash because `LIGHT_IP` already ends in `/`).
- `src/hardware/hardware.cpp` `ledAutoOffTask` — `CMD_RESTART` path just `continue`s and resets the 3-minute window, which is correct, but a notification arriving exactly at timeout can race the "auto-off" branch (notification consumed after timeout → LEDs turn off although a toggle just happened).
- `src/weather/weather.cpp` — `currentTime` is captured once per loop iteration but stale after the 30 s/30 min retry delays, so the "current weather" check can be skipped or fired immediately after.
- `src/battery/battery.cpp` — `manageBattery()` calls `ulTaskNotifyTake()` but nothing in the codebase ever sends `xTaskNotify` to the battery task; the notify API is unused (harmless, but the 100 ms poll looks intentional-only-by-accident).
- `src/hardware/sensors/lightSensor/lightSensor.cpp` `mapLedWithHysteresis()` takes `uint16_t lightLevel` shadowing the global `float lightLevel` (truncation), and `getLightLevel()`/`lightLevel` are touched from several tasks (dimming, light, oledWakeup, ringAlarm) with no mutex.
- `src/oledDisplay/menus/alarmMenu.cpp` `manageAlarms()` — `handleValueRepeat()` busy-loops on raw `buttonRead(pin)` with 100 ms initial delay; combined with the event-driven button task this can double-process holds.
- `src/hardware/i2c/i2c.cpp` `deInitI2C()` sets `i2cInitCount = 10` with the comment "turns it off forever" but `initI2C()`'s guard is `> 5` and only checked when `initedI2C == false` — a later `initI2C()` after a successful `Wire.begin` elsewhere could resurrect the bus inconsistently. `I2C_FREQ 100` → `100 * 1000` = 100 kHz (fine, but the indirection is misleading).
- `src/hardware/mcp23018/mcp23018.cpp` `readRegister()` ignores `Wire.requestFrom` failure and returns 0 silently; every register write/read failure is invisible.
- `src/rtcMem/rtcMem.cpp` — `RTC_DATA_ATTR` struct contains a class with a `std::mutex` and raw pointers/`String`s elsewhere in RTC-retained state; mutexes are not valid across deep-sleep/light-sleep cycles (works only because the app uses light sleep, but it's fragile).
- `src/main.cpp` — `setup()` order: `createDimmingTask()` runs before `initMenus()`, and `oledWakeupTask` (created with dimming) immediately calls `useAllButtons()`/`showCurrentTime()`; harmless but the tasks all start reading shared globals before `initialzeAlarmArray()`/`readAlarms()` complete (priority 1 tasks vs setup running in loopTask priority 1 — benign in practice, racy in principle).
---

# Second pass — additional logic bugs

## 🔴 Critical / Major

### 41. Two alarms at different minutes can spawn **concurrent `ringAlarm` tasks**
`src/alarms/alarms.cpp` — `checkAlarm()`'s guard is `ringing == false || lastRingingMinute != currentMinutes || lastRingingHour != currentHours`. Once an alarm is ringing (`ringing == true`) and the clock rolls to the next minute, `lastRingingMinute != currentMinutes` becomes true, so a **second** alarm scheduled for the next minute passes the guard and `createRiningingTask()` is called again. Two `ringAlarm` tasks then run simultaneously: both drive `BUZZER_PIN` with `tone()`/`noTone()` (fighting each other), both toggle the LEDs, and each does `vTaskSuspend(menuTaskHandle)` at entry / `vTaskResume(menuTaskHandle)` at exit — FreeRTOS suspend is not counted, so the first task to finish resumes the menu while the second alarm is still "ringing". `ringing`/`lastRinging*` are single globals with no per-alarm or task-count tracking.

### 42. `readAlarms()` EOF guard is 11 bytes but a record is 14 bytes
`src/Flash/Flash.cpp` — each saved alarm record is `enabled(1) + hours(2) + minutes(2) + soundOn(1) + lightOn(1) + days(7) = 14` bytes, but the loop guards with `if (file.available() < 11)`. A truncated/corrupt `alarms.dat` whose last record has 11–13 bytes passes the check, then `file.read()` returns `-1`/partial at EOF: `alarms[i].enabled = file.read();` yields `0xFF → true`, and the `int16` hour/minute reads get garbage in the untouched high bytes. Should require `< 14`.

### 43. Wi-Fi can never reconnect after `turnOffWifiMinimal()` powers the radio off
`src/WiFi/WiFi.cpp` — `WiFi.mode(WIFI_STA)` is set **once** before the retry loop in `connectToWiFi()`. On each failed attempt the loop calls `turnOffWifiMinimal()`, which does `WiFi.disconnect(true)` and, if that returns false, `WiFi.mode(WIFI_OFF)`. If the radio ends up in `WIFI_OFF` (or is torn down), the next iteration calls `WiFi.begin(...)` without restoring `WIFI_STA`, so reconnection can fail permanently. The mode is never re-asserted inside the loop.

### 44. `manageInterrupts()` swallows button presses when the 5V/charger pin shares the interrupt
`src/hardware/mcp23018/mcp23018.cpp` — the interrupt-cause handler checks `MCP_5V` first and `return None;` immediately if that bit is set, **before** checking BACK/MENU/UP/DOWN. If a charger-state change (MCP pin 4) coincides with (or is registered in the same `INTF` snapshot as) a button press, the button press is silently dropped and the button task goes back to sleep without ever seeing it. Causes lost button presses around plug/unplug events.

### 45. Touch task self-suspends on I2C lock failure while a key is still held
`src/hardware/input/touch/touch.cpp` — in `loopTouchTask()`, `pressed` stays `false` whenever `lockI2C()` fails (bus busy / 500 ms timeout), and the tail of the loop does `if (!pressed) vTaskSuspend(NULL);`. So a transient I2C failure **during** a held touch makes the task suspend itself even though the key is physically still down; it then waits for a new falling-edge interrupt that may never come (the key is already pressed, no new edge). Touch becomes unresponsive until some other event resumes it. The suspend decision should be based on the actual sensor state, not on "couldn't read the sensor".

### 46. MCP pin 5 is driven LOW as charger control while also armed as EXT1 wake-any-low
`src/defines.h` — `MCP_CHARGER_CONTROL_PIN 5` and `MCP_INTERRUPT_PIN 5` are the same expander pin, and `ESP GPIO5` is the interrupt line. In battery mode `manageBattery()` does `rM.gpioExpander.setPinState(MCP_CHARGER_CONTROL_PIN, false)` (drives the pin LOW) and `initSleep()` arms `esp_sleep_enable_ext1_wakeup(..., ESP_EXT1_WAKEUP_ANY_LOW)` including pin 5. If that pin is genuinely wired to ESP GPIO5, the wake condition is **already satisfied** the moment light sleep begins, so `esp_light_sleep_start()` returns immediately every time → a sleep/wake busy-loop that defeats the entire low-power design (constant battery drain). At minimum the two roles must not share a pin; needs schematic confirmation.

### 47. `enableSleep()` suspends only 5 tasks — button, touch, weather and NTP tasks keep running in light sleep
`src/battery/battery.cpp` — `enableSleep()` suspends `oledWakeupTaskHandle`, `TimeTask`, `dimmingTaskHandle`, `alarmTaskHandle`, `menuTaskHandle`, but **not** `buttonTask`, `touchTask`, `WeatherTask`, or `NTPTask`. The weather task wakes every 5 s and the NTP task every 1–10 min, so the chip is pulled out of light sleep repeatedly, and the button/touch tasks keep polling. This undermines the sleep current the rest of the battery code works hard to achieve.

### 48. `BATTERY_WAIT_TIMEOUT` macro (30 s) is ignored — a hard-coded 3 s local is used instead
`src/battery/battery.cpp` — `manageBattery()` declares `const unsigned long batteryWaitTimeout = 3000;` while `defines.h` defines `#define BATTERY_WAIT_TIMEOUT 30000`. The 10× difference means the "wait for power before sleeping" window is 3 s, not the intended 30 s; a brief power brown-out (<3 s) will not be caught and the device drops into battery/sleep mode. The macro is dead.

### 49. OLED drawing happens outside the display mutex — concurrent tasks corrupt the framebuffer
`src/hardware/display/display.cpp` — `OLED_MANAGER` guards only `display()`/`enable()`/`disable()`/contrast with `oledMutex`, but every task calls `oled.clearDisplay()`, `oled.print()`, `oled.drawBitmap()` etc. **without** holding the mutex (menu task, alarm `ringAlarm`, `showMainPage`/idle animation, weather pages, charts). The alarm screen (`ringAlarm`, priority 4) can redraw the shared SSD1327 buffer while the menu task (priority 3) or main-page animation is mid-draw, producing torn/garbled output. The menu task is suspended by the alarm, but `showMainPage` runs from the menu task and `ringAlarm` also calls `showLightOptionScreen`/`showRingingAlarmScreen` — any overlap between an unsuspended drawing task and the alarm is a real race.

### 50. `getCurrentAirQuality()` reads the wrong JSON key
`src/weather/OpenMeteo.cpp` — `AIR_CURRENT_API_LINK` requests `&current=european_aqi`, but the parser reads `jsonDoc["hourly"]["european_aqi"]` (an `"hourly"` array that wasn't requested). The lookup returns null → `EU_AQI` is always 0. (Function is currently unused, but it's wrong.)

### 51. `handleConfirm()` — dead `mainMenuLastSelectedIndex` assignment when entering a submenu
`src/oledDisplay/interface.cpp` — both branches do `data.currentButton = mainMenuLastSelectedIndex;` and then immediately `data.currentButton = 0;` two lines later. The first assignment is dead code; the intent (restore/remember the parent selection) is lost. Combined with #32 (main-menu cursor never restored on exit), submenu navigation forgets the user's position.

### 52. `saveAlarms()`/`readAlarms()` compact alarm slot indices — alarm identity is not preserved
`src/Flash/Flash.cpp` — saving writes only `exists` alarms back-to-back, and loading places them into slots `0..count-1`. So the "Alarm #12" the user created can come back as "Alarm #3" after a save/reload cycle (slot numbers shift to fill gaps). `manageAlarms()` keys everything off the slot index parsed from the entry text, so references and any persisted per-slot state break across reloads.

## 🟡 Minor / latent (second pass)

### 53. `loopButtonsTask()` busy-spins (no delay) when expander init keeps failing
`src/hardware/input/buttons/buttons.cpp` — if `manageInterrupts()` returns `Unknown` (init failure), `interruptedButtonCopy == interruptedButton` is true, `manageInterruptsExit()` returns false (init still failing), and the loop hits `continue` with **no delay** — a tight infinite loop starving other same/lower-priority tasks until I2C recovers.

### 54. `idleEnabled` is never set to false — dead flag
`src/oledDisplay/interface.cpp` — `bool idleEnabled = true;` is only ever assigned `true` (in `exitSubmenu()`'s else branch). `startIdleAnimation()` checks it but nothing can ever disable it. Either the feature to turn it off is missing or the flag is pointless.

### 55. `maxBrightness` is set and cleared but never read — dead variable
`src/hardware/sensors/lightSensor/lightSensor.cpp` — `oledWakeupTask` sets `maxBrightness = true` on input and `dimmingTask` clears it to `false` every second; nothing anywhere reads it. The "hold max brightness" intent is not actually implemented (brightness is set directly via `setLedIntensity` instead), so this is vestigial and misleading.

### 56. `cyclePagesUp()` / `cyclePagesDown()` log messages are swapped
`src/oledDisplay/mainPage.cpp` — `cyclePagesUp()` prints "main page cycling down" and `cyclePagesDown()` prints "main page cycling up". Cosmetic, but actively misleading when debugging page navigation.

### 57. `showMenu()` sizes pages from the first 7 entries only
`src/oledDisplay/interface.cpp` — the `usedHeight` loop that computes `itemsOnPage` always measures entries `[0 .. MAX_ITEMS_ON_PAGE)` regardless of which page is being rendered. Pages beyond the first reuse the first page's `itemsOnPage`, so a later page containing taller-font entries can overflow the 108 px usable height and draw off-screen.

### 58. `dimmingTask()` blocks 100 ms inside its 1 s loop on the mmWave fetch
`src/hardware/sensors/lightSensor/lightSensor.cpp` — `getMmwaveState()` (with up to 3 retries × 1 s `delay`) runs with `delay(100)` right after, inside the task that also drives `dimLedDisplay`/`dimOledDisplay` every second. The blocking delays make the dimming cadence irregular and delay any input response that shares the task.

### 59. `showCurrentTime()` calls `hour()`/`minute()` multiple times non-atomically
`src/hardware/LedDisplay/LedDisplay.cpp` — `String(hour())` then `if (hour() < 10)` re-reads the clock; if the minute/hour ticks between the two reads (especially right after an NTP step), the displayed time can be off by one or inconsistently padded. Read once into locals.

### 60. `getShortNextDay()` shadows the TimeLib `now()` function with a local `time_t now`
`src/functions.cpp` — `time_t now = time(nullptr);` declares a variable named `now` that shadows TimeLib's `now()`. Harmless here but a footgun if the function is later edited to call `now()`.

### 61. `initSleep()` can request a 7-day timer wakeup but `getTimeUntilNextAlarm()` may return 0 for an imminent alarm
`src/battery/battery.cpp` + `alarms.cpp` — `if (secondsToNextAlarm > 0)` treats a legitimate `0` (alarm fires within the current minute) as "no alarm", so the device sleeps on GPIO-only wake and can miss an alarm that was about to ring. Minor because the alarm task re-checks on wake, but the intent is clearly to wake for it.

### 62. `checkAlarmsTask()` aligns to minute boundaries but can miss a minute if it overruns
`src/alarms/alarms.cpp` — after `vTaskDelay((60 - s) * 1000)` the task assumes it is exactly on a boundary; any scheduling overshoot (or a priority-1 task being starved) means `hour()/minute()` are read a second or two into the minute, and the subsequent fixed `vTaskDelay(60000)` can drift so an entire minute (and its alarms) is skipped. The `currentHour != previousHour` guard prevents duplicates but not misses.

### 63. `ringAlarm()` caches Wi-Fi availability once and never re-checks for the light menu
`src/alarms/alarms.cpp` — `bool isWifiAvailable = (WiFi.status() == WL_CONNECTED);` is captured at task start. If Wi-Fi connects (or the user silences the alarm) after that, the light-control menu is still skipped because `!isWifiAvailable` was latched. The later `sendOn/OffPostRequest` calls re-check status, so behavior is inconsistent between the menu decision and the actual requests.

### 64. `httpOffTask` holds a 4 KB task for a 5-minute blocking delay
`src/alarms/alarms.cpp` — instead of a timer/`vTaskDelay` in an existing task, a dedicated task is created solely to wait 5 minutes then send one POST. If the device sleeps or reboots in that window the request is lost; and repeated alarms stack up multiple such tasks. Same for the per-10 s `httpToggleTask` spawns (up to ~180 short-lived tasks over a 30-minute ring).

### 65. `playMelodyStep()` divides by `durations[noteIdx]` with no zero guard
`src/alarms/alarms.cpp` — `int duration = 1000 / m.durations[noteIdx];` — a `0` entry in any melody/duration table causes a divide-by-zero. Current tables have no zeros, but the melodies are local `int[]` literals one edit away from containing one.

### 66. `fetchInitialLightState()` builds a double-slash URL and sets no timeout
`src/alarms/alarms.cpp` — `"http://" + String(LIGHT_IP) + "/gateways/4276/RGB/"` with `LIGHT_IP = "http://192.168.88.74/"` yields `http://192.168.88.74//gateways/...` (double slash), and `http.begin(url)` uses the default timeout, so a dead gateway can stall `httpOnTask` for a long time.

### 67. `initDisplay()` hard-loops forever if the panel fails to initialize
`src/hardware/display/display.cpp` — `while (1) vTaskDelay(100ms);` on `oled.begin()` failure gives no retry, no fallback, and no watchdog kick beyond the idle loop; a single bad power-on leaves the device permanently bricked-looking with a blank screen and no recovery.

### 68. `OrbitSSD1327::drawPixel()` clamps instead of discarding out-of-range pixels
`src/hardware/display/display.cpp` — coordinates are clamped to the screen edges rather than ignored, so any intentional off-screen draw (e.g. the weather widget at `y = -1`, or the 32×32 screensaver flyers partially off-screen) smears its clipped edge onto row/column 0, producing visible duplicate edge lines.

### 69. `createWifiTask()` sets `WifiTaskRunning = true` before the task exists, and the check-then-set is non-atomic
`src/WiFi/WiFi.cpp` — `isWifiTaskCheck()` and the subsequent `WifiTaskRunning = true` are two separate lock acquisitions (TOCTOU), so two concurrent `createWifiTask()` calls can both pass the check and create two Wi-Fi tasks. If `xTaskCreate` then fails, `WifiTaskRunning` stays `true` forever and Wi-Fi can never be retried.

### 70. `turnOffWifi()` busy-waits on `WiFi.scanComplete()` with no timeout
`src/WiFi/WiFi.cpp` — `while (WiFi.scanComplete() == WIFI_SCAN_RUNNING) vTaskDelay(30);` can hang the caller indefinitely if a scan never completes (driver stuck), blocking whichever task called `turnOffWifi()` (battery task or the Wi-Fi event handler).

### 71. `tryToConnectWifi()` logs a misleading "sizeof" and validates pointers that can't be null
`src/WiFi/WiFi.cpp` — `Serial.println("sizeof(wifiCredStatic): " + String(SIZE_WIFI_CRED_STAT));` prints the constant `3`, not the actual array size in bytes. The `wifiCredStatic[i]->ssid == NULL` checks are dead (the credentials are string literals, never null), so only the length checks do any work.

### 72. `showMainPage()` page 2 (`currentWeather()`) is redrawn every loop tick with no throttle
`src/oledDisplay/mainPage.cpp` — unlike pages 1/3/4/5/6 which gate on `intervalMenu` (1 s), `case 2` calls `currentWeather(); drawPageIndicator(...); oledMana.display();` unconditionally every time `showMainPage()` runs (which `startIdleAnimation` invokes every menu-task tick). Constant full redraw + display flush → flicker and needless CPU/SPI traffic while the weather page is up.

### 73. `getLightLevel()` high-reading confirmation can stall brightness increases
`src/hardware/sensors/lightSensor/lightSensor.cpp` — a reading is only accepted immediately if `currentLightLevel <= lightLevel`; higher readings need 2 s of confirmation, but `highReadingStart` is reset to 0 on every accepted *low* reading. In fluctuating light (e.g. clouds, or the device's own LED feedback), `highReadingStart` keeps getting cleared, so sustained brightness increases can be delayed indefinitely and `lightLevel` ratchets upward very slowly.

### 74. `checkForNight()` is called from `fadeIn`/`fadeOut`/`mapLedWithHysteresis` — each invocation hits the Sunday OOB read
`src/hardware/sensors/lightSensor/lightSensor.cpp` + `display.cpp` — beyond the `alarms[-1]` bug itself (#1), note that `checkForNight()` runs on every dimming second *and* inside every fade animation, so the out-of-bounds read happens continuously (not just once), increasing the chance of reading corrupted/garbage night-mode state on Sundays.

### 75. `syncTimeTask()` never calls `syncTimeLibWithRTC()` on its own sync path
`src/NTP/NTP.cpp` — `synchronizeAndSetTime()` sets TimeLib (`setTime(local)`) and the ESP32 RTC (`syncESP32RTC()`), which is fine, but the task has no independent resync trigger; if TimeLib is ever reset (e.g. by a stray `setTime(0)` or RTC loss during deep sleep) the next correction only happens on the 10-minute NTP tick. `syncTimeLibWithRTC()` exists precisely for wake-from-sleep resync and is only called from `enableSleep()`. Minor, but the two sync directions are easy to desynchronize.

### 76. `manageAlarms()` parses `alarmIndex` from entry text on every call — fragile coupling
`src/oledDisplay/menus/alarmMenu.cpp` — `uint8_t alarmIndex = alarmsSubmenu->entries[data.currentButton].text.toInt();` re-derives the alarm slot from the displayed string each loop iteration. If `refreshAlarmsSubmenu()`/`deleteAlarmStatic()` reorders or renames entries while the loop is active (e.g. an external "Refresh Alarms"), `alarmIndex` can point at the wrong alarm mid-edit. The slot index should be stored in menu-entry metadata, not parsed from a label.

### 77. `deleteAlarmStatic()` decrements `alarmsSubmenu->count` unconditionally
`src/oledDisplay/menus/alarmMenu.cpp` — `alarmsSubmenu->count = alarmsSubmenu->count - 1;` assumes the currently displayed submenu *is* `alarmsSubmenu`. It also relies on `removeMenuEntry(data.currentButton)` having already decremented `data.submenuCount`; if the two ever diverge (e.g. called from a context where `data.currentSubmenu != alarmsSubmenu->entries`), the submenu count and the entries array go out of sync, leading to OOB reads in `showMenu`/`manageAlarms`.

### 78. `initMenus()` allocates several `new entryMenu[]` / `new Submenu` objects that are never freed
`src/oledDisplay/interface.cpp` — `WeatherItems`, `chartItems`, `debugItems`, `manageAlarmsItems`, `alarmsItems`, and the `Submenu`s are heap-allocated at setup and intentionally never deleted (menus live forever). Fine functionally, but combined with the static-init `alarmsSubmenu` (#34) it means two full alarm menus are allocated at boot and one is orphaned.

### 79. `updateWeatherMenuDates()` only runs when the Weather entry is opened
`src/oledDisplay/interface.cpp` + `menus.cpp` — the forecast day labels ("Sun 01.01.1984" placeholders) are only refreshed via the `updateWeatherMenuDates` function bound to the Weather entry. Until the user opens Weather, the submenu shows the hard-coded `01.01.1984` placeholder dates, and they go stale again after each 5-hourly forecast resync. Minor UX/logic gap.

### 80. `getMmwaveState()` treats any non-`"Detected"` JSON as "not detected"
`src/hardware/sensors/lightSensor/lightSensor.cpp` — `bool state = jsonDoc["Detected"];` — if the key is missing or the payload shape changes, `state` defaults to `false` → returns 0 ("not detected") rather than the error code 3. A malformed response is then indistinguishable from "room empty", which can wrongly keep the OLED off via `dimOledDisplay()`'s `mmwaveState == 0` branch.

---

# Battery deep-dive — root cause of "random suspend" / "display never turns on" cycle

These are the concrete mechanisms in `src/battery/battery.cpp` (plus the display/input tasks it controls) that make the device suspend when it shouldn't and leave the OLED permanently dark after a battery wake. They compound into the exact symptom described.

> **Status: the core bug + the "display dead" cause + B1/B2/B3 + B8/B9 (display ownership in battery mode) are FIXED in `src/battery/battery.cpp` + `src/hardware/sensors/lightSensor/lightSensor.cpp`** (search for `BUGFIX` comments). B4–B7 are design-level / alarm-side and intentionally left unchanged. See `AGENT_GUIDE.md` for the full project orientation.

## ~~The core bug: suspend/resume asymmetry kills the display-wake tasks on battery~~ — ✅ FIXED (`wakeUpAndRestoreState()` now resumes `oledWakeupTaskHandle` + `dimmingTaskHandle` under the same `!ringing` gate as the menu task)

`enableSleep()` (`battery.cpp:418-422`) suspends **five** tasks before light sleep:
`oledWakeupTaskHandle`, `TimeTask`, `dimmingTaskHandle`, `alarmTaskHandle`, `menuTaskHandle`.

`wakeUpAndRestoreState()` (`battery.cpp:50-58`) — the **only** function run after waking from light sleep — resumes only **three**:
`TimeTask`, `alarmTaskHandle`, and `menuTaskHandle` (and only `if (!ringing)`).

`oledWakeupTaskHandle` and `dimmingTaskHandle` are resumed in exactly **one** place in the whole firmware: `battery.cpp:135-136`, inside the `powerConnected && !setPowerSettings` branch — i.e. **only when USB power is re-attached**.

Consequence: the first time the device enters battery sleep (unplug USB → 3 s later → `enableSleep()`), `oledWakeupTask` and `dimmingTask` are suspended and **stay suspended for the entire battery session**. Every button/touch/alarm wake resumes only TimeTask/alarm/menu — never the two display tasks. They are resurrected only by plugging USB back in.

All four `enableSleep()` call sites (the `!pendingInput` branch of `waitingForPower`, the 5-minute hard limit, `TIMER_WAKUP_TIME`, and `GPIO_WAKUP_TIME`) leak these two suspended tasks; none of them resumes them. Even `enableSleep()`'s own "sleep cancelled by late input" path (`battery.cpp:~430`) calls `wakeUpAndRestoreState()` after having already suspended all five, so it also leaves `oledWakeup`/`dimming` suspended.

## ~~Why the display then looks "dead" even though it is technically ON~~ — ✅ FIXED (`wakeUpAndRestoreState()` now calls `oledMana.fadeIn()` after `enable()` to restore contrast left at MIN by `fadeOut()`)

`oledWakeupTask` is the **only caller of `oledMana.fadeIn()` in the entire codebase** (verified: `lightSensor.cpp:113` is the single hit). `fadeIn()` is the only function that restores OLED contrast — it is guarded by `if (!dimmed) return;` and ramps contrast from `MIN_CONTRAST` up to `MAX_CONTRAST`.

The wake path breaks contrast recovery in two independent ways:

1. `enableSleep()` calls `oledMana.fadeOut()` (`battery.cpp:407`) which sets `dimmed = true` and ramps contrast down to `MIN_CONTRAST`, then `oledMana.disable()` (DISPLAYOFF).
2. On wake, `wakeUpAndRestoreState()` calls `oledMana.enable()` (`battery.cpp:58`) — but `enable()` (`display.cpp`) only sends REGULATOR/PRECHARGE/**DISPLAYON**; it does **not** touch `SETCONTRAST`. So the panel powers up stuck at `MIN_CONTRAST` with `dimmed` still `true`.

The task that would call `fadeIn()` to fix the contrast (`oledWakeupTask`) is suspended (bug above), so **nothing ever restores contrast**. The OLED is electrically ON but rendered at minimum contrast → effectively invisible / "won't turn on".

3. The backup task `dimmingTask` is also suspended, and even when it runs its `dimOledDisplay()` (`lightSensor.cpp:227-249`) **never brightens** the screen: its "keep on" branch is `oledMana.enable(); if (!dimmed) oledMana.fadeOut();` — when `dimmed == true` (the post-sleep state) it only calls `enable()` (no contrast restore), and when `dimmed == false` it actively calls `fadeOut()`. So `dimOledDisplay` can only darken or do nothing; it can never `fadeIn()`. (This is bug #17 in the main list, and it directly participates here.)

Net effect / the cycle: battery sleep → `fadeOut`+`disable`+suspend(oledWakeup,dimming) → wake → `enable()` at min contrast, oledWakeup still suspended → user presses a button, but the only code that turns a button press into "enable + fadeIn + show time" is `oledWakeupTask`, which is dead → `manageBattery` calls `wakeUpAndRestoreState()` again (`enable()` only, still no fadeIn) → OLED stays invisible → device hits `GPIO_WAKUP_TIME`/hard-limit/`TIMER_WAKUP_TIME` → `enableSleep()` again → repeat. The display never becomes visible until USB is plugged in (which resumes `oledWakeupTask`, which then `fadeIn()`s on the next input).

## Additional battery bugs that cause "random"/premature suspend

### ~~B1. `checkPower()` is never called inside the loop~~ — ✅ FIXED (`powerConnected = checkPower()` re-polled in the 15 s battery-check block)
`battery.cpp:101` calls `checkPower()` **once**, before `while(true)`. Inside the loop the code only *reads* the global `powerConnected`; it never re-polls the `MCP_5V` pin. `powerConnected` is refreshed in only one other place: `mcp23018.cpp:95` inside `manageInterrupts()`, and only when the MCP 5V-pin interrupt happens to fire. If that interrupt is missed, not armed, or the pin-change doesn't set `INTF`, **plugging in USB is never detected** and the device stays in battery/sleep mode with a dark display. The battery task should call `checkPower()` every iteration (it already wakes every 100 ms via `ulTaskNotifyTake`).

### ~~B2. `batteryWaitTimeout` is hard-coded to 3 s, ignoring `BATTERY_WAIT_TIMEOUT` (30 s)~~ — ✅ FIXED (now uses `BATTERY_WAIT_TIMEOUT`)
`battery.cpp:96` `const unsigned long batteryWaitTimeout = 3000;` while `defines.h` has `#define BATTERY_WAIT_TIMEOUT 30000` (unused). On battery the device drops into sleep just **3 seconds** after power loss, so brief brown-outs / contact bounce / re-plug delays push it into sleep far earlier than intended — perceived as "random suspend".

### ~~B3. `enableSleep()` wipes the wake input via `inputDetected = false`~~ — ✅ FIXED (the post-wake `inputDetected = false;` removed; consumers clear it themselves)
`enableSleep()` sets `inputDetected = false` right after waking (`battery.cpp:~475`). The same global `inputDetected` is set by the button/touch/gesture drivers and is also consumed by `oledWakeupTask` and cleared by `manageBattery`. Race: the input that woke the device can be cleared before any task acts on it, so the "wake" is forgotten and the device immediately satisfies the no-input timeout and sleeps again — a wake/sleep cycle with the display never staying on.

### B4. `ringing` gates the menu resume → menu can stay suspended forever  *(NOT fixed — the `!ringing` gate is correct behavior; the stuck-`ringing` root cause lives in `alarms.cpp` and needs an alarm-side fix, out of scope for the minimal battery patch)*
`wakeUpAndRestoreState()` resumes `menuTaskHandle` only `if (!ringing)`. If `ringing` is `true` (or gets stuck `true` because a `ringAlarm` task exited without resetting it), the menu task is never resumed → no menu is ever drawn. Worse, `ringing == true` also makes every `input`/`pendingInput` check in `manageBattery` evaluate true, so the device **never sleeps** but the menu stays suspended — a stuck "awake but display-dead" state.

### B5. `useAllButtons()` is non-consuming in the sleep-state machine  *(NOT fixed — design-level; switching to a consuming read would steal button events from the menu/`oledWakeupTask`)*
The `input` checks use `useAllButtons()` (which does **not** clear `buttonPressed`), so a held button keeps `input == true` every 100 ms loop and continuously resets `wakeupTime`, while the actual button event is left for the menu/`oledWakeupTask` to consume elsewhere. This both fights other tasks over the same event and makes the awake-window length depend on whether a button happens to be physically held — an inconsistent, "random-feeling" suspend behavior.

### B6. Touch is in low-power scan mode across the first sleep  *(NOT fixed — timing/tuning issue; needs `TIMER_WAKUP_TIME`/touch-interval retuning rather than a code fix)*
`disableAllSensors()` → `setTouchLowPower()` sets the touch measurement interval to 155 (~4 s scan). `TIMER_WAKUP_TIME` is 5 s. If the device wakes on a timer and the user tries to wake it by touch, a ~4 s scan interval plus debounce can exceed the 5 s awake window, so the touch wake is missed and the device sleeps again before the display is ever used. (`wakeUpAndRestoreState` does restore normal touch power via `enableAllSensors`, but the very first wake window is tight.)

### ~~B8. Display turns off ~1 s after every input-wake in battery mode ("on for a second, then off, on each touch")~~ — ✅ FIXED (`dimmingTask` skips dimming while `batterySleepMode`; `manageBattery` refreshes `displayHoldUntil` + re-`fadeIn()` on every input)
Regression introduced by the suspend/resume fix: `wakeUpAndRestoreState()` now resumes `dimmingTask` **and** fades the display in on wake, but nothing held it on. `oledWakeupTask` yields all input while `batterySleepMode` is true (its own BUGFIX) and therefore never sets `displayHoldUntil`, so `shouldTurnOffOled()` had no hold to respect. The resumed `dimmingTask` ran its (stale-timer, i.e. immediate, then 1 s-cadence) `dimOledDisplay()` right after the wake and killed the display in **both** branches — dark-room path (`disable()`+`fadeOut()`, lux < `OLED_DISABLE_THRESHOLD`) **and** the inverted keep-on branch (`enable()` + `fadeOut()` when not dimmed; can never `fadeIn()`, cf. #17). Subsequent touches didn't restore it either: `manageBattery` only called `wakeUpAndRestoreState()` when `!waitForInput`, and `oledWakeupTask` kept yielding. Fix: (1) `dimmingTask` skips `dimOledDisplay()`/`dimLedDisplay()` while `batterySleepMode` (Battery task owns the display); (2) `manageBattery`'s battery-mode `input` block refreshes `displayHoldUntil = millis() + DISPLAY_HOLD_DELAY` on **every** input and calls `enable()`+`fadeIn()` if the panel is dimmed/disabled, so the display stays visible for the whole awake window. (`displayHoldUntil` is now exported from `lightSensor.h`.)

### B7. Timer-reset bookkeeping after `enableSleep` can oscillate  *(NOT fixed — minor; would require `enableSleep()` to report whether it actually slept, a larger refactor)*
Every `enableSleep()` call site does `now = millis(); wakeupTime = now; initialWakeupTime = now;` afterward. If `enableSleep()` returns early (its internal "sleep cancelled: input detected" path calls `wakeUpAndRestoreState()` and returns without actually sleeping), the caller still resets the timers and loops — so the device can immediately re-enter the sleep decision and bounce awake/asleep rapidly instead of staying awake after a real input.

### ~~B9. The battery-init grace window (`waitingForPower`) ran with `batterySleepMode == false`, so the display-ownership guards never applied: on input the display flashed and turned off (dark room) or went up in brightness and straight back down (bright room)~~ — ✅ FIXED (`batterySleepMode` is now set the moment the battery settings are applied; the grace-window input block refreshes `displayHoldUntil` and runs the wake sequence once; `oledWakeupTask`'s hold loop yields to the Battery task)
Extension of B8 to the **first 30 s after power loss / battery init**. The `waitingForPower` block (`battery.cpp`) ran while `batterySleepMode` was still `false`, and *both* display-ownership guards key off `batterySleepMode`:

- `oledWakeupTask` ("yield while `batterySleepMode`") did **not** yield — it grabbed the input, suspended `dimmingTask`, and boosted brightness (LED → `LED_BRIGHTNESS_MAX`, OLED `fadeIn()`).
- `dimmingTask` ("skip dimming while `batterySleepMode`") did **not** skip — and the `waitingForPower` input branch called `wakeUpAndRestoreState()` **every 100 ms** while any input was peeked, which kept *resuming* the very `dimmingTask` `oledWakeupTask` had just suspended. ~1 s later `dimOledDisplay()` ran and killed the display in **both** branches: dark room → `shouldTurnOffOled()` (no `displayHoldUntil` was ever set in this window) → `disable()`+`fadeOut()` → **display off** ("flashes on input, then off"); bright room → the inverted keep-on branch (`enable()` + `fadeOut()`, cf. #17) → contrast dropped to MIN, plus `setLedIntensity(2)` and `dimLedDisplay(true)` re-mapping the LED → **brightness up, then straight back down**.

Fix (all in `battery.cpp` unless noted):
1. The `setPowerSettings` (battery-settings) branch now sets `batterySleepMode = true` when battery mode is entered, so the `oledWakeupTask`/`dimmingTask` guards apply for the *whole* grace window, not just after the 30 s timeout. It also seeds `wakeupTime`/`initialWakeupTime` (they start at 0) so the section's 5 s `TIMER_WAKUP_TIME` can't fire the instant the window ends.
2. The batterySleepMode section is now gated on `!batterySleepMode || waitingForPower`, so its 5 s `TIMER_WAKUP_TIME` does **not** cut the 30 s `BATTERY_WAIT_TIMEOUT` power-wait window short while the grace window is open.
3. The `waitingForPower` input block now refreshes `displayHoldUntil = millis() + DISPLAY_HOLD_DELAY` on every input and runs the full wake sequence (`wakeUpAndRestoreState()` + `setLedIntensity(2)` + `showCurrentTime()`) only on the **first** input of the session (`!waitForInput` guard, mirroring the batterySleepMode branch) instead of every 100 ms — so it no longer repeatedly resumes `dimmingTask` out from under `oledWakeupTask`.
4. (`lightSensor.cpp`) `oledWakeupTask`'s `DIM_DELAY` hold loop now `break`s when `batterySleepMode` turns true (USB unplugged mid-hold) and skips the post-hold `dimOledDisplay()`/`fadeOut()`/`dimLedDisplay(false)`, handing display ownership to the Battery task instead of fighting it.

Note: this does **not** change the intended AC-mode behaviour (input → 30 s max-brightness hold → dim) nor the #17 keep-on-branch semantics; it only makes the Battery task the single display owner for as long as the device is running from battery.

---

# Third pass — "display randomly increases in brightness" investigation

Symptom: the display (OLED contrast and/or the AS1115 7-seg "clock") jumps to
maximum brightness on its own, and once bright, neither irregular ambient-light
readings nor the absence of input brings it back down.

Summary of the causal chain (details in #81–#92 below):

- The **only** paths that raise brightness are (a) an "input" event handled by
  `oledWakeupTask` → LED display to `LED_BRIGHTNESS_MAX` (15) / OLED `fadeIn()`,
  held for `DIM_DELAY` (30 s), and (b) `dimLedDisplay()`/`mapLedWithHysteresis()`
  following `lightLevel`. The confirmation filter added by commit `e7a0ae5`
  ("fix sensor trigger") is directionally sound for single light spikes (#73
  remains valid for the *slow-up* complaint), but it does **not** protect
  against corrupted I²C reads (#83), and the `lightLevel < 5000` gate in
  `dimLedDisplay()` (#81) can latch the brightness at whatever it was last set
  to — including MAX right after an input boost.
- On the input side, there are **many spurious/re-arming `inputDetected`
  sources** (#85–#87): `useAllButtons()` writes `inputDetected = true` as a
  side effect on every peek, `ringAlarm()` holds it true for the whole ring,
  proximity/touch IRQs are noise-prone, and MCP pin 5 doubles as charger
  control and the interrupt line. The `oledWakeupTask` hold loop refreshes
  `lastActionTime` on every new event, so a stream of spurious events keeps the
  display at max brightness indefinitely — "the trigger never stops".

> **Status (brightness-fix pass):** #81–#85, #88–#90 are FIXED — light readings
> are validated + I²C-locked at the source, `dimLedDisplay()` can no longer
> freeze, proximity IRQs are threshold-gated, the button peek no longer
> re-arms `inputDetected`, `checkForNight()` is Sunday-safe, and the intensity
> ramp is live. Still open: #86 (alarm hold), #87 (touch noise / re-triggerable
> hold), #91 (fade `dimmed` outside mutex), #92 (`maxBrightness` dead).

## 🔴 Critical

### ~~81. `dimLedDisplay()` skips ALL dimming when `lightLevel >= 5000` — LED display freezes at its last brightness~~ — ✅ FIXED (the `< 5000` skip-gate is replaced by a `constrain(lightLevel, 0, 10000)` clamp, so the disable/hysteresis bookkeeping always runs and the display can never freeze)
`src/hardware/sensors/lightSensor/lightSensor.cpp:320` — the entire body of
`dimLedDisplay()` is wrapped in `if (lightLevel < 5000)` with **no else branch**.
Once `lightLevel` reaches ≥ 5000 lux, no brightness update, no disable, and no
`LedDisplayOn` bookkeeping ever runs again — the display stays at whatever
intensity was set *last*. If the last thing that happened was an input boost
(`oledWakeupTask` sets `LED_BRIGHTNESS_MAX` = 15, or 7 at night), the 7-seg
display is frozen at max and darkness alone cannot bring it down until
`lightLevel` decays back under 5000 via accepted *lower* readings. Getting
`lightLevel` that high is easy: the VEML6030 driver's `_luxCompensation()`
polynomial (`6.0135e-13·lux⁴ …`, datasheet range extrapolated) turns a
saturated/garbage 16-bit reading into ~10⁷–10⁸ "lux", and direct sunlight with
`setIntegTime(400)` also exceeds 5000. Interacts with #82/#83 to make the
freeze effectively permanent.

### ~~83. `getLightLevel()`/`lightMeter.readLight()` run concurrently from 3 tasks with no I²C mutex — corrupted reads → random brightness jumps~~ — ✅ FIXED (`readLight()` is now wrapped in `lockI2C()`/`unlockI2C()` inside `getLightLevel()`)
`src/hardware/sensors/lightSensor/lightSensor.cpp` — `getLightLevel()` is called
from `dimmingTask` (line 190, every 1 s), `oledWakeupTask` (line 156, on every
input) and `lightTask` (line 32) with **no lock**. `SparkFun_VEML6030::_readRegister()`
ignores `endTransmission()`/`requestFrom()` results and returns whatever bytes
happen to be on the bus, and every `readLight()` performs **3+ I²C transactions**
(ambient data reg, plus `readGain()`/`readIntegTime()` inside `_calculateLux()`).
Two tasks interleaving Wire transactions on the shared bus corrupt each
other's reads → arbitrary 16-bit values → random huge (feeds #81) or negative
(see #84) lux values flowing straight into the EMA. The 2 s "confirmation"
filter cannot help: a couple of seconds of corrupted-high reads looks exactly
like "confirmed" brighter light. This violates the codebase rule (AGENT_GUIDE
§5) that *all* sensor access must go through `lockI2C()`/`unlockI2C()`.

## 🟠 Major

### ~~82. `getLightLevel()` filters NaN but not ±inf — the EMA can latch permanently at +inf~~ — ✅ FIXED (guard is now `isfinite() && >= 0`, so ±inf/NaN can never enter the EMA, and accepted readings are clamped to `MAX_VALID_LUX` = 10000)
`src/hardware/sensors/lightSensor/lightSensor.cpp:473` — the guard is
`if (!isnan(currentLightLevel))`. The EMA `lightLevel = 0.2·x + 0.8·lightLevel`
**cannot recover from +inf**: `0.8·inf` stays `inf`, and every subsequent
finite reading — accepted immediately as "lower" — still yields `inf`. Once
`lightLevel == +inf`, `dimLedDisplay()`'s `< 5000` gate (#81) never opens again
and the LED display is frozen at max brightness **until reboot**; the OLED
side likewise never turns off. Latent with today's bounded driver math, but
the guard is wrong (`std::isfinite()` was intended) and any future driver or
corrupted-read path (#83) that can produce inf turns this into a permanent
symptom.

### ~~84. Gain/integration-time read failure yields negative lux that is accepted immediately~~ — ✅ FIXED (negative readings — incl. the driver's `UNKNOWN_ERROR` (-1) — are rejected before the EMA)
`SparkFun_VEML6030::readGain()` returns `UNKNOWN_ERROR` (-1) when the setting
register decodes to an unexpected value (easy with corrupted reads per #83);
`_calculateLux()` then returns that error code, and `getLightLevel()` treats a
negative reading as "lower → accept immediately", dragging `lightLevel` toward
negative values. `mapLedWithHysteresis()` then receives an out-of-range float
(see #89) and `shouldTurnOffOled()` truncates it. Random brightness/glitch
contributor on the same bus-contention path.

### ~~85. `useAllButtons()` is a side-effecting, non-consuming peek that re-arms `inputDetected` — input-driven brightness boosts can re-trigger forever~~ — ✅ FIXED (the `inputDetected = true` side-effect removed from the peek; consuming `useButton()`/`useButtonBack()` still set it, and all peek callers check the return value directly)
`src/hardware/input/buttons/buttons.cpp:50-67` — every call to `useAllButtons()`
**writes `inputDetected = true`** whenever `buttonPressed != None`. It does not
consume the state (B5), and it is called from: the battery state machine
(`battery.cpp:191, 221, 252`), **both** `enableSleep()` pending-input checks
(`battery.cpp:420, 451`), the menu loops (`interface.cpp:197, 263, 353`,
`alarmMenu.cpp:503`) and `oledWakeupTask` itself (`lightSensor.cpp:86, 137`).
A stale or physically held `buttonPressed` (which presses can also fail to
clear due to #44) therefore re-sets `inputDetected` every 100 ms poll, so the
input branch of `oledWakeupTask` — LED display to MAX + OLED `fadeIn()` +
30 s hold — is perpetually re-armed. The "no input" condition that would end
the bright state can essentially never be observed while any button state is
pending. This is the input-side "random triggers do not stop" mechanism, and
it also makes `enableSleep()`'s own double-check resurrect the very input it
was trying to ignore.

### 86. `ringAlarm()` holds `inputDetected = true` every loop iteration → max brightness for the entire alarm, hold never expires
`src/alarms/alarms.cpp:454` — `inputDetected = true;` is inside the ringing
`while(true)` loop, so the flag is re-set ~every 100 ms for up to 30 minutes.
`oledWakeupTask` (not in battery mode) sees its input condition permanently
true: it suspends `dimmingTask`, sets the LED display to
`LED_BRIGHTNESS_MAX`/`LED_BRIGHTNESS_MAX_NIGHT` (`lightSensor.cpp:115-121`),
`fadeIn()`s the OLED, and its hold loop (`lightSensor.cpp:133-148`) refreshes
`lastActionTime` on every iteration because `inputDetected` never drops →
the 30 s hold never elapses, dimming is suspended for the whole alarm, and
`showCurrentTime()` keeps re-rendering the 7-seg clock over whatever the alarm
screen is doing. After the alarm ends the task loops straight back into the
boost because the flag is still set from the last ring iteration.

### 87. Spurious input sources keep re-boosting brightness faster than the 30 s hold can expire
The hold loop (`lightSensor.cpp:133-148`) refreshes `lastActionTime` on **any**
qualifying event, and the event sources are noisy by construction:
- APDS9960 **proximity** interrupt → `inputDetected = true` on every IRQ
  (`gestures.cpp:188`) — proximity is trigger-happy (reflections, passing
  objects, sensor noise); each trigger = 30 s of LED MAX + OLED fade-in.
- Touch detection → `inputDetected = true` (`touch.cpp:95`) — same, with a
  noise-prone capacitive panel.
- **MCP pin 5 is both the charger-control output and the ESP interrupt line**
  (#21/#44/#46): `controlCharger()` toggling it generates spurious MCP
  interrupts → `buttonTask` wakes → button handlers set `inputDetected`
  (`buttons.cpp:24, 43, 63`).
Because every new event restarts the 30 s window, a periodic spurious source
holds the display at maximum brightness indefinitely — the bright state has no
independent timeout, only a *re-triggerable* one.

> **Partial mitigation (brightness-fix pass):** the two loudest sources are
> fixed — proximity IRQs are now threshold-gated before counting as input
> (`gestures.cpp`, BUGFIX comment) and `useAllButtons()` no longer re-arms
> `inputDetected` (#85 ✅; the pin-5/charger bullet above does not write
> `inputDetected` directly — `manageInterrupts()` returns `None` for it).
> Touch noise (bullet 2) and the re-triggerable-hold design itself remain.

### ~~88. `checkForNight()` Sunday OOB read randomizes the brightness cap (15 ↔ 7)~~ — ✅ FIXED (Sunday `weekday()==0` now maps to index 6 instead of `alarms[-1]`; Mon–Sat behavior unchanged. The same `weekday()-1` pattern still exists in `alarms.cpp:90/201` — bug class #1, out of scope here)
`lightSensor.cpp:369-402` + `display.cpp` — beyond the `alarms[-1]` bug itself
(#1, live-instance #74): `oledWakeupTask` chooses
`LED_BRIGHTNESS_MAX_NIGHT` (7) vs `LED_BRIGHTNESS_MAX` (15) based on
`checkForNight()` (`lightSensor.cpp:115-121`), and `mapLedWithHysteresis()`
picks its saturation ceiling the same way (`lightSensor.cpp:283-285`). On
Sundays the OOB read returns fresh garbage every second, so the cap flips
randomly between 7 and 15 — a nighttime display can jump from capped-7 to full
15 with no external cause. The weather branch (`!currentWeatherData.isDay`)
also flips the cap whenever `isWeatherAvailable`/`isDay` change, independent
of actual darkness.

### ~~89. `mapLedWithHysteresis(uint16_t lightLevel)` — implicit float→uint16_t conversion of an out-of-range global is UB~~ — ✅ FIXED (`dimLedDisplay()` now passes a clamped `lux` ∈ [0, 10000], always in `uint16_t` range; out-of-range values are additionally rejected at the source by the #82/#84 guards)
`lightSensor.cpp:281` — the parameter shadows the global `float lightLevel`
with a `uint16_t`. Passing a negative value (#84) or a huge value (#81/#83, up
to ~10⁸) is out-of-range for the conversion → undefined behavior; on RISC-V it
typically wraps or saturates, producing an arbitrary brightness step after
`constrain()`. Upgrades the truncation note in #40 from 🟡 sloppy to an active
contributor to this symptom.

## 🟡 Minor / latent

### ~~90. Broken intensity ramp (#7) turns every boost into an instantaneous "pop"~~ — ✅ FIXED (ramp is live again; the target is snapshotted at loop entry so a concurrent `setLedIntensity()` cannot redirect it into an endless loop)
`src/hardware/LedDisplay/LedDisplay.cpp` — `updateIntensity()` assigns
`currentIntensity = targetIntensity` before its loop, so the ramp is dead code
and every target change is an instant jump. All the boost paths above therefore
manifest as an abrupt full-brightness *pop* (and an equally abrupt drop), which
is what makes the brightness changes read as "random" rather than as dimming.

### 91. `fadeIn()`/`fadeOut()` check and mutate `dimmed` outside `oledMutex` — OLED contrast state can desync from the panel
`src/hardware/display/display.cpp:156-210` — both fades test/flip `dimmed`
*before* taking `oledMutex`, and three tasks call them concurrently (Battery
pri 3 via `wakeUpAndRestoreState`/input-wake, `oledWakeupTask` pri 3,
`dimmingTask` pri 1). Interleaved ramps + unsynchronized flag writes can leave
`dimmed` inconsistent with the actual SETCONTRAST register: e.g. `dimmed=false`
while contrast sits at MIN (later `fadeIn()` calls are skipped by the
`!dimmed` guard → stuck dark), or `dimmed=true` while contrast is high (the
dimming logic *thinks* it is dark but the panel is bright). Random-looking
brightness state changes on the OLED side.

### 92. `maxBrightness` is dead (#55) — the "hold max brightness" contract has no enforcement
The intended DIM_DELAY hold exists only as `oledWakeupTask`'s private loop;
`dimmingTask` cannot know a hold is active except by being suspended. Anything
that resumes `dimmingTask` mid-hold — its own resume in `oledWakeupTask`'s idle
branch, `wakeUpAndRestoreState()`, the AC-reconnect path — lets
`dimOledDisplay()`/`dimLedDisplay()` fight the boost (and #17 means
`dimOledDisplay()` can only darken). The vestigial `maxBrightness` flag is the
missing safety net; wiring it into `dimOledDisplay()`/`dimLedDisplay()` (or
deleting it) would remove one more random-flip source.

> Note: #17 (`dimOledDisplay()`'s keep-on branch can never `fadeIn()`) is
> context for this symptom: on the OLED side the *only* brightening path in the
> whole firmware is `fadeIn()` from an input/wake event — so every spurious
> "input" (#85–#87) is literally the only way the OLED gets brighter, and the
> 7-seg side has the freeze paths (#81/#82) on top.

---

# Fourth pass — battery voltage / ADC reading fixes

Scope: `src/battery/battery.cpp` (`readVoltage()`, `getBatteryVoltage()`,
`getBatteryPercentage()`, `manageBattery()`) and `src/defines.h`. All changes
are annotated `// BUGFIX (ADC)` / `// BUGFIX` in the source. Verified by
reading the Arduino core (`esp32-hal-adc.c`) and ESP-IDF (`esp_adc/`) sources,
not by building/flashing.

Summary of what was wrong and is now fixed:

- The ADC was **never configured anywhere in the project** — the code silently
  relied on the Arduino core defaults (`ADC_11db`, 12-bit width). On ESP32-C6
  `ADC_11db` is the *deprecated alias* for 12 dB attenuation, so the intent was
  right by accident, but nothing pinned it down.
- `readVoltage()` converted the raw sample with a **hand-rolled 4th-order
  polynomial copied from a different chip's ADC curve** — wrong for the
  ESP32-C6, and it ignored the 1000–1200 mV Vref spread entirely.
- `getBatteryVoltage()`'s **`ADC_OFFSET`** sign contradicted the `defines.h`
  comment. → it was originally **subtracting** (comment accurate); the "calibrate
  adc" commit `1756501` flipped it to `+=` without updating the comment. Restored
  to `-=` so the code matches the comment. See #95.
- `manageBattery()` hard-coded `15000`, duplicating `BAT_CHE_INTERVAL`.

## 🟠 Major

### ~~93. `readVoltage()` converts the raw ADC sample with a hand-rolled 4th-order polynomial copied from a different chip's curve — wrong for the ESP32-C6~~ — ✅ FIXED (replaced with `analogReadMilliVolts()`, which uses the ESP-IDF curve-fitting calibration driver and compensates for the 1000–1200 mV Vref spread)
`src/battery/battery.cpp` — the polynomial duplicated ESP-IDF curve-fitting
coefficients but without the per-chip eFuse calibration, and the coefficients
were for another target. The ESP32-C6 Vref is nominally 1100 mV but varies
1000–1200 mV part-to-part, so an uncalibrated curve cannot be accurate. The
fix delegates to `analogReadMilliVolts()`, whose mV path builds an
`adc_cali_curve_fitting` handle (attenuation- and bitwidth-aware, pulls the
per-attenuation eFuse cal points via `esp_efuse_rtc_calib_get_cal_voltage()`)
and calls `adc_oneshot_get_calibrated_result()`.

### ~~94. The ADC was never explicitly configured — the code silently relied on the Arduino core defaults~~ — ✅ FIXED (`readVoltage()` now calls `analogSetAttenuation(ADC_11db)` once behind a `static bool adcConfigured` guard)
`src/battery/battery.cpp` — grep for `analogSetAttenuation|analogSetWidth|adc_cali|ADC_11db|…`
across `src/` returned no matches before this fix. The curve-fitting mV path is
only correct if `__analogAttenuation` matches the attenuation actually
programmed into the channel, so pinning the attenuation explicitly (rather than
trusting the core default) is the correct minimal change. Note: `analogSetWidth()`
is **not** compiled for ESP32-C6 (guarded by `#if CONFIG_IDF_TARGET_ESP32` in
`esp32-hal-adc.c`), so the bit width stays at the core default
(`SOC_ADC_RTC_MAX_BITWIDTH` = 12). GPIO4 is a valid ADC1 channel
(`ADC1_GPIO4_CHANNEL`), so the divider pin choice itself was not a bug.

## 🟡 Minor / latent

### ~~95. `getBatteryVoltage()`'s `ADC_OFFSET` sign contradicted the `defines.h` comment~~ — ✅ FIXED (the offset **subtracts**, exactly as the comment has always said; the contradiction came from the "calibrate adc" commit `1756501` flipping `-` to `+=` without updating the comment — restored to `-=`)
`src/battery/battery.cpp` + `src/defines.h` — history: the offset was originally `miliVolts = miliVolts - ADC_OFFSET;` (**subtracting**), and the `defines.h` comment "It **subtracts** from the read millivolts…" was accurate. Commit `1756501` ("calibrate adc") flipped it to `milliVolts += ADC_OFFSET;` (**adding**) but left the comment alone — *that* is the contradiction. Restored to `milliVolts -= ADC_OFFSET;` so the code matches the comment again. The per-sample `Serial.print("milliVolts = ")` / `Serial.print("batteryVoltage = ")` lines added by the same commit stay removed (see #97). Note the offset is applied to the `analogReadMilliVolts()` reading, whose scale differs from the old hand-rolled polynomial's — re-verify the 400 mV value against a known-good battery voltage if the reading drifts.

### ~~96. `manageBattery()` hard-coded `15000`, duplicating `BAT_CHE_INTERVAL`~~ — ✅ FIXED (now `const unsigned long batCheInterval = BAT_CHE_INTERVAL;`)
`src/battery/battery.cpp:100` — a change to the constant would not have taken
effect before this fix.

### ~~97. `readVoltage()`/`getBatteryVoltage()` printed debug lines on every sample~~ — ✅ FIXED (the `Serial.print("milliVolts = ")` / `Serial.print("batteryVoltage = ")` lines added by commit `1756501` were removed)
`src/battery/battery.cpp` — these fired on every 15 s battery check and every
UI-driven `getBatteryPercentage()` call, adding serial traffic in the hot path.

## Open questions / follow-ups (not changed in this pass)

- **`ADC_VOLTAGE_DIVIDER 710.094f` scaling is unverified.** The comment says
  "300K and 806K". A divider with 300K on the battery side and 806K to GND gives
  a ratio of (300+806)/806 ≈ **1.372**, not 710. If the constant is meant to be
  the divider ratio, the reported voltage is off by ~2×; if it is a raw-mV
  scaling factor it needs its own derivation. Left untouched deliberately —
  verify against the actual schematic before changing.
- **`getBatteryPercentage()` now performs a fresh ADC read on every call.**
  `mainPage.cpp` calls it 3× per frame (lines 466, 649, 656) plus
  `getBatteryVoltage()` at `menus.cpp:514` / `mainPage.cpp:664`. Each call now
  goes through `adc_oneshot_get_calibrated_result()`. This is cheap (the cali
  handle is cached by the core) but is a behavior change from reading a stale
  global; if UI frame time matters, cache the voltage in the battery task and
  read the cache here instead.
- **`getBatteryVoltage()` still shadows the global `batteryVoltage`** with a
  same-named local (`float batteryVoltage = …`). Harmless but confusing; the
  global is still required by `controlCharger()` (lines 342, 349, 379).
- **`batteryPercentage` (battery.cpp:6, `extern` in `battery.h:13`) is dead** —
  never assigned or read anywhere. Candidate for removal (related to #37).
