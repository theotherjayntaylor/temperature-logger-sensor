#ifndef MAIN_H
#define MAIN_H

#include <DallasTemperature.h>

void readTheTemperatures();
bool connectWifi();
void sendData();
void disconnectWifi();
String temperatureArrayToJson();
uint64_t addressToUint64(DeviceAddress sensorAddress);
String uint64ToHexString(uint64_t value);
String getResetReason();
#endif