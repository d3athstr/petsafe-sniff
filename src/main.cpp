// v5 — PetSafe SmartKey replay
// OOK TX of the captured pattern + HTTP control endpoints for HA.

#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include "wifi_secrets.h"

#define CC_CS    5
#define CC_SCK   18
#define CC_MISO  19
#define CC_MOSI  23
#define CC_GDO0  4
#define CC_GDO2  16

static SPIClass cc_spi(VSPI);
static inline void cs_low() {
  digitalWrite(CC_CS, LOW);
  uint32_t t0 = micros();
  while (digitalRead(CC_MISO) && (micros() - t0 < 5000)) {}
}
static inline void cs_high() { digitalWrite(CC_CS, HIGH); }
static void writeReg(uint8_t a, uint8_t v) { cs_low(); cc_spi.transfer(a); cc_spi.transfer(v); cs_high(); }
static uint8_t readStatus(uint8_t a) { cs_low(); cc_spi.transfer(a | 0xC0); uint8_t v = cc_spi.transfer(0); cs_high(); return v; }
static void strobe(uint8_t c) { cs_low(); cc_spi.transfer(c); cs_high(); }

// Write PA_TABLE (a burst write to register 0x3E = PATABLE, 8 bytes max)
static void writePATable(const uint8_t* tbl, size_t n) {
  cs_low();
  cc_spi.transfer(0x3E | 0x40);  // burst write to PATABLE
  for (size_t i = 0; i < n; i++) cc_spi.transfer(tbl[i]);
  cs_high();
}

static const struct { uint8_t a; uint8_t v; } CC_CFG[] = {
  {0x00, 0x0E}, {0x02, 0x0D}, {0x03, 0x47}, {0x06, 0xFF}, {0x07, 0x00},
  {0x08, 0x30},  // PKTCTRL0 async serial mode (same for TX/RX in this firmware)
  {0x0B, 0x06}, {0x0C, 0x00},
  {0x0D, 0x10}, {0x0E, 0xB0}, {0x0F, 0x79},  // 433.85 MHz
  {0x10, 0x58}, {0x11, 0x83}, {0x12, 0x30}, {0x13, 0x22}, {0x14, 0xF8},
  {0x15, 0x15}, {0x17, 0x30}, {0x18, 0x18}, {0x19, 0x16}, {0x1A, 0x6C},
  {0x1B, 0x03}, {0x1C, 0x00}, {0x1D, 0x92},
  {0x21, 0x56}, {0x22, 0x11},  // FREND0 PA_POWER=1 → OOK uses PATABLE[0]=off, PATABLE[1]=on
  {0x23, 0xE9}, {0x24, 0x2A}, {0x25, 0x00}, {0x26, 0x1F},
  {0x2C, 0x81}, {0x2D, 0x35}, {0x2E, 0x09},
};

// PA_TABLE for OOK at 433 MHz
// [0] = 0x00 (carrier OFF)
// [1] = 0xC0 (+10 dBm, high power) — matches or beats the captured key's output
static uint8_t PA_TABLE[2] = { 0x00, 0xC0 };

// Captured SmartKey pattern: alternating HIGH / LOW durations, starts HIGH
// Derived from 14/14 consistent bursts on 2026-04-17
// W = ~2980 us (wakeup pulse), S = ~1030 us (short), L = ~2040 us (long)
static const uint16_t KEY_PATTERN_US[] = {
  2980,  // HIGH (W)
  1080,  // LOW  (S)
   985,  // HIGH (S)
  2095,  // LOW  (L)
  2040,  // HIGH (L)
  1075,  // LOW  (S)
  1000,  // HIGH (S)
  2080,  // LOW  (L)
  1025,  // HIGH (S)
  1035,  // LOW  (S)
  1025,  // HIGH (S)
  1035,  // LOW  (S)
  2045,  // HIGH (L)
  // end-of-packet: leave LOW, gap between repeats
};
static const size_t KEY_PATTERN_N = sizeof(KEY_PATTERN_US) / sizeof(KEY_PATTERN_US[0]);
static const uint32_t REPEAT_GAP_US = 20000;   // inter-packet gap (matches captured ~20ms)
static const uint32_t KEY_REPEAT_PERIOD_MS = 1500;  // match observed SmartKey repeat rate

// --- Transmit state machine ---
volatile bool tx_active = false;
uint32_t tx_last_send_ms = 0;

static void cc_rx_mode() {
  strobe(0x36);  // SIDLE
  delay(1);
  pinMode(CC_GDO0, INPUT);
  writeReg(0x02, 0x0D);   // IOCFG0 = async serial data OUT (RX)
  strobe(0x34);           // SRX
  delay(2);
}

static void cc_tx_mode() {
  strobe(0x36);  // SIDLE
  delay(1);
  pinMode(CC_GDO0, OUTPUT);
  digitalWrite(CC_GDO0, LOW);
  writeReg(0x02, 0x2E);   // IOCFG0 tri-state (async TX pulls data from pin)
  strobe(0x35);           // STX
  delay(2);
}

// Transmit one full key packet: [pattern] + gap
static void tx_one_packet() {
  cc_tx_mode();
  bool high = true;  // first symbol is HIGH
  for (size_t i = 0; i < KEY_PATTERN_N; i++) {
    digitalWrite(CC_GDO0, high ? HIGH : LOW);
    delayMicroseconds(KEY_PATTERN_US[i]);
    high = !high;
  }
  digitalWrite(CC_GDO0, LOW);  // end low (no carrier)
  cc_rx_mode();
}

// --- HTTP / WiFi / OTA ---
WebServer http(80);
bool services_up = false;

static void start_services_once() {
  if (services_up || WiFi.status() != WL_CONNECTED) return;
  MDNS.begin("petsafe-sniff");
  MDNS.addService("petsafe-sniff", "tcp", 80);
  MDNS.addService("arduino", "tcp", 3232);

  http.on("/status", HTTP_GET, [](){
    String body = "{";
    body += "\"tx_active\":"; body += (tx_active ? "true" : "false");
    body += ",\"last_send_ms_ago\":"; body += (tx_active && tx_last_send_ms ? (unsigned)(millis() - tx_last_send_ms) : 0);
    body += ",\"rssi_wifi\":"; body += WiFi.RSSI();
    body += ",\"uptime_s\":"; body += millis()/1000;
    body += "}";
    http.send(200, "application/json", body);
  });
  http.on("/key/on", HTTP_POST, [](){
    tx_active = true;
    tx_last_send_ms = 0;  // force immediate first TX in loop()
    http.send(200, "application/json", "{\"ok\":true,\"tx_active\":true}");
  });
  http.on("/key/off", HTTP_POST, [](){
    tx_active = false;
    http.send(200, "application/json", "{\"ok\":true,\"tx_active\":false}");
  });
  http.on("/key/once", HTTP_POST, [](){
    // Send enough repeated bursts to reliably latch the door. Test 2026-04-17 showed
    // a single 4-packet burst (~340 ms) is insufficient; door latches after 3-4 cycles
    // with 1.5 s spacing (how the real SmartKey repeats while powered). Emulate that here.
    int cycles = 3;
    if (http.hasArg("cycles")) cycles = http.arg("cycles").toInt();
    if (cycles < 1) cycles = 1;
    if (cycles > 20) cycles = 20;
    for (int c = 0; c < cycles; c++) {
      for (int r = 0; r < 4; r++) {
        tx_one_packet();
        if (r < 3) delayMicroseconds(REPEAT_GAP_US);
      }
      if (c < cycles - 1) delay(1500);
    }
    char body[64];
    snprintf(body, sizeof(body), "{\"ok\":true,\"cycles\":%d,\"packets\":%d}",
             cycles, cycles * 4);
    http.send(200, "application/json", body);
  });
  http.on("/", HTTP_GET, [](){
    http.send(200, "text/plain",
      "petsafe-sniff v5\n"
      "POST /key/on       - start continuous TX replay\n"
      "POST /key/off      - stop TX\n"
      "POST /key/once     - transmit one key packet\n"
      "GET  /status       - JSON state\n"
      "POST /update?url=X - pull firmware from URL and self-flash\n");
  });
  http.on("/update", HTTP_POST, [](){
    if (!http.hasArg("url")) { http.send(400, "text/plain", "missing ?url=\n"); return; }
    String url = http.arg("url");
    http.send(200, "text/plain", "fetching " + url + "\n");
    delay(200);  // let response flush
    WiFiClient client;
    httpUpdate.rebootOnUpdate(true);
    t_httpUpdate_return r = httpUpdate.update(client, url);
    Serial.printf("update result: %d err=%s\n", r, httpUpdate.getLastErrorString().c_str());
  });
  http.begin();

  ArduinoOTA.setHostname("petsafe-sniff");
  ArduinoOTA.begin();

  services_up = true;
  Serial.printf("svc up IP=%s\n", WiFi.localIP().toString().c_str());
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== PetSafe replay v5 ===");

  pinMode(CC_CS, OUTPUT); digitalWrite(CC_CS, HIGH);
  pinMode(CC_GDO0, INPUT);
  pinMode(CC_GDO2, INPUT);
  cc_spi.begin(CC_SCK, CC_MISO, CC_MOSI, CC_CS);
  cc_spi.setFrequency(1000000);
  delay(50);
  strobe(0x30); delay(10);
  Serial.printf("CC1101 PART=0x%02X VER=0x%02X\n", readStatus(0x30), readStatus(0x31));
  for (size_t i = 0; i < sizeof(CC_CFG)/sizeof(CC_CFG[0]); i++) writeReg(CC_CFG[i].a, CC_CFG[i].v);
  writePATable(PA_TABLE, sizeof(PA_TABLE));
  delay(5);
  strobe(0x33); delay(10);
  cc_rx_mode();

  WiFi.mode(WIFI_STA);
  WiFi.setHostname("petsafe-sniff");
  WiFi.begin(WIFI_SSID, WIFI_PSK);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(200);
}

void loop() {
  start_services_once();
  if (services_up) {
    http.handleClient();
    ArduinoOTA.handle();
  }

  // Continuous-replay state machine
  if (tx_active && (millis() - tx_last_send_ms >= KEY_REPEAT_PERIOD_MS || tx_last_send_ms == 0)) {
    tx_last_send_ms = millis();
    // Send 4 packets back-to-back (matches captured SmartKey behavior)
    for (int r = 0; r < 4; r++) {
      tx_one_packet();
      if (r < 3) delayMicroseconds(REPEAT_GAP_US);
    }
  }

  if (WiFi.status() != WL_CONNECTED) {
    static uint32_t last_rc = 0;
    if (millis() - last_rc > 5000) { last_rc = millis(); WiFi.reconnect(); }
  }
}
