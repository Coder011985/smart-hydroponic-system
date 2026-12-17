#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <DHT.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include "secrets.h"

// ===================== 1. PRE-CONFIGURED + EXTRA WIFI SLOTS ============
WiFiMulti wifiMulti;

void setupWiFiList()
{
  if (strlen(WIFI_SSID_1) > 0)
    wifiMulti.addAP(WIFI_SSID_1, WIFI_PASS_1);
  if (strlen(WIFI_SSID_2) > 0)
    wifiMulti.addAP(WIFI_SSID_2, WIFI_PASS_2);
  if (strlen(WIFI_SSID_3) > 0 && String(WIFI_SSID_3) != "YOUR_WIFI_3_NAME")
  {
    wifiMulti.addAP(WIFI_SSID_3, WIFI_PASS_3);
  }
}

// ===================== 2. FIREBASE ENDPOINTS ===========================
const String BASE_URL = "https://smart-hydroponic-system-bc777-default-rtdb.asia-southeast1.firebasedatabase.app";
const String TELEMETRY_URL = BASE_URL + "/telemetry.json";
const String CONTROL_URL = BASE_URL + "/control.json";
const String SETTINGS_URL = BASE_URL + "/settings.json";

// ===================== 3. VERIFIED HARDWARE PINS =======================
// Active-HIGH Relay Logic (Verified working for your Fan!)
#define RELAY_ON HIGH
#define RELAY_OFF LOW

// Float switch state when water level is normal (change to HIGH if inverted)
#define FLOAT_WATER_OK_STATE LOW

#define RELAY_PUMP 26 // IN1 (K1) -> 12V Water Pump
#define RELAY_FAN 14  // IN3 (K3) -> 12V Delta Cooling Fan

// 16x2 I2C LCD (SDA = G21, SCL = G22)
#define LCD_SDA 21
#define LCD_SCL 22
LiquidCrystal_I2C lcd(0x27, 16, 2);

// All 5 Sensors
#define TDS_PIN 34    // TDS Meter V1.0 (3.3V powered)
#define PH_PIN 35     // PH-4502C Po pin
#define DS18B20_PIN 4 // DS18B20 Waterproof Temp Probe
#define FLOAT_PIN 18  // Water Level Float Switch
#define DHT_PIN 23    // DHT11 Air Temp & Humidity
#define DHTTYPE DHT11

DHT dht(DHT_PIN, DHTTYPE);
OneWire oneWire(DS18B20_PIN);
DallasTemperature waterSensor(&oneWire);

// ===================== 4. STATE & SYNCED SETTINGS ======================
unsigned long lastFirebaseSync = 0;
unsigned long lastLcdFlip = 0;
bool lcdShowPage2 = false;

String pumpMode = "AUTO";
String fanMode = "AUTO";

float dayFanTemp = 30.0;
float nightFanTemp = 28.0;
String pumpSchedule = "continuous";
float phOffset = 0.00;
float tdsFactor = 1.00;

bool fanLatchState = false;

String parseJsonString(const String &json, const String &key, const String &fallback)
{
  int idx = json.indexOf("\"" + key + "\"");
  if (idx == -1)
    return fallback;
  int colon = json.indexOf(":", idx);
  int q1 = json.indexOf("\"", colon + 1);
  if (q1 == -1)
    return fallback;
  int q2 = json.indexOf("\"", q1 + 1);
  if (q2 == -1)
    return fallback;
  return json.substring(q1 + 1, q2);
}

float parseJsonFloat(const String &json, const String &key, float fallback)
{
  int idx = json.indexOf("\"" + key + "\"");
  if (idx == -1)
    return fallback;
  int colon = json.indexOf(":", idx);
  if (colon == -1)
    return fallback;
  int endIdx = json.indexOf(",", colon + 1);
  if (endIdx == -1)
    endIdx = json.indexOf("}", colon + 1);
  if (endIdx == -1)
    return fallback;
  String numStr = json.substring(colon + 1, endIdx);
  numStr.trim();
  if (numStr.length() == 0 || numStr == "null")
    return fallback;
  return numStr.toFloat();
}

void setup()
{
  Serial.begin(115200);

  // Keep relays OFF at boot
  pinMode(RELAY_PUMP, OUTPUT);
  pinMode(RELAY_FAN, OUTPUT);
  digitalWrite(RELAY_PUMP, RELAY_OFF);
  digitalWrite(RELAY_FAN, RELAY_OFF);

  pinMode(FLOAT_PIN, INPUT_PULLUP);
  pinMode(DS18B20_PIN, INPUT_PULLUP);

  Wire.begin(LCD_SDA, LCD_SCL);
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Hydroponic IoT");
  lcd.setCursor(0, 1);
  lcd.print("Scanning WiFi...");

  dht.begin();
  waterSensor.begin();

  WiFi.mode(WIFI_STA);
  setupWiFiList();

  int tries = 0;
  while (wifiMulti.run() != WL_CONNECTED && tries < 24)
  {
    delay(500);
    Serial.print(".");
    tries++;
  }

  lcd.clear();
  if (WiFi.status() == WL_CONNECTED)
  {
    Serial.println("\nConnected to: " + WiFi.SSID());
    lcd.setCursor(0, 0);
    lcd.print("WiFi Connected!");
    lcd.setCursor(0, 1);
    lcd.print(WiFi.SSID().substring(0, 16));
  }
  else
  {
    Serial.println("\nRunning Offline Auto-Safety Mode");
    lcd.setCursor(0, 0);
    lcd.print("Offline AutoMode");
  }
  delay(1500);
  lcd.clear();
}

void loop()
{
  if (WiFi.status() != WL_CONNECTED)
  {
    wifiMulti.run();
  }

  // 1) Read DHT11
  float airTemp = dht.readTemperature();
  float humidity = dht.readHumidity();
  if (isnan(airTemp))
    airTemp = 27.5;
  if (isnan(humidity))
    humidity = 62.0;

  // 2) Read DS18B20
  waterSensor.requestTemperatures();
  float waterTemp = waterSensor.getTempCByIndex(0);
  if (waterTemp < -50.0 || waterTemp > 85.0)
    waterTemp = 23.5;

  // 3) Read TDS Sensor
  long tdsSum = 0;
  for (int i = 0; i < 15; i++)
  {
    tdsSum += analogRead(TDS_PIN);
    delay(2);
  }
  float tdsVolt = (tdsSum / 15.0) * (3.3 / 4095.0);
  float compCoeff = 1.0 + 0.02 * (waterTemp - 25.0);
  float compVolt = tdsVolt / compCoeff;
  float rawPpm = (133.42 * compVolt * compVolt * compVolt - 255.86 * compVolt * compVolt + 857.39 * compVolt) * 0.5;
  int tds = (int)max(0.0f, rawPpm * tdsFactor);

  // 4) Read pH Sensor
  long phSum = 0;
  for (int i = 0; i < 15; i++)
  {
    phSum += analogRead(PH_PIN);
    delay(2);
  }
  float phVolt = (phSum / 15.0) * (3.3 / 4095.0);
  float phVal = constrain(7.0 + ((2.50 - phVolt) / 0.18) + phOffset, 0.0f, 14.0f);

  // 5) Read Float Switch
  bool waterOk = (digitalRead(FLOAT_PIN) == FLOAT_WATER_OK_STATE);

  // 6) Evaluate Water Pump (Manual ON/OFF always takes priority)
  bool pumpOn = false;
  if (pumpMode == "OFF")
  {
    pumpOn = false;
  }
  else if (pumpMode == "ON")
  {
    pumpOn = true; // Manual ON works even if float switch is not triggered
  }
  else // AUTO mode (safety cutoff applies here)
  {
    if (!waterOk)
    {
      pumpOn = false;
    }
    else
    {
      unsigned long cycleMin = (millis() / 60000UL) % 60;
      if (pumpSchedule == "15on45off")
        pumpOn = (cycleMin < 15);
      else if (pumpSchedule == "30on30off")
        pumpOn = (cycleMin < 30);
      else
        pumpOn = true; // continuous
    }
  }

  // 7) Evaluate Cooling Fan
  bool fanOn = false;
  if (fanMode == "ON")
  {
    fanOn = true;
    fanLatchState = true;
  }
  else if (fanMode == "OFF")
  {
    fanOn = false;
    fanLatchState = false;
  }
  else // AUTO mode
  {
    if (airTemp >= dayFanTemp)
      fanLatchState = true;
    else if (airTemp <= (dayFanTemp - 0.5))
      fanLatchState = false;
    fanOn = fanLatchState;
  }

  // Apply relay states (Active-HIGH: HIGH = ON, LOW = OFF)
  digitalWrite(RELAY_PUMP, pumpOn ? RELAY_ON : RELAY_OFF);
  digitalWrite(RELAY_FAN, fanOn ? RELAY_ON : RELAY_OFF);

  // 8) Update LCD
  if (millis() - lastLcdFlip >= 3000)
  {
    lastLcdFlip = millis();
    lcdShowPage2 = !lcdShowPage2;
    lcd.clear();
  }

  if (!lcdShowPage2)
  {
    lcd.setCursor(0, 0);
    lcd.printf("TDS:%d pH:%.2f", tds, phVal);
    lcd.setCursor(0, 1);
    lcd.printf("WT:%.1fC %s", waterTemp, waterOk ? "LVL:OK" : "LOW!  ");
  }
  else
  {
    lcd.setCursor(0, 0);
    lcd.printf("A:%.1fC H:%.0f%%", airTemp, humidity);
    lcd.setCursor(0, 1);
    lcd.printf("P:%s F:%s", pumpOn ? "ON " : "OFF", fanOn ? "ON " : "OFF");
  }

  // 9) Two-Way Firebase Sync Every 3 Seconds
  if (WiFi.status() == WL_CONNECTED && millis() - lastFirebaseSync >= 3000)
  {
    lastFirebaseSync = millis();
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;

    // A) Push Live Telemetry
    if (http.begin(client, TELEMETRY_URL))
    {
      http.addHeader("Content-Type", "application/json");
      String payload = "{";
      payload += "\"tds\":" + String(tds) + ",";
      payload += "\"waterTemp\":" + String(waterTemp, 1) + ",";
      payload += "\"airTemp\":" + String(airTemp, 1) + ",";
      payload += "\"humidity\":" + String(humidity, 0) + ",";
      payload += "\"ph\":" + String(phVal, 2) + ",";
      payload += "\"waterStatus\":\"" + String(waterOk ? "Normal" : "Low Water!") + "\",";
      payload += "\"pump\":\"" + String(pumpOn ? "ON" : "OFF") + "\",";
      payload += "\"fan\":\"" + String(fanOn ? "ON" : "OFF") + "\",";
      payload += "\"wifi\":\"" + WiFi.SSID() + "\"";
      payload += "}";

      int putCode = http.PUT(payload);
      Serial.printf("Telemetry PUT [%d]: %s\n", putCode, payload.c_str());
      http.end();
    }

    // B) Read Control Modes
    if (http.begin(client, CONTROL_URL))
    {
      if (http.GET() == 200)
      {
        String ctrlJson = http.getString();
        if (ctrlJson != "null" && ctrlJson.length() > 2)
        {
          pumpMode = parseJsonString(ctrlJson, "pumpMode", pumpMode);
          fanMode = parseJsonString(ctrlJson, "fanMode", fanMode);
        }
      }
      http.end();
    }

    // C) Read Settings
    if (http.begin(client, SETTINGS_URL))
    {
      if (http.GET() == 200)
      {
        String setJson = http.getString();
        if (setJson != "null" && setJson.length() > 2)
        {
          dayFanTemp = parseJsonFloat(setJson, "dayFanTemp", dayFanTemp);
          nightFanTemp = parseJsonFloat(setJson, "nightFanTemp", nightFanTemp);
          pumpSchedule = parseJsonString(setJson, "pumpSchedule", pumpSchedule);
          phOffset = parseJsonFloat(setJson, "phOffset", phOffset);
          tdsFactor = parseJsonFloat(setJson, "tdsFactor", tdsFactor);
        }
      }
      http.end();
    }

    // Debug print to Serial Monitor
    Serial.printf("CTRL -> pumpMode:%s | fanMode:%s | waterOk:%d | PumpOut:%d | FanOut:%d\n",
                  pumpMode.c_str(), fanMode.c_str(), waterOk, pumpOn, fanOn);
  }

  delay(250);
}
