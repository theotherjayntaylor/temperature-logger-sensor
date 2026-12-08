#include <Arduino.h>
#include <esp_system.h>
#include "pins.h"
#include "main.h"
#include "networkinfo.h"

#include <WiFi.h>
#include <WiFiUdp.h>
#include <HTTPClient.h>
#include "esp_sleep.h"
#include "driver/temp_sensor.h"
#include <OneWire.h>
#include <DallasTemperature.h>

#define DEBUG_MODE 2 // 0 is full debug, 1 is sleep mode plus logging to server, 2 is production mode

// clang-format off
#if DEBUG_MODE == 0
  #define DEBUG_BEGIN(x) Serial.begin(115200); delay(200)
  #define DEBUG_PRINT(x) Serial.print(x)
  #define DEBUG_PRINTLN(x) Serial.println(x)
  #define DEBUG_DELAY(x) delay(x)
  #define LIGHT_SLEEP(x) delay(x / 1000)
  #define DEEP_SLEEP(x) delay(x / 1000); goto RESTART
  #define SAMPLE_COUNT 5                // batch 5, do an upload.
  #define DEEP_SLEEP_DURATION_MS 3000 // 3 seconds
#elif DEBUG_MODE == 1
  #define DEBUG_BEGIN(x)
  #define DEBUG_PRINT(x) Serial.print(x)
  #define DEBUG_PRINTLN(x) Serial.println(x)
  #define DEBUG_DELAY(x)
  #define LIGHT_SLEEP(x) esp_sleep_enable_timer_wakeup(x); esp_light_sleep_start()
  #define DEEP_SLEEP(x) esp_sleep_enable_timer_wakeup(x); esp_deep_sleep_start();
  #define SAMPLE_COUNT 5                // batch 10, do an upload.
  #define DEEP_SLEEP_DURATION_MS 3000 // 30 seconds
#else
  #define DEBUG_BEGIN(x)
  #define DEBUG_PRINT(x)
  #define DEBUG_PRINTLN(x)
  #define DEBUG_DELAY(x)
  #define LIGHT_SLEEP(x) esp_sleep_enable_timer_wakeup(x); esp_light_sleep_start()
  #define DEEP_SLEEP(x) esp_sleep_enable_timer_wakeup(x); esp_deep_sleep_start();
  #define SAMPLE_COUNT 16                // batch 16, do an upload about every 4 hours
  #define DEEP_SLEEP_DURATION_MS 900000 // 15 minutes

#endif
// clang-format on

#define MAX_SENSORS 6
struct TemperatureSample
{
  float temperature;
  uint64_t sensorId;
};

RTC_DATA_ATTR volatile int bootCount = 0;
RTC_DATA_ATTR volatile int resetFlag = 0;
// Whether resetFlag holds a real, not-yet-reported reset reason. Needed
// because 0 is both "cleared, nothing to report" and the legitimate
// ESP_RST_UNKNOWN reason code, so the int alone can't tell them apart.
RTC_DATA_ATTR volatile bool hasResetReason = false;

RTC_DATA_ATTR volatile TemperatureSample temperatureSamples[MAX_SENSORS][SAMPLE_COUNT];

// temperature sensor data to be saved
RTC_DATA_ATTR volatile bool hasSensorAddresses = false;
RTC_DATA_ATTR volatile int numSensors = 0;
RTC_DATA_ATTR volatile uint8_t sensorAddress1[8] = {0};
RTC_DATA_ATTR volatile uint8_t sensorAddress2[8] = {0};
RTC_DATA_ATTR volatile uint8_t sensorAddress3[8] = {0};
RTC_DATA_ATTR volatile uint8_t sensorAddress4[8] = {0};
RTC_DATA_ATTR volatile uint8_t sensorAddress5[8] = {0};
RTC_DATA_ATTR volatile uint8_t sensorAddress6[8] = {0};
RTC_DATA_ATTR volatile uint8_t *sensorAddressArray[] = {sensorAddress1, sensorAddress2, sensorAddress3, sensorAddress4, sensorAddress5, sensorAddress6};

void readTheTemperatures()
{
  DEBUG_PRINTLN("reading temps:");
  // power the sensors
  pinMode(tempGnd, OUTPUT);
  digitalWrite(tempGnd, LOW);

  pinMode(tempVcc, OUTPUT);
  digitalWrite(tempVcc, HIGH);

  // Hold GPIO states during light sleep to keep sensor powered
  gpio_hold_en((gpio_num_t)tempGnd);
  gpio_hold_en((gpio_num_t)tempVcc);

  // Light sleep for sensor power stabilization
  LIGHT_SLEEP(20 * 1000);
  pinMode(oneWireBusPin, INPUT); // INPUT_PULLUP to enable internal pullup

  // Initialize OneWire and DallasTemperature
  OneWire oneWire(oneWireBusPin);
  DallasTemperature sensors(&oneWire);
  sensors.begin();

  numSensors = sensors.getDeviceCount();
  // Get sensor address on first boot
  if (!hasSensorAddresses)
  {
    DEBUG_PRINTLN("Do not have stored sensor addresses.  Retrieving them.");
    for (int i = 0; i < numSensors; i++)
    {
      sensors.getAddress((uint8_t *)sensorAddressArray[i], i);
    }
    hasSensorAddresses = true;
  }
  else
  {
    DEBUG_PRINTLN("Sensor address already stored.");
  }
  sensors.setWaitForConversion(false);
  sensors.requestTemperatures();
  LIGHT_SLEEP(650 * 1000);

  for (int i = 0; i < numSensors; i++)
  {
    temperatureSamples[i][bootCount % SAMPLE_COUNT].temperature = sensors.getTempCByIndex(i);
    temperatureSamples[i][bootCount % SAMPLE_COUNT].sensorId = addressToUint64((uint8_t *)sensorAddressArray[i]);
  }

  // Release GPIO holds and power off the sensor
  gpio_hold_dis((gpio_num_t)tempGnd);
  gpio_hold_dis((gpio_num_t)tempVcc);

  digitalWrite(oneWireBusPin, LOW);
  pinMode(oneWireBusPin, INPUT); // Float the pin to prevent current leak
  pinMode(tempVcc, INPUT);       // Disable internal pullup to prevent current leak
  pinMode(tempGnd, INPUT);       // Float the pin to prevent current leak
}

uint64_t addressToUint64(DeviceAddress sensorAddress)
{
  uint64_t addr64 = 0;
  memcpy(&addr64, sensorAddress, sizeof(uint64_t));
  return addr64;
}

void setup()
{
  DEBUG_BEGIN(115200);
  DEBUG_DELAY(200);
  // has this thing crashed?
  esp_reset_reason_t reason = esp_reset_reason();
  // Only latch non-deep-sleep (anomalous) reasons. resetFlag survives in RTC memory
  // across the normal deep-sleep wake cycles between uploads, so a crash gets reported
  // on the next batched upload instead of being overwritten by the following wake's
  // ESP_RST_DEEPSLEEP reading before it's ever sent.
  if (reason != ESP_RST_DEEPSLEEP)
  {
    resetFlag = reason;
    hasResetReason = true;
    DEBUG_PRINT("Reset Reason: ");
    DEBUG_PRINTLN(resetFlag);
  }

RESTART:
  readTheTemperatures();
  bootCount++;
  DEBUG_PRINT("Boot number: ");
  DEBUG_PRINTLN(bootCount);

  if (bootCount >= SAMPLE_COUNT)
  {
    DEBUG_PRINTLN("Counter reached SAMPLE_COUNT");

    bool connected = connectWifi();
    bool dataSent = connected && sendData();
    DEBUG_PRINTLN("Data Sent!");
    disconnectWifi();

    bootCount = 0;
    // Only clear the latched reset reason once the server has actually
    // acknowledged it; otherwise it's carried forward to the next upload
    // attempt instead of being silently dropped.
    if (dataSent)
    {
      resetFlag = 0;
      hasResetReason = false;
    }
  }

  DEBUG_PRINTLN("Entering deep sleep...");

  DEEP_SLEEP(DEEP_SLEEP_DURATION_MS * 1000);
}

bool connectWifi()
{
  DEBUG_PRINTLN("Starting WiFi...");
  bool successfulConnection = false;
  int maxAttempts = 20;
  int attempts = 0;

  WiFi.config(deviceIpAddress, deviceGateway, deviceSubnet, deviceDNS);
  WiFi.begin(ssid, password);

  // Start at 8.5 dBm for ~30 ft range; bump to WIFI_POWER_11dBm if RSSI is weak
  // see wifi.rssi() down below for testing
  WiFi.setTxPower(WIFI_POWER_8_5dBm);

  while (WiFi.status() != WL_CONNECTED && attempts < maxAttempts)
  {
    delay(5000);

    attempts++;
#if DEBUG_MODE == 0
    if (attempts % 20 == 0)
    {
      DEBUG_PRINT(".");
    }
#endif
    successfulConnection = WiFi.status() == WL_CONNECTED;
    if (!successfulConnection)
    {
      DEBUG_PRINTLN(WiFi.status());
      DEBUG_PRINTLN("\nFailed to connect to WiFi");
    }
  }

  // this outputs the wifi signal strength.  Use it with setTxPower to check whether this is working
  DEBUG_PRINT("wifi Received Signal Strength Indcator: ");
  DEBUG_PRINTLN(WiFi.RSSI());

  return successfulConnection;
}

bool sendData()
{
  HTTPClient http;
  http.begin(APIipAddress, ipPort, apiEndpoint);
  http.addHeader("Content-Type", "application/json");
  String jsonPayload = "{";
  jsonPayload += temperatureArrayToJson();
  jsonPayload += getResetReason();

  jsonPayload += "}";

  int httpResponseCode = http.POST(jsonPayload);

  if (httpResponseCode > 0)
  {
    Serial.print("HTTP Response code: ");
    Serial.println(httpResponseCode);
    Serial.println(http.getString());
  }
  else
  {
    Serial.print("Error code: ");
    Serial.println(httpResponseCode);
  }

  return httpResponseCode >= 200 && httpResponseCode < 300;
}

void disconnectWifi()
{
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  DEBUG_PRINTLN("Wifi Off");
}

String temperatureArrayToJson()
{
  String jsonString = "\"sensorData\":[";
  for (int i = 0; i < numSensors; i++)
  {
    for (int j = 0; j < SAMPLE_COUNT; j++)
    {
      jsonString += "{\"order\":\"" + String(j) + "\",";
      jsonString += "\"id\":\"" + uint64ToHexString(temperatureSamples[i][j].sensorId) + "\",";
      jsonString += "\"value\":\"" + String(temperatureSamples[i][j].temperature) + "\"}";
      if (j == (SAMPLE_COUNT - 1) && i == (numSensors - 1))
      {
        jsonString += "";
      }
      else
      {
        jsonString += ",";
      }
    }
  }
  jsonString += "],\"intervalms\":\"";
  jsonString += DEEP_SLEEP_DURATION_MS + 1000;
  jsonString += "\"";

  return jsonString;
}

String getResetReason()
{
  if (!hasResetReason)
  {
    return "";
  }
  String resetJson = ",\"lastResetReason\":\"";
  resetJson += String(resetFlag);
  resetJson += "\"";
  return resetJson;
}

String uint64ToHexString(uint64_t value)
{
  char buffer[17]; // 16 hex characters + 1 null terminator
  uint32_t high = (uint32_t)(value >> 32);
  uint32_t low = (uint32_t)(value & 0xFFFFFFFFULL);

  snprintf(buffer, sizeof(buffer), "%08lX%08lX", (unsigned long)high, (unsigned long)low);
  return String(buffer);
}

void loop()
{
  delay(1000);
}
