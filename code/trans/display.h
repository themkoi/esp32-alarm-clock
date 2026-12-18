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
    void transition(const uint8_t *prevBuffer, const uint8_t *newBuffer);

private:
    uint8_t orbitPhase = 0;
    TaskHandle_t orbitTaskHandle = nullptr;
    bool displaySuppressed = false;

    static void OrbitTask(void *pvParameters);
};

extern OrbitSSD1327 oled;
extern OLED_MANAGER oledMana;
