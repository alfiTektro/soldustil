#define BLYNK_TEMPLATE_ID "TMPL6Nw0qw4f1"
#define BLYNK_TEMPLATE_NAME "IoT Innovation"
#define BLYNK_AUTH_TOKEN "mofRJcZ6_O_V-8Lt_fyNaKUYRlSgPjjX"

#include <WiFi.h>
#include <BlynkSimpleEsp32.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <ModbusMaster.h>
#include <esp_task_wdt.h>
#include <HTTPClient.h>
#include <time.h>

// WIFI
char ssid[] = "877890";
char pass[] = "senyumdulu";

// GOOGLE SHEETS URL
String googleScriptURL = "https://script.google.com/macros/s/AKfycbwsA8mbL0gMsri5Mu3ipjCFw_hT5hxR501rrhVBX5a6dJodT-l75HAWFkW88iZtL0QG/exec";

// PIN
#define ONE_WIRE_BUS 4
#define PH_PIN 34

#define RELAY_HEATER 25
#define RELAY_COOLER 26
#define RELAY_VALVE 27

#define RXD2 16
#define TXD2 17

#define LED_STATUS 2

#define PH_OFFSET 0.00

// TEMPERATURE LIMIT
#define TEMP_HEATER_TRIGGER 80
#define TEMP_STEAM_START 90
#define TEMP_MAX 105

#define HEATER_TIME_LIMIT 3600000
#define COOLING_DELAY 600000

#define WDT_TIMEOUT 30

// ================= BUFFER SYSTEM =================
#define BUFFER_SIZE 50

String bufferQueue[BUFFER_SIZE];
int bufferHead = 0;
int bufferTail = 0;
int bufferCount = 0;

// ================= OBJECT =================
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature tempSensor(&oneWire);

HardwareSerial PZEMSerial(2);
ModbusMaster pzem;

BlynkTimer timer;

// SENSOR DATA
float temperature;
float phValue;

float voltage;
float current;
float power;
float energy;

long wifiRSSI;
unsigned long uptime;

// CONTROL VARIABLES
unsigned long systemStartTime;
unsigned long coolingStartTime = 0;

bool heaterActive = false;
bool coolingActive = false;
bool valveActive = false;
bool coolingDelayActive = false;

unsigned long wifiRetryTimer = 0;

// ================= FORMAT 2 DECIMAL =================
String f2(float val)
{
  char buffer[10];
  sprintf(buffer, "%.2f", val);
  return String(buffer);
}

// ================= BUFFER PUSH =================
void bufferPush(String data)
{
  if (bufferCount < BUFFER_SIZE)
  {
    bufferQueue[bufferTail] = data;
    bufferTail = (bufferTail + 1) % BUFFER_SIZE;
    bufferCount++;
  }
}

// ================= BUFFER POP =================
bool bufferPop(String &data)
{
  if (bufferCount == 0)
    return false;

  data = bufferQueue[bufferHead];
  bufferHead = (bufferHead + 1) % BUFFER_SIZE;
  bufferCount--;

  return true;
}

// ================= SENSOR INIT =================
void initSensors()
{
  Serial.println("===== SENSOR INIT =====");

  tempSensor.requestTemperatures();
  float t = tempSensor.getTempCByIndex(0);

  if (t == DEVICE_DISCONNECTED_C)
    Serial.println("DS18B20 ERROR");
  else
    Serial.println("DS18B20 OK");

  int phRaw = analogRead(PH_PIN);

  if (phRaw == 0)
    Serial.println("PH SENSOR ERROR");
  else
    Serial.println("PH SENSOR OK");

  uint8_t result = pzem.readInputRegisters(0x0000, 2);

  if (result == pzem.ku8MBSuccess)
    Serial.println("PZEM017 OK");
  else
    Serial.println("PZEM017 ERROR");

  Serial.println("=======================");
}

// ================= PH SENSOR =================
float readPH()
{
  int buf[10];
  int temp;
  unsigned long avgValue = 0;

  for (int i = 0; i < 10; i++)
  {
    buf[i] = analogRead(PH_PIN);
    delay(10);
  }

  for (int i = 0; i < 9; i++)
  {
    for (int j = i + 1; j < 10; j++)
    {
      if (buf[i] > buf[j])
      {
        temp = buf[i];
        buf[i] = buf[j];
        buf[j] = temp;
      }
    }
  }

  for (int i = 2; i < 8; i++)
    avgValue += buf[i];

  float voltage = avgValue * 3.3 / 4095.0 / 6.0;

  float ph = 3.5 * voltage + PH_OFFSET;

  return ph;
}

// ================= TEMPERATURE =================
float readTemperature()
{
  tempSensor.requestTemperatures();
  float t = tempSensor.getTempCByIndex(0);

  if (t == DEVICE_DISCONNECTED_C || t == -127)
  {
    Serial.println("DS18B20 READ ERROR");
    return -999;
  }

  return t;
}

// ================= PZEM =================
void readPZEM()
{
  uint8_t result = pzem.readInputRegisters(0x0000, 6);

  if (result == pzem.ku8MBSuccess)
  {
    voltage = pzem.getResponseBuffer(0) / 100.0;
    current = pzem.getResponseBuffer(1) / 100.0;
    power = pzem.getResponseBuffer(2) / 10.0;

    uint32_t energyHigh = pzem.getResponseBuffer(3);
    uint32_t energyLow = pzem.getResponseBuffer(4);

    energy = ((energyHigh << 16) | energyLow) / 1000.0;
  }
}

// ================= DISTILLATION CONTROL =================
void distillationControl()
{
  unsigned long now = millis();

  if (temperature == -999)
  {
    Serial.println("SENSOR FAILSAFE SHUTDOWN");

    heaterActive = false;
    coolingActive = false;
    valveActive = false;

    digitalWrite(RELAY_HEATER, LOW);
    digitalWrite(RELAY_COOLER, LOW);
    digitalWrite(RELAY_VALVE, LOW);

    return;
  }

  if (temperature <= TEMP_HEATER_TRIGGER &&
      (now - systemStartTime >= HEATER_TIME_LIMIT))
  {
    heaterActive = true;
  }

  if (temperature >= TEMP_MAX)
  {
    heaterActive = false;
  }

  if (temperature >= TEMP_STEAM_START)
  {
    valveActive = true;
    coolingActive = true;
    coolingDelayActive = false;
  }

  if (temperature < TEMP_STEAM_START && valveActive)
  {
    valveActive = false;

    if (!coolingDelayActive)
    {
      coolingStartTime = now;
      coolingDelayActive = true;
    }
  }

  if (coolingDelayActive)
  {
    if (now - coolingStartTime >= COOLING_DELAY)
    {
      coolingActive = false;
      coolingDelayActive = false;
    }
  }

  digitalWrite(RELAY_HEATER, heaterActive);
  digitalWrite(RELAY_COOLER, coolingActive);
  digitalWrite(RELAY_VALVE, valveActive);
}

// ================= SEND HTTP =================
bool sendHTTP(String url)
{
  if (WiFi.status() != WL_CONNECTED)
    return false;

  HTTPClient http;
  http.begin(url);
  int code = http.GET();
  http.end();

  return (code > 0);
}

// ================= RETRY BUFFER =================
void flushBuffer()
{
  if (bufferCount == 0)
    return;

  Serial.println("Retry sending buffered data");

  while (bufferCount > 0)
  {
    String data;
    if (!bufferPop(data))
      break;

    if (!sendHTTP(data))
    {
      bufferPush(data);
      break;
    }
  }
}

// ================= GOOGLE SHEETS =================
void sendToGoogleSheets()
{
  struct tm timeinfo;

  if (!getLocalTime(&timeinfo))
  {
    Serial.println("Time not available");
    return;
  }

  int hour = timeinfo.tm_hour;
  int minute = timeinfo.tm_min;

  if ((hour > 10 || (hour == 10 && minute >= 30)) && (hour < 15))
  {

    char timeString[25];
    strftime(timeString, sizeof(timeString), "%Y-%m-%d %H:%M:%S", &timeinfo);

    String heaterStatus = heaterActive ? "on" : "off";
    String peltierStatus = coolingActive ? "on" : "off";
    String valveStatus = valveActive ? "on" : "off";

    String url = googleScriptURL;

    url += "?time=" + String(timeString);
    url += "&heater=" + heaterStatus;
    url += "&peltier=" + peltierStatus;
    url += "&valve=" + valveStatus;
    url += "&temp=" + f2(temperature);
    url += "&voltage=" + f2(voltage);
    url += "&current=" + f2(current);
    url += "&power=" + f2(power);
    url += "&energy=" + f2(energy);
    url += "&ph=" + f2(phValue);

    if (!sendHTTP(url))
    {
      Serial.println("Internet lost → buffering data");
      bufferPush(url);
    }
    else
    {
      Serial.println("Google Sheets Updated");
    }

    flushBuffer();
  }
}

// ================= SENSOR SEND =================
void sendSensor()
{
  temperature = readTemperature();
  phValue = readPH();
  readPZEM();

  distillationControl();

  Blynk.virtualWrite(V0, phValue);
  Blynk.virtualWrite(V1, voltage);
  Blynk.virtualWrite(V2, current);
  Blynk.virtualWrite(V3, power);
  Blynk.virtualWrite(V4, energy);
  Blynk.virtualWrite(V5, temperature);

  Blynk.virtualWrite(V6, heaterActive);
  Blynk.virtualWrite(V7, coolingActive);
  Blynk.virtualWrite(V8, valveActive);
}

// ================= DEVICE MONITOR =================
void deviceMonitor()
{
  uptime = millis() / 1000;
  wifiRSSI = WiFi.RSSI();

  Serial.println("===== DEVICE STATUS =====");
  Serial.print("Uptime: ");
  Serial.println(uptime);
  Serial.print("WiFi RSSI: ");
  Serial.println(wifiRSSI);
}

// ================= SETUP =================
void setup()
{
  Serial.begin(115200);

  pinMode(PH_PIN, INPUT);

  pinMode(RELAY_HEATER, OUTPUT);
  pinMode(RELAY_COOLER, OUTPUT);
  pinMode(RELAY_VALVE, OUTPUT);

  pinMode(LED_STATUS, OUTPUT);

  tempSensor.begin();

  PZEMSerial.begin(9600, SERIAL_8N1, RXD2, TXD2);
  pzem.begin(1, PZEMSerial);

  Serial.println("ESP32 DISTILLATION SYSTEM START");

  initSensors();

  WiFi.begin(ssid, pass);

  Blynk.config(BLYNK_AUTH_TOKEN);

  configTime(0, 0, "pool.ntp.org", "time.nist.gov");

  esp_task_wdt_init(WDT_TIMEOUT, true);
  esp_task_wdt_add(NULL);

  systemStartTime = millis();

  timer.setInterval(2000L, sendSensor);
  timer.setInterval(10000L, deviceMonitor);
  timer.setInterval(60000L, sendToGoogleSheets);
}

// ================= LOOP =================
void loop()
{
  esp_task_wdt_reset();

  if (Blynk.connected())
    Blynk.run();

  timer.run();
}