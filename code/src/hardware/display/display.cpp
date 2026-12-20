#include "display.h"

SPIClass spi(FSPI);
OrbitSSD1327 oled(128, 128, &spi, OLED_DC, OLED_RESET, OLED_CS, 5000000UL);

OLED_MANAGER oledMana;

#define SSD1327_PRECHARGE_DEFAULT 0x22

const uint8_t graytable_highCotr[] = {
    SSD1327_GRAYTABLE,
    0x03, 0x05, 0x07, 0x09,
    0x0C, 0x0F, 0x12, 0x16,
    0x1A, 0x1F, 0x25, 0x2B,
    0x32, 0x38, 0x3C, 0x3F};

const uint8_t graytable_lowCotr[] = {
    SSD1327_GRAYTABLE,
    0x08, 0x0A, 0x0C, 0x0E,
    0x11, 0x14, 0x17, 0x1B,
    0x20, 0x25, 0x2B, 0x31,
    0x37, 0x3B, 0x3E, 0x3F};

SemaphoreHandle_t oledMutex = nullptr;

void OrbitSSD1327::drawPixel(int16_t x, int16_t y, uint16_t color)
{
    int16_t px = x + offsetX;
    int16_t py = y + offsetY;

    if (px < 0)
        px = 0;
    else if (px >= SCREEN_WIDTH)
        px = SCREEN_WIDTH - 1;

    if (py < 0)
        py = 0;
    else if (py >= SCREEN_HEIGHT)
        py = SCREEN_HEIGHT - 1;

    Adafruit_SSD1327::drawPixel(px, py, color);
}

void OrbitSSD1327::invalidateFullFrame()
{
    window_x1 = 0;
    window_y1 = 0;
    window_x2 = WIDTH - 1;
    window_y2 = HEIGHT - 1;
}

void OLED_MANAGER::initDisplay()
{
    if (oledMutex == nullptr)
    {
        oledMutex = xSemaphoreCreateMutex();
    }

    Serial.println("SSD1327 OLED init");
    spi.begin(OLED_CLK, -1, OLED_MOSI, OLED_CS);

    if (!oled.begin(0x3D, true))
    {
        Serial.println("Unable to initialize OLED");
        while (1)
            vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        const uint8_t init_128x128[] = {
            SSD1327_DISPLAYOFF, // 0xAE
            SSD1327_SETCONTRAST,
            0xFF,             // 0x81 -> Maximum brightness
            SSD1327_SEGREMAP, // 0xA0
            0x51,
            SSD1327_SETSTARTLINE,
            0x00, // 0xA1
            SSD1327_SETDISPLAYOFFSET,
            0x00, // 0xA2
            SSD1327_DISPLAYALLOFF,
            SSD1327_SETMULTIPLEX,
            0x7F,
            SSD1327_PHASELEN,
            0x51, // 0xB1
            SSD1327_GRAYTABLE,
            0x03, 0x05, 0x07, 0x09,
            0x0C, 0x0F, 0x12, 0x16,
            0x1A, 0x1F, 0x25, 0x2B,
            0x32, 0x38, 0x3C, 0x3F,
            SSD1327_DCLK,
            0x50, // 0xB3
            SSD1327_REGULATOR,
            0x01, // 0xAB -> Enable internal regulator
            SSD1327_PRECHARGE2,
            0x04, // 0xB6
            SSD1327_SETVCOM,
            0x0F, // 0xBE
            SSD1327_PRECHARGE,
            SSD1327_PRECHARGE_DEFAULT, // 0xBC 0x22
            SSD1327_FUNCSELB,
            0x62, // 0xD5
            SSD1327_CMDLOCK,
            0x12, // 0xFD
            SSD1327_NORMALDISPLAY,
            SSD1327_DISPLAYON};

        oled.oled_commandList(init_128x128, sizeof(init_128x128));

        oled.clearDisplay();
        oled.display();

        xSemaphoreGive(oledMutex);
    }

    startOrbitTask();
    startTransitionTask();
}

void OLED_MANAGER::display()
{
    if (displaySuppressed)
        return;

    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        oled.display();
        xSemaphoreGive(oledMutex);
    }
}

bool OLED_MANAGER::snapshotFrame(uint8_t *dest)
{
    if (dest == nullptr)
        return false;

    // Timeout instead of portMAX_DELAY: if the mutex is held longer than
    // TRANS_MUTEX_WAIT_MS the display is owned by someone else (fade/sleep
    // handling, or a task suspended while holding it) and the caller should
    // give up rather than block forever.
    if (xSemaphoreTake(oledMutex, pdMS_TO_TICKS(TRANS_MUTEX_WAIT_MS)))
    {
        memcpy(dest, oled.getBuffer(), OLED_FRAME_BYTES);
        xSemaphoreGive(oledMutex);
        return true;
    }
    return false;
}

void OLED_MANAGER::suppressDisplay(bool suppress)
{
    displaySuppressed = suppress;
}

void OLED_MANAGER::disable()
{
    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        ScreenEnabled = false;

        oled.oled_command(SSD1327_DISPLAYOFF);

        oled.oled_command(SSD1327_REGULATOR);
        oled.oled_command(0x00);

        oled.oled_command(SSD1327_PRECHARGE);
        oled.oled_command(0x00);

        xSemaphoreGive(oledMutex);
    }
}

void OLED_MANAGER::enable()
{
    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        ScreenEnabled = true;

        oled.oled_command(SSD1327_REGULATOR);
        oled.oled_command(0x01);

        oled.oled_command(SSD1327_PRECHARGE);
        oled.oled_command(SSD1327_PRECHARGE_DEFAULT);

        oled.oled_command(SSD1327_DISPLAYON);

        xSemaphoreGive(oledMutex);
    }
}

void OLED_MANAGER::fadeIn()
{

    if (!dimmed)
        return;
    bool isNight = checkForNight();
    int maxContrast = MAX_CONTRAST;
    int minContrast = MIN_CONTRAST;

    if (isNight)
    {
        maxContrast = MAX_CONTRAST_NIGHT;
        minContrast = MIN_CONTRAST_NIGHT;
    }
    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        for (int dim = minContrast; dim <= maxContrast; dim += 10)
        {
            oled.oled_command(SSD1327_SETCONTRAST);
            oled.oled_command(dim);
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        oled.oled_commandList(graytable_highCotr, sizeof(graytable_highCotr));
        dimmed = false;

        xSemaphoreGive(oledMutex);
    }
}

void OLED_MANAGER::fadeOut()
{

    if (dimmed)
        return;

    bool isNight = checkForNight();
    int maxContrast = MAX_CONTRAST;
    int minContrast = MIN_CONTRAST;
    if (isNight)
    {
        maxContrast = MAX_CONTRAST_NIGHT;
        minContrast = MIN_CONTRAST_NIGHT;
    }

    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        for (int dim = maxContrast; dim >= minContrast; dim -= 10)
        {
            oled.oled_command(SSD1327_SETCONTRAST);
            oled.oled_command(dim);
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        oled.oled_commandList(graytable_lowCotr, sizeof(graytable_lowCotr));
        dimmed = true;

        xSemaphoreGive(oledMutex);
    }
}

void OLED_MANAGER::setOffset(int16_t x, int16_t y)
{
    if (xSemaphoreTake(oledMutex, portMAX_DELAY))
    {
        oled.offsetX = x;
        oled.offsetY = y;
        xSemaphoreGive(oledMutex);
    }
}

void OLED_MANAGER::stepOrbit()
{
    orbitPhase = (orbitPhase + 1) % 4;

    int16_t x = (orbitPhase == 1 || orbitPhase == 2) ? 1 : 0;
    int16_t y = (orbitPhase == 2 || orbitPhase == 3) ? 1 : 0;

    setOffset(x, y);
}

void OLED_MANAGER::OrbitTask(void *pvParameters)
{
    OLED_MANAGER *mgr = (OLED_MANAGER *)pvParameters;

    while (true)
    {
        vTaskDelay(pdMS_TO_TICKS(SCREEN_ORBIT_INTERVAL));
        mgr->stepOrbit();
    }
}

void OLED_MANAGER::startOrbitTask()
{
    if (orbitTaskHandle == nullptr)
    {
        xTaskCreate(
            OrbitTask,
            "OLED_Orbit_Task",
            2048,
            this,
            1,
            &orbitTaskHandle);
    }
}

// ---------------------------------------------------------------------------
// Frame transition pipeline
//
// Smoothly moves the screen from the frame currently displayed to a newly
// rendered frame by physically moving pixels around: every pixel that loses
// ink is matched to a nearby pixel that gains ink and the difference travels
// between the two as a moving dot, while all the other pixels crossfade in
// place. The live frame buffer (the one returned by oled.getBuffer()) is
// animated in place and always ends up exactly equal to the target frame.
//
// The whole pipeline (snapshot -> render target -> animate) runs in a
// dedicated task so the caller is never blocked: startTransition() only
// stores the target page's render function and notifies the task. The
// caller's input handling, page changes and button processing keep running
// while the animation plays.
//
// Two speeds: transitions triggered by manual user interaction (touch,
// proximity, gestures) run fast (TRANS_FAST_STEPS / TRANS_FAST_STEP_DELAY_MS)
// for snappy feedback, while automatic page changes (screensaver cycling,
// idle entry) run at the normal, slower pace. A transition queued while one
// is running simply starts after it finishes - jobs are never dropped.
//
// Locking: the live buffer is only written by this task while a transition
// is active; showMainPage() checks transitionBusy() and skips its own
// drawing in the meantime. The OLED mutex is only held for the short SPI
// update of each animation frame, so fadeIn()/fadeOut()/disable()/enable()
// from other tasks are never blocked for long, and a task that gets
// suspended while menuTask is between frames can never strand the mutex.
// ---------------------------------------------------------------------------

// Animation tuning (TRANS_STEPS, TRANS_STEP_DELAY_MS, TRANS_FAST_STEPS,
// TRANS_FAST_STEP_DELAY_MS, TRANS_MAX_PIXELS, TRANS_GRID_N) lives in
// defines.h so it can be customized in one place.

struct TransPixel
{
    uint16_t pos; // (y << 7) | x
    uint8_t v;    // gray level 0..15
};

struct TransDot
{
    uint16_t fromPos;
    uint16_t toPos;
    uint8_t vFrom;
    uint8_t vTo;
    uint8_t startStep; // small random delay so the dots do not move in lockstep
};

static uint8_t transPrevFrame[OLED_FRAME_BYTES];
static uint8_t transTargetFrame[OLED_FRAME_BYTES];
static TransPixel transTargets[TRANS_MAX_PIXELS];
static TransDot transDots[TRANS_MAX_PIXELS];
static uint16_t transCellStart[TRANS_GRID_N * TRANS_GRID_N];
static uint16_t transCellCount[TRANS_GRID_N * TRANS_GRID_N];
static uint32_t transRng = 0x9E3779B9u;
// Job generation counters: transJobGen is bumped by the writer (menuTask)
// for every queued job; transLastRunGen is the last generation the
// transition task picked up. A job is pending while the two differ - that
// is what transitionBusy() checks. The job slot itself is never cleared, so
// it cannot answer "is something still queued" (it would stay non-null
// forever after the first job and wedge waitForTransition/showMainPage).
static volatile uint32_t transJobGen = 0;
static volatile uint32_t transLastRunGen = 0;

// The SSD1327 frame buffer is 4 bits per pixel, stored row-major with two
// pixels per byte (even x in the high nibble, odd x in the low nibble).
static inline uint8_t framePixelGet(const uint8_t *buf, int16_t x, int16_t y)
{
    uint8_t b = buf[x / 2 + y * (SCREEN_WIDTH / 2)];
    return (x & 1) ? (b & 0x0F) : (b >> 4);
}

static inline void framePixelSet(uint8_t *buf, int16_t x, int16_t y, uint8_t v)
{
    uint8_t *p = &buf[x / 2 + y * (SCREEN_WIDTH / 2)];
    if (x & 1)
    {
        *p = (uint8_t)((*p & 0xF0) | (v & 0x0F));
    }
    else
    {
        *p = (uint8_t)((*p & 0x0F) | ((v & 0x0F) << 4));
    }
}

static inline uint32_t transRand()
{
    transRng = transRng * 1664525u + 1013904223u;
    return transRng >> 8;
}

void OLED_MANAGER::startTransition(void (*renderTarget)(), bool fast)
{
    if (renderTarget == nullptr || transitionTaskHandle == nullptr)
        return;

    // Single writer (menuTask): store the latest job (render function and
    // speed), bump the generation, then notify. The slots are never cleared,
    // so the task always picks up the newest job; the generation counter
    // tells it (and transitionBusy) whether that job has already been
    // picked up.
    pendingRenderTarget = renderTarget;
    pendingTransitionFast = fast;
    transJobGen++;
    xTaskNotifyGive(transitionTaskHandle);
}

bool OLED_MANAGER::transitionBusy()
{
    return transJobGen != transLastRunGen || transitionRunning == true;
}

void OLED_MANAGER::waitForTransition()
{
    // Block until no transition is queued or running. Callers that are about
    // to draw their own screen (e.g. entering the menu from the main page)
    // use this so the animation cannot paint over it afterwards.
    while (transitionBusy())
    {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void OLED_MANAGER::TransitionTask(void *pvParameters)
{
    OLED_MANAGER *mgr = (OLED_MANAGER *)pvParameters;

    while (true)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        // The slot always holds the latest job and is deliberately never
        // cleared here, so jobs queued during an animation are never lost;
        // the generation counter decides whether this notification still has
        // a new job to run (and keeps transitionBusy() accurate). Single
        // writer (menuTask), so no locking is needed; on the rare preemption
        // overlap the same page can be rendered twice, which is a no-op
        // because the second pass finds prev == target and returns early.
        uint32_t gen = transJobGen;
        if (gen == transLastRunGen)
            continue; // stale notification, that job was already picked up

        // Claim the task as busy BEFORE marking the generation as picked up,
        // so transitionBusy() can never observe a gap between "job claimed"
        // and "task running" - a caller in waitForTransition() could
        // otherwise slip through that gap and draw over the animation.
        mgr->transitionRunning = true;
        transLastRunGen = gen;
        void (*renderTarget)() = mgr->pendingRenderTarget;
        bool fast = mgr->pendingTransitionFast;

        if (renderTarget != nullptr)
        {
            mgr->runTransitionJob(renderTarget, fast);
        }
        else
        {
            mgr->transitionRunning = false;
        }
    }
}

void OLED_MANAGER::startTransitionTask()
{
    if (transitionTaskHandle == nullptr)
    {
        xTaskCreate(
            TransitionTask,
            "TransTask",
            8192,
            this,
            2,
            &transitionTaskHandle);
    }
}

void OLED_MANAGER::runTransitionJob(void (*renderTarget)(), bool fast)
{
    transitionRunning = true;

    // 1) Snapshot the frame currently on screen: this is where the
    //    animation starts.
    if (!snapshotFrame(transPrevFrame))
    {
        transitionRunning = false;
        return;
    }

    // 2) Render the target page into the live buffer. display() is
    //    suppressed so the panel is not updated with the target frame
    //    before the animation starts.
    suppressDisplay(true);
    renderTarget();
    suppressDisplay(false);

    // 3) Snapshot the rendered frame: this is where the animation ends.
    if (!snapshotFrame(transTargetFrame))
    {
        transitionRunning = false;
        return;
    }

    // 4) Animate prev -> target in place on the live buffer at the
    //    requested speed (fast for manual interaction, normal otherwise).
    animateTransition(fast);

    transitionRunning = false;
}

void OLED_MANAGER::animateTransition(bool fast)
{
    uint8_t *live = oled.getBuffer();

    if (memcmp(transPrevFrame, transTargetFrame, OLED_FRAME_BYTES) == 0)
    {
        // Nothing changed visually; make sure the live buffer matches the
        // target (the screen already shows it).
        memcpy(live, transTargetFrame, OLED_FRAME_BYTES);
        return;
    }

    // Fast transitions (manual user interaction) run fewer steps with a
    // shorter pause; automatic ones use the normal, slower pace.
    const int totalSteps = fast ? TRANS_FAST_STEPS : TRANS_STEPS;
    const int stepDelayMs = fast ? TRANS_FAST_STEP_DELAY_MS : TRANS_STEP_DELAY_MS;
    int dotSpan = totalSteps - 3; // stagger window for the moving dots
    if (dotSpan < 1)
        dotSpan = 1;
    const int stagger = totalSteps / 3 + 1; // startStep range: 4 normal, 2 fast

    // Collect the pixels that gain ink (targets) and bucket sort them
    // into an 8x8 grid so surplus pixels can be matched to a nearby one.
    memset(transCellCount, 0, sizeof(transCellCount));
    uint16_t targetCount = 0;
    for (int16_t y = 0; y < SCREEN_HEIGHT; y++)
    {
        for (int16_t x = 0; x < SCREEN_WIDTH; x++)
        {
            uint8_t o = framePixelGet(transPrevFrame, x, y);
            uint8_t n = framePixelGet(transTargetFrame, x, y);
            if (n > o && targetCount < TRANS_MAX_PIXELS)
            {
                transCellCount[(y / 16) * TRANS_GRID_N + (x / 16)]++;
                targetCount++;
            }
        }
    }

    uint16_t offset = 0;
    for (int i = 0; i < TRANS_GRID_N * TRANS_GRID_N; i++)
    {
        transCellStart[i] = offset;
        offset += transCellCount[i];
    }

    memset(transCellCount, 0, sizeof(transCellCount)); // now used as fill index
    uint16_t filled = 0;
    for (int16_t y = 0; y < SCREEN_HEIGHT; y++)
    {
        for (int16_t x = 0; x < SCREEN_WIDTH; x++)
        {
            uint8_t o = framePixelGet(transPrevFrame, x, y);
            uint8_t n = framePixelGet(transTargetFrame, x, y);
            if (n > o && filled < TRANS_MAX_PIXELS)
            {
                int cell = (y / 16) * TRANS_GRID_N + (x / 16);
                uint16_t slot = transCellStart[cell] + transCellCount[cell];
                transTargets[slot].pos = (uint16_t)((y << 7) | x);
                transTargets[slot].v = n;
                transCellCount[cell]++;
                filled++;
            }
        }
    }

    // Match every pixel that loses ink to the closest remaining target
    // and remember the journey as a moving dot. Unmatched ink just
    // crossfades in place (handled by the base pass below).
    uint16_t dotCount = 0;
    for (int16_t y = 0; y < SCREEN_HEIGHT && dotCount < TRANS_MAX_PIXELS; y++)
    {
        for (int16_t x = 0; x < SCREEN_WIDTH && dotCount < TRANS_MAX_PIXELS; x++)
        {
            uint8_t o = framePixelGet(transPrevFrame, x, y);
            uint8_t n = framePixelGet(transTargetFrame, x, y);
            if (o <= n)
                continue;

            int16_t cx = x / 16;
            int16_t cy = y / 16;
            int foundCell = -1;
            for (int r = 0; r < TRANS_GRID_N && foundCell < 0; r++)
            {
                for (int dy = -r; dy <= r && foundCell < 0; dy++)
                {
                    for (int dx = -r; dx <= r; dx++)
                    {
                        int adx = dx < 0 ? -dx : dx;
                        int ady = dy < 0 ? -dy : dy;
                        if (adx < r && ady < r)
                            continue; // interior cell, already searched

                        int16_t nx = cx + dx;
                        int16_t ny = cy + dy;
                        if (nx < 0 || nx >= TRANS_GRID_N || ny < 0 || ny >= TRANS_GRID_N)
                            continue;

                        int cell = ny * TRANS_GRID_N + nx;
                        if (transCellCount[cell] > 0)
                            foundCell = cell;
                    }
                }
            }
            if (foundCell < 0)
                continue; // no target left, this ink crossfades in place

            uint16_t k = transCellStart[foundCell] + (uint16_t)(transRand() % transCellCount[foundCell]);
            uint16_t last = transCellStart[foundCell] + transCellCount[foundCell] - 1;
            TransPixel tmp = transTargets[k];
            transTargets[k] = transTargets[last];
            transTargets[last] = tmp;
            transCellCount[foundCell]--;

            transDots[dotCount].fromPos = (uint16_t)((y << 7) | x);
            transDots[dotCount].toPos = transTargets[k].pos;
            transDots[dotCount].vFrom = (uint8_t)(o - n);
            transDots[dotCount].vTo = transTargets[k].v;
            transDots[dotCount].startStep = (uint8_t)(transRand() % stagger);
            dotCount++;
        }
    }

    // Animate: every frame crossfades the whole frame and moves the dots.
    int vstep = 0;

    while (vstep < totalSteps)
    {
        vstep += 1;

        int alpha = (vstep * 16) / totalSteps; // 1..16, clamped below
        if (alpha > 16)
            alpha = 16;

        for (int16_t y = 0; y < SCREEN_HEIGHT; y++)
        {
            for (int16_t x = 0; x < SCREEN_WIDTH; x++)
            {
                uint8_t o = framePixelGet(transPrevFrame, x, y);
                uint8_t n = framePixelGet(transTargetFrame, x, y);
                uint8_t v;
                if (o >= n)
                {
                    v = (uint8_t)(n + ((o - n) * (16 - alpha)) / 16);
                }
                else
                {
                    v = (uint8_t)((n * alpha) / 16);
                }
                framePixelSet(live, x, y, v);
            }
        }

        for (uint16_t i = 0; i < dotCount; i++)
        {
            int16_t fx = transDots[i].fromPos & 0x7F;
            int16_t fy = transDots[i].fromPos >> 7;
            int16_t tx = transDots[i].toPos & 0x7F;
            int16_t ty = transDots[i].toPos >> 7;

            int a = (vstep - (int)transDots[i].startStep) * 16 / dotSpan;
            if (a < 0)
                a = 0;
            if (a > 16)
                a = 16;

            uint8_t nOrigin = framePixelGet(transTargetFrame, fx, fy);
            if (a == 0)
            {
                // Still waiting: the origin keeps its full old value
                // (new value + excess) so the frame looks unchanged.
                framePixelSet(live, fx, fy, (uint8_t)(transDots[i].vFrom + nOrigin));
            }
            else
            {
                // The origin keeps only what the new frame needs there
                // and the excess ink travels to the target pixel.
                framePixelSet(live, fx, fy, nOrigin);
                int16_t px = fx + ((tx - fx) * a) / 16;
                int16_t py = fy + ((ty - fy) * a) / 16;
                uint8_t v = (uint8_t)(transDots[i].vFrom + ((int16_t)transDots[i].vTo - transDots[i].vFrom) * a / 16);
                framePixelSet(live, px, py, v);
            }
        }

        // Short SPI update - the only place the OLED mutex is held. The
        // timeout (instead of portMAX_DELAY) means a display owner that got
        // suspended while holding the mutex (the battery/alarm suspend
        // contract) can never wedge the pipeline: on timeout the animation
        // stops and whoever owns the display keeps it.
        if (xSemaphoreTake(oledMutex, pdMS_TO_TICKS(TRANS_MUTEX_WAIT_MS)))
        {
            oled.invalidateFullFrame();
            oled.display();
            xSemaphoreGive(oledMutex);
        }
        else
        {
            break; // display owner stuck or asleep; stop animating
        }

        if (vstep < totalSteps)
            vTaskDelay(pdMS_TO_TICKS(stepDelayMs));
    }

    // Make sure the final frame is exactly the new one. The buffer is
    // already correct even if this display update is skipped (the mutex is
    // owned by someone else), so a timeout here just means "not now".
    memcpy(live, transTargetFrame, OLED_FRAME_BYTES);
    if (xSemaphoreTake(oledMutex, pdMS_TO_TICKS(TRANS_MUTEX_WAIT_MS)))
    {
        oled.invalidateFullFrame();
        oled.display();
        xSemaphoreGive(oledMutex);
    }
}