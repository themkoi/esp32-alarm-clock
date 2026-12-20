#pragma once

#include "../../defines.h"

// Size of one 128x128 frame in RAM: 4 bits per pixel, two pixels per byte
#define OLED_FRAME_BYTES (SCREEN_WIDTH * SCREEN_HEIGHT / 2)

class OrbitSSD1327 : public Adafruit_SSD1327 {
public:
    int16_t offsetX = 0;
    int16_t offsetY = 0;

    using Adafruit_SSD1327::Adafruit_SSD1327;

    void drawPixel(int16_t x, int16_t y, uint16_t color) override;
    void invalidateFullFrame();
};

class OLED_MANAGER {
public:
    bool ScreenEnabled = true;
    bool dimmed = false;

    void initDisplay();
    void display();
    void disable();
    void enable();
    void fadeIn();
    void fadeOut();

    void setOffset(int16_t x, int16_t y);
    void stepOrbit();
    void startOrbitTask();

    bool snapshotFrame(uint8_t *dest);
    void suppressDisplay(bool suppress);

    // Frame transitions run entirely in a dedicated task, so the caller
    // (menuTask) is never blocked by the animation: hand the target page's
    // render function to startTransition() and return immediately. Input,
    // page changes and button handling keep running at full speed while the
    // transition task animates. Two speeds: fast = true (manual user
    // interaction: touch, proximity, gestures) runs a short, snappy
    // transition; fast = false (automatic page changes) runs the slower,
    // smoother one. A transition queued while one is running simply starts
    // after it finishes - jobs are never dropped.
    void startTransition(void (*renderTarget)(), bool fast);
    bool transitionBusy();
    void waitForTransition();

private:
    uint8_t orbitPhase = 0;
    TaskHandle_t orbitTaskHandle = nullptr;
    bool displaySuppressed = false;

    // Transition pipeline. startTransition() is only ever called from
    // menuTask (single writer) and stores the latest job (render function
    // and speed); TransitionTask reads the slots on every notification and
    // never clears them, so a job queued while one is running can never be
    // lost.
    void (*pendingRenderTarget)() = nullptr;
    bool pendingTransitionFast = false;
    volatile bool transitionRunning = false;
    TaskHandle_t transitionTaskHandle = nullptr;

    static void OrbitTask(void *pvParameters);
    static void TransitionTask(void *pvParameters);
    void startTransitionTask();
    void runTransitionJob(void (*renderTarget)(), bool fast);
    void animateTransition(bool fast);
};

extern OrbitSSD1327 oled;
extern OLED_MANAGER oledMana;