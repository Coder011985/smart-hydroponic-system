#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <DHT.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ===================== 1. MULTIPLE WIFI HOTSPOTS =====================
// Add as many hotspots/routers as you want using wifiMulti.addAP("Name", "Pass");
WiFiMulti wifiMulti;

void setupWiFiList()
{
  wifiMulti.addAP("POCO X7 Pro", "12345678..");
  wifiMulti.addAP("Home_WiFi", "12345678");      // Replace or add more below
  wifiMulti.addAP("Backup_Hotspot", "12345678"); // Optional 3rd hotspot
}

// ===================== 2. FIREBASE ENDPOINTS =========================
const char *FIREBASE_TELEMETRY_URL = "https://smart-hydroponic-system-bc777-default-rtdb.asia-southeast1.firebasedatabase.app/telemetry.json";
const char *FIREBASE_CONTROL_URL = "https://smart-hydroponic-system-bc777-default-rtdb.asia-southeast1.firebasedatabase.app/control.json";

// ===================== 3. VERIFIED HARDWARE PINS =====================
// 4-Channel 5V Relay Module (Active-LOW: LOW = ON, HIGH = OFF)
#define RELAY_PUMP 26 // IN1 -> 12V Water Pump
#define RELAY_LED 27  // IN2 -> 12V LED Tube Light
#define RELAY_FAN 14  // IN3 -> Delta 12V Cooling Fan

// 16x2 I2C LCD (SDA = G21, SCL = G22)
#define LCD_SDA 21
#define LCD_SCL 22
LiquidCrystal_I2C lcd(0x27, 16, 2);

// All 5 Sensors (No Breadboard, No External Resistor)
#define TDS_PIN 34    // TDS Meter V1.0 (3.3V powered)
#define PH_PIN 35     // PH-4502C Po pin (5.0V powered board, 0-3.0V output)
#define DS18B20_PIN 4 // DS18B20 Data (Uses internal pull-up)
#define FLOAT_PIN 18  // Water Level Float Switch (Dry contact to GND)
#define DHT_PIN 23    // DHT11 Data (3.3V powered)
#define DHTTYPE DHT11

DHT dht(DHT_PIN, DHTTYPE);
OneWire oneWire(DS18B20_PIN);
DallasTemperature waterSensor(&oneWire);

// ===================== 4. STATE & TIMING VARIABLES ===================
unsigned long lastFirebaseSync = 0;
unsigned long lastLcdFlip = 0;
bool lcdShowPage2 = false;

bool autoMode = true;
bool manualPump = false;
bool manualLed = true;
bool manualFan = false;

// Calibration tweaks (adjust after testing in water)
float phOffset = 0.00;
float tdsFactor = 0.50;

// Helper to parse simple JSON values from /control.json without extra libraries
bool parseJsonBool(const String &json, const String &key, bool fallback)
{
  int idx = json.indexOf("\"" + key + "\"");
  if (idx == -1)
    return fallback;
  int colon = json.indexOf(":", idx);
  if (colon == -1)
    return fallback;
  String sub = json.substring(colon + 1, colon + 12);
  sub.trim();
  if (sub.startsWith("true") || sub.startsWith("\"ON\""))
    return true;
  if (sub.startsWith("false") || sub.startsWith("\"OFF\""))
    return false;
  return fallback;
}

void setup()
{
  Serial.begin(115200);

  // Boot all relays safely OFF (HIGH = OFF on active-LOW relay modules)
  pinMode(RELAY_PUMP, OUTPUT);
  pinMode(RELAY_LED, OUTPUT);
  pinMode(RELAY_FAN, OUTPUT);
  digitalWrite(RELAY_PUMP, HIGH);
  digitalWrite(RELAY_LED, HIGH);
  digitalWrite(RELAY_FAN, HIGH);

  // Enable internal pull-ups (eliminates external resistor requirement)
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
  while (wifiMulti.run() != WL_CONNECTED && tries < 20)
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
    Serial.println("\nRunning Offline Mode");
    lcd.setCursor(0, 0);
    lcd.print("Offline AutoMode");
  }
  delay(1500);
  lcd.clear();
}

void loop()
{
  // Automatically reconnect to strongest available hotspot if disconnected
  if (WiFi.status() != WL_CONNECTED)
  {
    wifiMulti.run();
  }

  // 1) Read DHT11 Air Temp & Humidity
  float airTemp = dht.readTemperature();
  float humidity = dht.readHumidity();
  if (isnan(airTemp))
    airTemp = 27.5;
  if (isnan(humidity))
    humidity = 62.0;

  // 2) Read DS18B20 Water Temperature
  waterSensor.requestTemperatures();
  float waterTemp = waterSensor.getTempCByIndex(0);
  if (waterTemp < -50 || waterTemp > 85)
    waterTemp = 24.5;

  // 3) Read TDS Sensor (Averaged 15 samples at 3.3V)
  long tdsSum = 0;
  for (int i = 0; i < 15; i++)
  {
    tdsSum += analogRead(TDS_PIN);
    delay(2);
  }
  float tdsVolt = (tdsSum / 15.0) * (3.3 / 4095.0);
  float compCoeff = 1.0 + 0.02 * (waterTemp - 25.0);
  float compVolt = tdsVolt / compCoeff;
  int tds = (int)((133.42 * compVolt * compVolt * compVolt - 255.86 * compVolt * compVolt + 857.39 * compVolt) * tdsFactor);
  if (tds < 0)
    tds = 0;

  // 4) Read Real pH Sensor PH-4502C on G35
  long phSum = 0;
  for (int i = 0; i < 15; i++)
  {
    phSum += analogRead(PH_PIN);
    delay(2);
  }
  float phVolt = (phSum / 15.0) * (3.3 / 4095.0);
  float phVal = 7.0 + ((2.50 - phVolt) / 0.18) + phOffset;
  if (phVal < 0.0)
    phVal = 0.0;
  if (phVal > 14.0)
    phVal = 14.0;

  // 5) Read Float Switch (LOW = Water Normal, HIGH = Low Water!)
  bool waterOk = (digitalRead(FLOAT_PIN) == LOW);

  // 6) Determine Final Relay States (Auto vs Manual + Dry-Run Safety)
  bool pumpOn = autoMode ? waterOk : (waterOk && manualPump);
  bool fanOn = autoMode ? (airTemp >= 30.0) : manualFan;
  bool ledOn = autoMode ? true : manualLed;

  digitalWrite(RELAY_PUMP, pumpOn ? LOW : HIGH);
  digitalWrite(RELAY_LED, ledOn ? LOW : HIGH);
  digitalWrite(RELAY_FAN, fanOn ? LOW : HIGH);

  // 7) Update 16x2 LCD (Alternates every 3 seconds to show all 5 sensors)
  if (millis() - lastLcdFlip >= 3000)
  {
    lastLcdFlip = millis();
    lcdShowPage2 = !lcdShowPage2;
    lcd.clear();
  }

  if (!lcdShowPage2)
  {
    lcd.setCursor(0, 0);
    lcd.print("TDS:");
    lcd.print(tds);
    lcd.print(" pH:");
    lcd.print(phVal, 1);
    lcd.print("  ");

    lcd.setCursor(0, 1);
    lcd.print("WT:");
    lcd.print(waterTemp, 1);
    lcd.print("C ");
    lcd.print(waterOk ? "LVL:OK " : "LOW!   ");
  }
  else
  {
    lcd.setCursor(0, 0);
    lcd.print("A:");
    lcd.print(airTemp, 0);
    lcd.print("C H:");
    lcd.print(humidity, 0);
    lcd.print("%   ");

    lcd.setCursor(0, 1);
    lcd.print("P:");
    lcd.print(pumpOn ? "ON " : "OFF");
    lcd.print(" L:");
    lcd.print(ledOn ? "ON " : "OFF");
    lcd.print(" F:");
    lcd.print(fanOn ? "ON" : "OFF");
  }

  // 8) Two-Way Firebase Sync Every 3 Seconds
  if (WiFi.status() == WL_CONNECTED && millis() - lastFirebaseSync >= 3000)
  {
    lastFirebaseSync = millis();
    HTTPClient http;

    // A) Push Live Telemetry to /telemetry.json
    http.begin(FIREBASE_TELEMETRY_URL);
    http.addHeader("Content-Type", "application/json");

    String payload = "{";
    payload += "\"tds\":" + String(tds) + ",";
    payload += "\"waterTemp\":" + String(waterTemp, 1) + ",";
    payload += "\"airTemp\":" + String(airTemp, 1) + ",";
    payload += "\"humidity\":" + String(humidity, 0) + ",";
    payload += "\"ph\":" + String(phVal, 2) + ",";
    payload += "\"waterStatus\":\"" + String(waterOk ? "Normal" : "Low Water!") + "\",";
    payload += "\"pump\":\"" + String(pumpOn ? "ON" : "OFF") + "\",";
    payload += "\"led\":\"" + String(ledOn ? "ON" : "OFF") + "\",";
    payload += "\"fan\":\"" + String(fanOn ? "ON" : "OFF") + "\",";
    payload += "\"mode\":\"" + String(autoMode ? "AUTO" : "MANUAL") + "\",";
    payload += "\"wifi\":\"" + WiFi.SSID() + "\"";
    payload += "}";

    int putCode = http.PUT(payload);
    Serial.print("Telemetry PUT: ");
    Serial.println(putCode);
    http.end();

    // B) Read Website Control Commands from /control.json
    http.begin(FIREBASE_CONTROL_URL);
    int getCode = http.GET();
    if (getCode == 200)
    {
      String ctrlJson = http.getString();
      if (ctrlJson != "null" && ctrlJson.length() > 2)
      {
        autoMode = parseJsonBool(ctrlJson, "autoMode", autoMode);
        manualPump = parseJsonBool(ctrlJson, "pump", manualPump);
        manualLed = parseJsonBool(ctrlJson, "led", manualLed);
        manualFan = parseJsonBool(ctrlJson, "fan", manualFan);
      }
    }
    http.end();
  }

  delay(250);
}