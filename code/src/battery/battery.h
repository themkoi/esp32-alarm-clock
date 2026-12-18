#pragma once

#include "../defines.h"

int getBatteryPercentage();
float getBatteryVoltage();
void createBatteryTask();

void listenToSleep();

bool checkPower();

extern int batteryPercentage;
extern bool powerConnected;
extern bool charging;
extern bool wentToSleep;
extern bool batterySleepMode;
extern bool goToSleep;
extern float batteryVoltage;
