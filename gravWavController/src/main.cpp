#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <Wire.h>
#include <Adafruit_BNO08x.h>
#include <Adafruit_NeoPixel.h>

// --- PIN-DEFINITIONEN (XIAO ESP32-C6 rechte Leiste) ---
#define PIN_SDA 20      // D9 (Blau)
#define PIN_SCL 19      // D8 (Gelb)
#define PIN_LED 18      // D10 (Grün)
#define PIN_BTN 17      // D7 (Weiß - optionaler Reset-Taster gegen GND)

// --- WLAN & OSC KONFIGURATION ---
const char* AP_SSID = "GravitationalWAVs";
const char* AP_PASS = "spacetime123";
const IPAddress OUT_IP(192, 168, 4, 2);
const unsigned int OUT_PORT = 8000;
const unsigned int LOCAL_PORT = 8888;

// --- OBJEKTE & ZUSTAND ---
WiFiUDP Udp;
Adafruit_BNO08x bno08x(-1);
sh2_SensorValue_t sensorValue;
Adafruit_NeoPixel pixel(1, PIN_LED, NEO_RGB + NEO_KHZ800);

float lastX = 0, lastY = 0, lastZ = 0, lastW = 1;
int lastClientCount = -1;
unsigned long lastOscSendMs = 0;
unsigned long lastSensorEventMs = 0;
const float CHANGE_THRESHOLD = 0.005f;

void setLedColor(uint8_t r, uint8_t g, uint8_t b) {
  pixel.setPixelColor(0, pixel.Color(r, g, b));
  pixel.show();
}

void writeOscFloat(uint8_t* buf, int offset, float val) {
  uint32_t raw;
  memcpy(&raw, &val, 4);
  buf[offset]     = (raw >> 24) & 0xFF;
  buf[offset + 1] = (raw >> 16) & 0xFF;
  buf[offset + 2] = (raw >> 8)  & 0xFF;
  buf[offset + 3] = raw & 0xFF;
}


void sendOscQuat(float x, float y, float z, float w) {
  uint8_t packet[36] = {
    '/', 'i', 'm', 'u', '/', 'q', 'u', 'a', 't', 0, 0, 0,
    ',', 'f', 'f', 'f', 'f', 0, 0, 0
  };
  writeOscFloat(packet, 20, x);
  writeOscFloat(packet, 24, y);
  writeOscFloat(packet, 28, z);
  writeOscFloat(packet, 32, w);


  if (Udp.beginPacket(OUT_IP, OUT_PORT)) {
    Udp.write(packet, sizeof(packet));
    Udp.endPacket();
  }
}

void sendOscReset() {
  uint8_t packet[20] = {
    '/', 'i', 'm', 'u', '/', 'r', 'e', 's', 'e', 't', 0, 0,
    ',', 'i', 0, 0,
    0, 0, 0, 1
  };
  if (Udp.beginPacket(OUT_IP, OUT_PORT)) {
    Udp.write(packet, sizeof(packet));
    Udp.endPacket();
  }
}

bool initBNO085() {
  Wire.end();
  delay(20);
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(100000);  // 100 kHz Standard-I2C für maximale Stabilität
  Wire.setTimeOut(100);   // 100 ms Timeout für BNO085 Clock-Stretching

  if (!bno08x.begin_I2C()) {
    return false;
  }
  // 20000 us = 50 Hz (halbierte I2C- und WLAN-Last, flüssig genug für Audio)
  return bno08x.enableReport(SH2_GAME_ROTATION_VECTOR, 20000);
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n--- GRAVITATIONAL WAVs Controller Boot ---");

  pixel.begin();
  pixel.setBrightness(60);
  setLedColor(255, 60, 0); // Signal-Orange: Nicht verbunden

  pinMode(PIN_BTN, INPUT_PULLUP);

  // 1. ZUERST WLAN komplett starten und Sendeleistung begrenzen (verhindert 3.3V-Einbruch)
  WiFi.softAP(AP_SSID, AP_PASS);
  WiFi.setTxPower(WIFI_POWER_11dBm); // reicht für den Raum & senkt Stromspitzen deutlich
  Udp.begin(LOCAL_PORT);
  delay(500); // WLAN-Stack stabilisieren lassen

  // 2. ERST JETZT BNO085 starten
  if (!initBNO085()) {
    Serial.println("[FEHLER] BNO085 nicht gefunden! Verkabelung pruefen.");
    while (1) {
      setLedColor(255, 0, 0);
      delay(250);
      setLedColor(0, 0, 0);
      delay(250);
    }
  }
  lastSensorEventMs = millis();
  Serial.println("[OK] BNO085 IMU verbunden.");
  Serial.print("[OK] WLAN-Hotspot aktiv: ");
  Serial.println(AP_SSID);
  Serial.println("[INFO] Warte auf WLAN-Verbindung (LED = Orange)...\n");
}

void loop() {
  int clients = WiFi.softAPgetStationNum();

  if (clients != lastClientCount) {
    lastClientCount = clients;
    if (clients > 0) {
      setLedColor(0, 180, 255); // Cyan: Verbunden & OSC aktiv
      Serial.printf("[WLAN] Verbunden! (%d Client) -> OSC-Stream aktiv.\n", clients);
    } else {
      setLedColor(255, 60, 0);  // Signal-Orange: Nicht verbunden
      Serial.println("[WLAN] Nicht verbunden -> OSC pausiert.");
    }
  }

  // Optionaler Reset-Taster an D7 (GPIO 17)
  if (digitalRead(PIN_BTN) == LOW) {
    if (clients > 0) sendOscReset();
    Serial.println("[EVENT] Reset-Taster gedrueckt");
    setLedColor(255, 255, 255);
    delay(200);
    setLedColor(clients > 0 ? 0 : 255, clients > 0 ? 180 : 60, clients > 0 ? 255 : 0);
  }

  // Wenn der BNO085 durch einen kurzen Spannungszucker resettet wurde -> Report neu aktivieren
  if (bno08x.wasReset()) {
    Serial.println("[WARNUNG] BNO085 Reset erkannt -> Report neu aktivieren...");
    bno08x.enableReport(SH2_GAME_ROTATION_VECTOR, 20000);
  }

  // Sensordaten abrufen
  if (bno08x.getSensorEvent(&sensorValue)) {
    lastSensorEventMs = millis();

    if (sensorValue.sensorId == SH2_GAME_ROTATION_VECTOR) {
      float qx = sensorValue.un.gameRotationVector.i;
      float qy = sensorValue.un.gameRotationVector.j;
      float qz = sensorValue.un.gameRotationVector.k;
      float qw = sensorValue.un.gameRotationVector.real;

      // Defekte Null-Pakete (Error 264) niemals an Max/MSP senden
      float norm = qw*qw + qx*qx + qy*qy + qz*qz;
      if (norm < 0.9f || norm > 1.1f) {
        return;
      }

      // Maximal alle 20 ms senden (50 Hz) -> verhindert NetworkUdp Error 12
      if (clients > 0 && (millis() - lastOscSendMs >= 20)) {
        lastOscSendMs = millis();
        sendOscQuat(qx, qy, qz, qw); // W zuletzt für spat5.quat.toeuler!
      }

      if (fabs(qx - lastX) > CHANGE_THRESHOLD ||
          fabs(qy - lastY) > CHANGE_THRESHOLD ||
          fabs(qz - lastZ) > CHANGE_THRESHOLD ||
          fabs(qw - lastW) > CHANGE_THRESHOLD) {
        lastX = qx;
        lastY = qy;
        lastZ = qz;
        lastW = qw;

        Serial.printf("Quat -> W: %6.3f  X: %6.3f  Y: %6.3f  Z: %6.3f\n",
                      qw, qx, qy, qz);
      }
    }
  }

  // Watchdog: Falls länger als 500 ms kein gültiges Paket kam (I2C-Hänger) -> Bus selbst heilen
  if (millis() - lastSensorEventMs > 500) {
    Serial.println("[WARNUNG] I2C-Timeout -> BNO085 wird neu gestartet...");
    initBNO085();
    lastSensorEventMs = millis();
  }
}
