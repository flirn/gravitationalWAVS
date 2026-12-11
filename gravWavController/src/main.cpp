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
const float CHANGE_THRESHOLD = 0.005f; // Schwellenwert für serielle Ausgabe bei Bewegung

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

  Udp.beginPacket(OUT_IP, OUT_PORT);
  Udp.write(packet, sizeof(packet));
  Udp.endPacket();
}

void sendOscReset() {
  uint8_t packet[20] = {
    '/', 'i', 'm', 'u', '/', 'r', 'e', 's', 'e', 't', 0, 0,
    ',', 'i', 0, 0,
    0, 0, 0, 1
  };
  Udp.beginPacket(OUT_IP, OUT_PORT);
  Udp.write(packet, sizeof(packet));
  Udp.endPacket();
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\n--- GRAVITATIONAL WAVs Controller Boot ---");

  pixel.begin();
  pixel.setBrightness(60);
  setLedColor(255, 60, 0); // Signal-Orange: Nicht verbunden

  pinMode(PIN_BTN, INPUT_PULLUP);

  Wire.begin(PIN_SDA, PIN_SCL);
  if (!bno08x.begin_I2C()) {
    Serial.println("[FEHLER] BNO085 nicht gefunden! Verkabelung pruefen.");
    while (1) {
      setLedColor(255, 0, 0);
      delay(250);
      setLedColor(0, 0, 0);
      delay(250);
    }
  }
  Serial.println("[OK] BNO085 IMU verbunden.");

  bno08x.enableReport(SH2_GAME_ROTATION_VECTOR, 10000);

  WiFi.softAP(AP_SSID, AP_PASS);
  Udp.begin(LOCAL_PORT);

  Serial.print("[OK] WLAN-Hotspot aktiv: ");
  Serial.println(AP_SSID);
  Serial.println("[INFO] Warte auf WLAN-Verbindung (LED = Orange)...");
  Serial.println("[INFO] Bewege den Sensor, um Werte anzuzeigen:\n");
}

void loop() {
  int clients = WiFi.softAPgetStationNum();

  // Status-LED und Meldung nur wechseln, wenn sich der Verbindungsstatus ändert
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

  // Sensordaten abrufen
  if (bno08x.getSensorEvent(&sensorValue)) {
    if (sensorValue.sensorId == SH2_GAME_ROTATION_VECTOR) {
      float qx = sensorValue.un.gameRotationVector.i;
      float qy = sensorValue.un.gameRotationVector.j;
      float qz = sensorValue.un.gameRotationVector.k;
      float qw = sensorValue.un.gameRotationVector.real;

      if (clients > 0) {
        sendOscQuat(qx, qy, qz, qw);
      }

      // Serielle Ausgabe 
      if (fabs(qx - lastX) > CHANGE_THRESHOLD ||
          fabs(qy - lastY) > CHANGE_THRESHOLD ||
          fabs(qz - lastZ) > CHANGE_THRESHOLD ||
          fabs(qw - lastW) > CHANGE_THRESHOLD) {
        lastX = qx;
        lastY = qy;
        lastZ = qz;
        lastW = qw;

        Serial.printf("Quat -> X: %6.3f  Y: %6.3f  Z: %6.3f  W: %6.3f\n",
                      qx, qy, qz, qw);
      }
    }
  }
}
