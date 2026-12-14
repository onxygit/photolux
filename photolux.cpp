#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <WiFiUdp.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <Adafruit_NeoPixel.h>
#include <vector>
#include <algorithm>

// ==========================================
// Photolux 2.6 — Hardware & Pin Assignments (Feather V2)
// ==========================================
const char* AP_PREFIX = "Photolux_";
const char* AP_PASS   = "";

// 7-LED RGB NeoPixel Ring/Jewel on A1 (GPIO 25)
// Pixel 0 = Center, Pixels 1-6 = Outer Ring
#define NEOPIXEL_PIN 25
#define NUM_PIXELS   7
Adafruit_NeoPixel strip(NUM_PIXELS, NEOPIXEL_PIN, NEO_GRB + NEO_KHZ800);

// Clockwise pixel indices for the outer ring of the Jewel 7
const uint8_t RING_ORDER[6] = {1, 2, 3, 4, 5, 6};

// 5 Discrete LEDs (Active-LOW: wired 3.3V -> 330 ohm -> LED -> GPIO)
const int LED_1_PIN      = 13; // Button 1 LED (Note: inversely drives onboard red LED)
const int LED_2_PIN      = 27; // Button 2 LED
const int LED_3_PIN      = 33; // Button 3 LED
const int LED_4_PIN      = 15; // Button 4 LED
const int LED_BOTTOM_PIN =  4; // Bottom LED (A5 / GPIO 4) — controlled by Jumper J1

const int BTN_LEDS[4] = {LED_1_PIN, LED_2_PIN, LED_3_PIN, LED_4_PIN};

// Jumper J1 on A2 (GPIO 34)
// Input-only pin: reads HIGH via external pull-up when open, LOW when shorted to GND
const int JUMPER_J1_PIN = 34; // A2
bool lastJ1Shorted = false;

// Button pin assignments (Active-HIGH: 3.3V -> Button -> GPIO, using INPUT_PULLDOWN)
const int monitorPins[] = {
  32, // Index 0: BTN_1 (32)
  14, // Index 1: BTN_2 (14)
  20, // Index 2: BTN_3 (SCL / 20)
  22, // Index 3: BTN_4 (SDA / 22)
   8, // Index 4: BTN_DIM_UP (TX / 8)
   7, // Index 5: BTN_DIM_DOWN (RX / 7)
   5, // Index 6: BTN_ON (SCK / 5)
  19, // Index 7: BTN_SLEEP (M0 / 19)
  21  // Index 8: BTN_OFF (M1 / 21)
};
const int numPins = sizeof(monitorPins) / sizeof(monitorPins[0]);
int lastStates[numPins];

enum ButtonAction {
  BTN_1 = 0,        // Pin 32
  BTN_2 = 1,        // Pin 14
  BTN_3 = 2,        // Pin 20 / SCL
  BTN_4 = 3,        // Pin 22 / SDA
  BTN_DIM_UP = 4,   // Pin 8 / TX
  BTN_DIM_DOWN = 5, // Pin 7 / RX
  BTN_ON = 6,       // Pin 5 / SCK
  BTN_SLEEP = 7,    // Pin 19 / M0 (Sleep / Night Light)
  BTN_OFF = 8       // Pin 21 / M1
};

const unsigned long STARTUP_SPINNER_MS = 1500;
const int WIZ_DIM_STEP = 15;
int currentWizDimming = 50;

// ==========================================
// NeoPixel & Discrete LED Animation States
// ==========================================
uint8_t lastKnownR = 255;
uint8_t lastKnownG = 255;
uint8_t lastKnownB = 255;
bool lastKnownOn = false;

bool chaserActive = false;
int chaserStep = 0;
unsigned long lastChaserStepTime = 0;
const unsigned long CHASER_STEP_MS = 65;

uint8_t animTargetR = 0, animTargetG = 0, animTargetB = 0;
uint8_t animNormalScale = 100;
bool centerLockedBright = false;

// Connected idle whitish-green ring <-> center pulse (80% dimmer, 3x slower: 2.4s cycle)
bool connectedIdlePulse = false;

// Captive portal SoftAP client-connected state
volatile bool apClientConnected = false;

// 2-second sequential LED 1->2->3->4 chase + outer ring rainbow rotation on Save / Host Rename
bool saveAnimActive = false;
unsigned long saveAnimStartMs = 0;
unsigned long saveAnimUntilMs = 0;
uint16_t saveRainbowHue = 0;

struct ExpectedState {
  int powerState; // -1 = any, 0 = false, 1 = true
  int r;          // -1 = any, 0-255
  int g;
  int b;
  int w;          // -1 = any, 0-255
  int dimming;    // -1 = any, 10-100
};

// ==========================================
// Web Server, Wi-Fi & 4-Preset Button Storage
// ==========================================
const byte DNS_PORT = 53;
const uint16_t WIZ_PORT = 38899;
IPAddress apIP(192, 168, 4, 1);

WebServer server(80);
DNSServer dnsServer;
WiFiUDP udp;
Preferences preferences;

String savedSSID = "";
String savedPass = "";
String savedHost = "";
String uniqueMdnsHost = "";
bool inConfigMode = false;
uint16_t swirlHue = 0;

struct DiscoveredDevice {
  String ip;
  String name;
  String mac;
  String state;
  String source;
};

struct ColorSlot {
  uint8_t r;
  uint8_t g;
  uint8_t b;
  uint8_t w;
  uint8_t dimming;
};

struct MultiColorButtonConfig {
  String label;
  ColorSlot slots[4];
};

std::vector<DiscoveredDevice> savedDevices;
std::vector<DiscoveredDevice> activeDevices;

// Canonical button1..button4 defaults
MultiColorButtonConfig buttonConfigs[4] = {
  // button1
  {"Button 1", {{254, 0, 77, 43, 70}, {254, 0, 166, 58, 30}, {254, 224, 193, 0, 77}, {254, 11, 0, 0, 38}}},
  // button2
  {"Button 2", {{0, 237, 254, 1, 60}, {0, 254, 140, 41, 66}, {0, 255, 95, 0, 100}, {0, 254, 140, 41, 65}}},
  // button3
  {"Button 3", {{0, 173, 254, 0, 58}, {0, 170, 255, 0, 100}, {0, 60, 254, 0, 32}, {0, 254, 121, 0, 19}}},
  // button4
  {"Button 4", {{243, 0, 254, 189, 77}, {0, 254, 214, 111, 61}, {0, 200, 254, 79, 92}, {193, 254, 0, 206, 54}}}
};

int activeSlotIndex[4] = {0, 0, 0, 0};
int lastColorBtn = -1;

// Helper for Active-LOW discrete LEDs (3.3V -> 330 ohm -> LED -> GPIO)
void setLed(int pin, bool on) {
  digitalWrite(pin, on ? LOW : HIGH);
}

void triggerSaveSequenceAnimation() {
  saveAnimActive = true;
  saveAnimStartMs = millis();
  saveAnimUntilMs = saveAnimStartMs + 2000UL;
}

String normalizeMac(String m) {
  m.replace(":", "");
  m.replace("-", "");
  m.trim();
  m.toLowerCase();
  return m;
}

// ==========================================
// Device ID & Persistent mDNS Hostname Helpers
// ==========================================
String getUniqueSSID() {
  uint64_t mac = ESP.getEfuseMac();
  uint8_t lastByte = (uint8_t)(mac >> 40);
  char suffix[3];
  snprintf(suffix, sizeof(suffix), "%02X", lastByte);
  return String(AP_PREFIX) + String(suffix);
}

String getUniqueMdnsHost() {
  String h = getUniqueSSID();
  h.replace("_", "-");
  h.toLowerCase();
  return h;
}

String sanitizeHostname(String h) {
  h.trim();
  h.toLowerCase();
  if (h.endsWith(".local")) {
    h = h.substring(0, h.length() - 6);
  }
  String clean = "";
  for (size_t i = 0; i < h.length(); i++) {
    char c = h[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
      clean += c;
    } else if (c == ' ' || c == '_') {
      clean += '-';
    }
  }
  while (clean.startsWith("-")) clean.remove(0, 1);
  while (clean.endsWith("-")) clean.remove(clean.length() - 1);
  if (clean.length() > 32) clean = clean.substring(0, 32);
  return clean;
}

String getActiveMdnsHost() {
  if (savedHost.length() > 0) return savedHost;
  preferences.begin("device-cfg", true);
  savedHost = preferences.getString("host", "");
  preferences.end();
  if (savedHost.length() == 0) {
    savedHost = getUniqueMdnsHost();
  }
  return savedHost;
}

// ==========================================
// Photolux Persistent Memory Helpers
// ==========================================
void saveDevicesToNVS(const std::vector<DiscoveredDevice>& devices) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& d : devices) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ip"] = d.ip;
    obj["name"] = d.name;
    obj["mac"] = d.mac;
    obj["source"] = d.source;
  }
  String serialized;
  serializeJson(doc, serialized);

  preferences.begin("wiz-devices", false);
  preferences.putString("list", serialized);
  preferences.end();

  savedDevices = devices;
}

void loadDevicesFromNVS() {
  savedDevices.clear();
  preferences.begin("wiz-devices", true);
  String serialized = preferences.getString("list", "");
  preferences.end();

  if (serialized.length() == 0) return;

  JsonDocument doc;
  if (deserializeJson(doc, serialized) || !doc.is<JsonArray>()) return;

  for (JsonObject obj : doc.as<JsonArray>()) {
    DiscoveredDevice d;
    d.ip = obj["ip"] | "";
    d.name = obj["name"] | "WiZ Device";
    d.mac = obj["mac"] | "";
    d.state = d.ip.length() > 0 ? "SAVED" : "OFFLINE";
    d.source = obj["source"] | "Photolux Memory";
    if (d.ip.length() > 0 || d.mac.length() > 0) savedDevices.push_back(d);
  }
}

void saveActiveDevicesToNVS(const std::vector<DiscoveredDevice>& devices) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& d : devices) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ip"] = d.ip;
    obj["name"] = d.name;
    obj["mac"] = d.mac;
    obj["state"] = d.state;
    obj["source"] = d.source;
  }
  String serialized;
  serializeJson(doc, serialized);

  preferences.begin("wiz-active", false);
  preferences.putString("list", serialized);
  preferences.end();

  activeDevices = devices;
}

void loadActiveDevicesFromNVS() {
  activeDevices.clear();
  preferences.begin("wiz-active", true);
  String serialized = preferences.getString("list", "");
  preferences.end();

  if (serialized.length() == 0) return;

  JsonDocument doc;
  if (deserializeJson(doc, serialized) || !doc.is<JsonArray>()) return;

  for (JsonObject obj : doc.as<JsonArray>()) {
    DiscoveredDevice d;
    d.ip = obj["ip"] | "";
    d.name = obj["name"] | "WiZ Device";
    d.mac = obj["mac"] | "";
    d.state = obj["state"] | "OFFLINE";
    d.source = obj["source"] | "Directory";
    if (d.ip.length() > 0) activeDevices.push_back(d);
  }
}

void saveCtrlConfigToNVS() {
  JsonDocument doc;
  for (int i = 0; i < 4; i++) {
    String key = "button" + String(i + 1);
    JsonObject obj = doc[key].to<JsonObject>();
    obj["label"] = buttonConfigs[i].label;
    JsonArray slotsArr = obj["slots"].to<JsonArray>();
    for (int s = 0; s < 4; s++) {
      JsonObject sObj = slotsArr.add<JsonObject>();
      sObj["r"] = buttonConfigs[i].slots[s].r;
      sObj["g"] = buttonConfigs[i].slots[s].g;
      sObj["b"] = buttonConfigs[i].slots[s].b;
      sObj["w"] = buttonConfigs[i].slots[s].w;
      sObj["dimming"] = buttonConfigs[i].slots[s].dimming;
    }
  }
  String serialized;
  serializeJson(doc, serialized);

  preferences.begin("wiz-ctrl", false);
  preferences.putString("btns_v3", serialized);
  preferences.end();
}

void loadCtrlConfigFromNVS() {
  preferences.begin("wiz-ctrl", true);
  String serialized = preferences.getString("btns_v3", "");
  preferences.end();

  if (serialized.length() == 0) return;

  JsonDocument doc;
  if (deserializeJson(doc, serialized) || !doc.is<JsonObject>()) return;

  for (int i = 0; i < 4; i++) {
    String key = "button" + String(i + 1);
    if (!doc[key].is<JsonObject>()) continue;
    JsonObject obj = doc[key];
    buttonConfigs[i].label = obj["label"] | buttonConfigs[i].label;
    if (obj["slots"].is<JsonArray>()) {
      JsonArray sArr = obj["slots"].as<JsonArray>();
      for (int s = 0; s < 4 && s < (int)sArr.size(); s++) {
        JsonObject sObj = sArr[s];
        buttonConfigs[i].slots[s].r       = sObj["r"] | 0;
        buttonConfigs[i].slots[s].g       = sObj["g"] | 0;
        buttonConfigs[i].slots[s].b       = sObj["b"] | 0;
        buttonConfigs[i].slots[s].w       = sObj["w"] | 0;
        buttonConfigs[i].slots[s].dimming = constrain((int)(sObj["dimming"] | 100), 10, 100);
      }
    }
  }
}

void clearDevicesFromNVS() {
  preferences.begin("wiz-devices", false);
  preferences.clear();
  preferences.end();
  savedDevices.clear();
}

void clearActiveDevicesFromNVS() {
  preferences.begin("wiz-active", false);
  preferences.clear();
  preferences.end();
  activeDevices.clear();
}

// ==========================================
// Reliable WiZ UDP Helpers
// ==========================================
bool queryWizPilot(IPAddress targetIP, JsonDocument& outDoc) {
  while (udp.parsePacket() > 0) { udp.flush(); }
  const char* pilotProbe = "{\"method\":\"getPilot\",\"params\":{}}";

  for (int attempt = 0; attempt < 4; attempt++) {
    udp.beginPacket(targetIP, WIZ_PORT);
    udp.print(pilotProbe);
    udp.endPacket();

    unsigned long startWait = millis();
    while (millis() - startWait < 200) {
      int packetSize = udp.parsePacket();
      if (packetSize > 0) {
        IPAddress rIP = udp.remoteIP();
        char buf[512];
        int len = udp.read(buf, sizeof(buf) - 1);
        if (len > 0 && rIP == targetIP) {
          buf[len] = '\0';
          outDoc.clear();
          if (!deserializeJson(outDoc, buf) && outDoc["result"].is<JsonObject>()) {
            return true;
          }
        }
      }
      delay(4);
    }
  }
  return false;
}

bool sendWizVerified(IPAddress targetIP, const String& setPayload, bool verifyValues = false,
                     int expR = -1, int expG = -1, int expB = -1, int expW = -1) {
  const unsigned long backoffMs[4] = {120, 240, 480, 900};

  for (int attempt = 0; attempt < 4; attempt++) {
    while (udp.parsePacket() > 0) { udp.flush(); }

    udp.beginPacket(targetIP, WIZ_PORT);
    udp.print(setPayload);
    udp.endPacket();

    unsigned long waitWindow = backoffMs[attempt];
    unsigned long startWait = millis();
    while (millis() - startWait < waitWindow) {
      int packetSize = udp.parsePacket();
      if (packetSize > 0) {
        IPAddress rIP = udp.remoteIP();
        char buf[512];
        int len = udp.read(buf, sizeof(buf) - 1);
        if (len > 0 && rIP == targetIP) {
          buf[len] = '\0';
          JsonDocument doc;
          if (!deserializeJson(doc, buf) && doc["result"].is<JsonObject>()) {
            if (doc["result"]["success"] | false) {
              if (!verifyValues) return true;
              JsonDocument pDoc;
              if (queryWizPilot(targetIP, pDoc)) {
                JsonObject res = pDoc["result"];
                bool stateOk = res["state"] | false;
                bool rOk = (expR < 0) || ((int)(res["r"] | 0) == expR);
                bool gOk = (expG < 0) || ((int)(res["g"] | 0) == expG);
                bool bOk = (expB < 0) || ((int)(res["b"] | 0) == expB);
                bool wOk = (expW < 0) || ((int)(res["w"] | 0) == expW);
                if (stateOk && rOk && gOk && bOk && wOk) return true;
              }
            }
          }
        }
      }
      delay(4);
    }
  }
  return false;
}

void broadcastToActiveDevices(const String& payload) {
  if (WiFi.status() != WL_CONNECTED || activeDevices.empty()) return;

  for (const auto& d : activeDevices) {
    IPAddress targetIP;
    if (d.ip.length() == 0 || !targetIP.fromString(d.ip)) continue;
    sendWizVerified(targetIP, payload, false);
  }
}

// ==========================================
// NeoPixel Animations (RGB Jewel 7)
// ==========================================
void runStartupSpinner(unsigned long durationMs) {
  unsigned long startTime = millis();
  unsigned long lastFrame = 0;

  while (millis() - startTime < durationMs) {
    unsigned long now = millis();
    unsigned long elapsed = now - startTime;

    if (now - lastFrame >= 15) {
      lastFrame = now;
      float progress = (float)elapsed / (float)durationMs;

      uint8_t bri;
      if (progress < 0.75f) {
        bri = (uint8_t)(15 + (progress / 0.75f) * 145);
      } else {
        bri = (uint8_t)(160 - ((progress - 0.75f) / 0.25f) * 120);
      }
      strip.setBrightness(bri);

      for (int i = 0; i < 6; i++) {
        uint16_t pixelHue = swirlHue + (i * 65536L / 6);
        strip.setPixelColor(RING_ORDER[i], strip.gamma32(strip.ColorHSV(pixelHue, 255, 255)));
      }

      if (progress > 0.65f && progress < 0.88f) {
        strip.setPixelColor(0, strip.Color(255, 240, 210));
      } else {
        uint16_t centerHue = 65535 - swirlHue;
        strip.setPixelColor(0, strip.gamma32(strip.ColorHSV(centerHue, 220, 255)));
      }

      strip.show();
      swirlHue += 2800;
    }
    delay(2);
  }
}

void stepConnectingSwirl() {
  strip.setBrightness(40);
  for (int i = 0; i < NUM_PIXELS; i++) {
    int pixelHue = swirlHue + (i * 65536L / NUM_PIXELS);
    strip.setPixelColor(i, strip.gamma32(strip.ColorHSV(pixelHue)));
  }
  strip.show();
  swirlHue += 2048;
}

void updatePortalVisuals() {
  static unsigned long lastFrame = 0;
  static float phase = 0.0;
  if (millis() - lastFrame < 20) return;
  lastFrame = millis();

  strip.setBrightness(255);
  if (apClientConnected) {
    strip.fill(strip.Color(255, 90, 0));
    strip.show();
  } else {
    float breath = (sin(phase) + 1.0) * 0.5;
    uint8_t dimBlue = (uint8_t)(breath * 55.0);
    strip.fill(strip.Color(0, 0, dimBlue));
    strip.show();

    phase += 0.05;
    if (phase >= TWO_PI) phase -= TWO_PI;
  }
}

void updateConnectedIdlePulse() {
  if (!connectedIdlePulse || chaserActive || saveAnimActive) return;

  static unsigned long lastFrame = 0;
  if (millis() - lastFrame < 16) return;
  lastFrame = millis();

  float phase = ((millis() % 2400UL) / 2400.0f) * TWO_PI;
  float outerWeight = (cos(phase) + 1.0f) * 0.5f;
  float innerWeight = 1.0f - outerWeight;

  strip.setBrightness(255);

  uint8_t oR = (uint8_t)(17.0f * outerWeight);
  uint8_t oG = (uint8_t)(33.0f * outerWeight);
  uint8_t oB = (uint8_t)(21.0f * outerWeight);

  uint8_t iR = (uint8_t)(22.0f * innerWeight);
  uint8_t iG = (uint8_t)(42.0f * innerWeight);
  uint8_t iB = (uint8_t)(27.0f * innerWeight);

  strip.setPixelColor(0, strip.Color(iR, iG, iB));
  for (int i = 0; i < 6; i++) {
    strip.setPixelColor(RING_ORDER[i], strip.Color(oR, oG, oB));
  }
  strip.show();
}

void updateRadarScanAnimation() {
  static unsigned long lastStep = 0;
  static uint8_t beamIdx = 0;
  unsigned long now = millis();
  if (now - lastStep < 55) return;
  lastStep = now;

  strip.setBrightness(255);
  uint8_t centerG = (beamIdx % 2 == 0) ? 95 : 45;
  strip.setPixelColor(0, strip.Color(0, centerG, 25));

  for (int i = 0; i < 6; i++) {
    int dist = (beamIdx - i + 6) % 6;
    if (dist == 0) {
      strip.setPixelColor(RING_ORDER[i], strip.Color(40, 255, 90));
    } else if (dist == 1) {
      strip.setPixelColor(RING_ORDER[i], strip.Color(0, 95, 25));
    } else if (dist == 2) {
      strip.setPixelColor(RING_ORDER[i], strip.Color(0, 30, 8));
    } else {
      strip.setPixelColor(RING_ORDER[i], strip.Color(0, 6, 2));
    }
  }
  strip.show();
  beamIdx = (beamIdx + 1) % 6;
}

void restoreJewelState() {
  if (connectedIdlePulse) {
    updateConnectedIdlePulse();
  } else if (lastKnownOn) {
    uint8_t normalScale = map(currentWizDimming, 10, 100, 15, 140);
    strip.setBrightness(255);
    uint8_t sr = (uint16_t(lastKnownR) * normalScale) / 255;
    uint8_t sg = (uint16_t(lastKnownG) * normalScale) / 255;
    uint8_t sb = (uint16_t(lastKnownB) * normalScale) / 255;
    for (int i = 0; i < 6; i++) {
      strip.setPixelColor(RING_ORDER[i], strip.Color(sr, sg, sb));
    }
    strip.setPixelColor(0, centerLockedBright ? strip.Color(lastKnownR, lastKnownG, lastKnownB) : strip.Color(sr, sg, sb));
    strip.show();
  } else {
    strip.clear();
    strip.show();
  }
}

void updateSaveRainbowAnimation() {
  if (!saveAnimActive) return;

  unsigned long now = millis();
  if ((long)(now - saveAnimUntilMs) >= 0) {
    saveAnimActive = false;
    restoreJewelState();
    return;
  }

  static unsigned long lastFrame = 0;
  if (now - lastFrame < 16) return;
  lastFrame = now;

  strip.setBrightness(180);
  strip.setPixelColor(0, 0);
  for (int i = 0; i < 6; i++) {
    uint16_t pixelHue = saveRainbowHue + (i * 65536L / 6);
    strip.setPixelColor(RING_ORDER[i], strip.gamma32(strip.ColorHSV(pixelHue, 255, 255)));
  }
  strip.show();
  saveRainbowHue += 3200;
}

uint32_t makeScaledColor(uint8_t r, uint8_t g, uint8_t b, uint8_t scale) {
  uint8_t sr = (uint16_t(r) * scale) / 255;
  uint8_t sg = (uint16_t(g) * scale) / 255;
  uint8_t sb = (uint16_t(b) * scale) / 255;
  return strip.Color(sr, sg, sb);
}

void startChaserTransition(uint8_t r, uint8_t g, uint8_t b, uint8_t normalScale) {
  connectedIdlePulse = false;
  saveAnimActive = false;
  strip.setBrightness(255);
  animTargetR = r;
  animTargetG = g;
  animTargetB = b;
  animNormalScale = normalScale;

  strip.setPixelColor(0, 0);
  strip.show();

  chaserActive = true;
  chaserStep = 0;
  lastChaserStepTime = 0;
}

void updateChaserAnimation() {
  if (!chaserActive) return;

  unsigned long now = millis();
  if (now - lastChaserStepTime < CHASER_STEP_MS) return;
  lastChaserStepTime = now;

  uint32_t brightColor = strip.Color(animTargetR, animTargetG, animTargetB);
  uint32_t normalColor = makeScaledColor(animTargetR, animTargetG, animTargetB, animNormalScale);

  if (chaserStep < 6) {
    for (int i = 0; i < 6; i++) {
      uint8_t pix = RING_ORDER[i];
      if (i == chaserStep) {
        strip.setPixelColor(pix, brightColor);
      } else if (i < chaserStep) {
        strip.setPixelColor(pix, normalColor);
      }
    }
    strip.show();
  }
  else if (chaserStep == 6) {
    for (int i = 0; i < 6; i++) {
      strip.setPixelColor(RING_ORDER[i], normalColor);
    }
    strip.show();
  }
  else {
    for (int i = 0; i < 6; i++) {
      strip.setPixelColor(RING_ORDER[i], normalColor);
    }
    strip.setPixelColor(0, brightColor);
    strip.show();

    centerLockedBright = true;
    chaserActive = false;
  }

  chaserStep++;
}

void applySteadyStateJewel(uint8_t r, uint8_t g, uint8_t b, uint8_t normalScale) {
  connectedIdlePulse = false;
  strip.setBrightness(255);
  uint32_t normalColor = makeScaledColor(r, g, b, normalScale);
  uint32_t centerColor = centerLockedBright
                         ? strip.Color(r, g, b)
                         : normalColor;

  for (int i = 0; i < 6; i++) {
    strip.setPixelColor(RING_ORDER[i], normalColor);
  }
  strip.setPixelColor(0, centerColor);
  strip.show();
}

bool matchesExpectedPilot(JsonObject res, const ExpectedState& expected) {
  bool bulbOn = res["state"] | false;
  if (expected.powerState != -1 && (bulbOn ? 1 : 0) != expected.powerState) {
    return false;
  }
  if (expected.powerState == 0) {
    return true;
  }
  if (expected.r != -1 && (int)(res["r"] | 0) != expected.r) return false;
  if (expected.g != -1 && (int)(res["g"] | 0) != expected.g) return false;
  if (expected.b != -1 && (int)(res["b"] | 0) != expected.b) return false;
  if (expected.w != -1 && (int)(res["w"] | 0) != expected.w) return false;
  return true;
}

void syncNeoPixelFromActiveBulbs(bool triggerSweep, const ExpectedState& expected = {-1, -1, -1, -1, -1, -1}) {
  if (activeDevices.empty()) return;

  bool foundConfirmed = false;
  JsonDocument confirmedDoc;

  for (int attempt = 0; attempt < 4 && !foundConfirmed; attempt++) {
    for (const auto& d : activeDevices) {
      IPAddress targetIP;
      if (d.ip.length() == 0 || !targetIP.fromString(d.ip)) continue;

      JsonDocument doc;
      if (!queryWizPilot(targetIP, doc)) continue;

      if (matchesExpectedPilot(doc["result"], expected)) {
        confirmedDoc = doc;
        foundConfirmed = true;
        break;
      }
    }
    if (!foundConfirmed && attempt < 3) {
      delay(65);
    }
  }

  bool bulbOn = false;
  uint8_t newR = lastKnownR;
  uint8_t newG = lastKnownG;
  uint8_t newB = lastKnownB;
  uint8_t normalScale = map(currentWizDimming, 10, 100, 15, 140);

  if (foundConfirmed) {
    JsonObject res = confirmedDoc["result"];
    bulbOn = res["state"] | false;
    int dimming = res["dimming"] | currentWizDimming;
    currentWizDimming = constrain(dimming, 10, 100);
    normalScale = map(currentWizDimming, 10, 100, 15, 140);

    if (bulbOn) {
      int sceneId = res["sceneId"] | 0;
      if (sceneId == 14) {
        newR = 0; newG = 10; newB = 180;
        normalScale = 15;
      }
      else if (res["r"].is<int>() || res["g"].is<int>() || res["b"].is<int>()) {
        newR = res["r"] | 0;
        newG = res["g"] | 0;
        newB = res["b"] | 0;
        uint8_t w = res["w"] | 0;
        if (w > 0) {
          newR = max(newR, w);
          newG = max(newG, w);
          newB = max(newB, w);
        }
      }
      else if (res["temp"].is<int>() || res["w"].is<int>() || res["c"].is<int>()) {
        newR = 255;
        newG = 255;
        newB = 255;
      }
    }
  } else if (expected.powerState == 0) {
    bulbOn = false;
  } else if (expected.powerState == 1) {
    bulbOn = true;
    if (expected.dimming != -1) {
      currentWizDimming = constrain(expected.dimming, 10, 100);
      normalScale = map(currentWizDimming, 10, 100, 15, 140);
    }
    if (expected.r != -1 || expected.g != -1 || expected.b != -1 || expected.w != -1) {
      newR = (expected.r >= 0) ? expected.r : 0;
      newG = (expected.g >= 0) ? expected.g : 0;
      newB = (expected.b >= 0) ? expected.b : 0;
      uint8_t w = (expected.w >= 0) ? expected.w : 0;
      if (w > 0) {
        newR = max(newR, w);
        newG = max(newG, w);
        newB = max(newB, w);
      }
    }
  } else {
    return;
  }

  if (!bulbOn) {
    connectedIdlePulse = false;
    chaserActive = false;
    centerLockedBright = false;
    lastKnownOn = false;
    strip.clear();
    strip.show();
    return;
  }

  bool colorChanged = (!lastKnownOn) ||
                      (newR != lastKnownR) ||
                      (newG != lastKnownG) ||
                      (newB != lastKnownB);

  lastKnownR = newR;
  lastKnownG = newG;
  lastKnownB = newB;
  lastKnownOn = true;

  if (triggerSweep && colorChanged) {
    startChaserTransition(newR, newG, newB, normalScale);
  } else {
    chaserActive = false;
    applySteadyStateJewel(newR, newG, newB, normalScale);
  }
}

void handleHardwareButtonPress(int index) {
  if (inConfigMode || activeDevices.empty()) return;

  String payload = "";
  bool animateColorChange = false;
  ExpectedState expected = {-1, -1, -1, -1, -1, -1};

  if (index >= BTN_1 && index <= BTN_4) {
    if (lastColorBtn == index) {
      activeSlotIndex[index] = (activeSlotIndex[index] + 1) % 4;
    }
    lastColorBtn = index;

    ColorSlot slot = buttonConfigs[index].slots[activeSlotIndex[index]];
    currentWizDimming = slot.dimming;
    payload = "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"r\":" + String(slot.r) +
              ",\"g\":" + String(slot.g) + ",\"b\":" + String(slot.b) +
              ",\"w\":" + String(slot.w) + ",\"dimming\":" + String(slot.dimming) + "}}";
    expected = {1, slot.r, slot.g, slot.b, slot.w, slot.dimming};
    animateColorChange = true;
  } else {
    lastColorBtn = -1;
    switch (index) {
      case BTN_DIM_UP: {
        currentWizDimming = constrain(currentWizDimming + WIZ_DIM_STEP, 10, 100);
        payload = "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"dimming\":" + String(currentWizDimming) + "}}";
        expected = {1, -1, -1, -1, -1, currentWizDimming};
        break;
      }
      case BTN_DIM_DOWN: {
        currentWizDimming = constrain(currentWizDimming - WIZ_DIM_STEP, 10, 100);
        payload = "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"dimming\":" + String(currentWizDimming) + "}}";
        expected = {1, -1, -1, -1, -1, currentWizDimming};
        break;
      }
      case BTN_ON:
        payload = "{\"method\":\"setState\",\"params\":{\"state\":true}}";
        expected = {1, -1, -1, -1, -1, -1};
        animateColorChange = true;
        break;
      case BTN_SLEEP:
        payload = "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"r\":0,\"g\":10,\"b\":180,\"dimming\":10}}";
        expected = {1, 0, 10, 180, 0, 10};
        animateColorChange = true;
        break;
      case BTN_OFF:
        payload = "{\"method\":\"setState\",\"params\":{\"state\":false}}";
        expected = {0, -1, -1, -1, -1, -1};
        break;
      default:
        return;
    }
  }

  broadcastToActiveDevices(payload);
  syncNeoPixelFromActiveBulbs(animateColorChange, expected);
}

// ==========================================
// HTML Pages Stored in Program Memory (PROGMEM)
// ==========================================
const char SETUP_PAGE_HTML[] PROGMEM =
  "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no'>"
  "<title>Photolux Wi-Fi Setup</title><style>"
  "*{box-sizing:border-box}"
  "html,body{overflow-x:hidden;width:100%;max-width:100%}"
  "body{font-family:sans-serif;background:#121212;color:#e0e0e0;display:flex;justify-content:center;align-items:center;min-height:100vh;margin:0;padding:16px}"
  ".card{background:#1e1e1e;padding:22px 18px;border-radius:12px;width:100%;max-width:400px;border:1px solid #333;overflow:hidden}"
  ".subhdr{text-align:center;font-size:.95rem;color:#bbb;margin:0 0 14px 0;font-weight:600;letter-spacing:.04em;text-transform:uppercase}"
  ".notice{background:rgba(255,179,0,.12);border:1px solid rgba(255,179,0,.4);color:#ffd54f;padding:10px;border-radius:6px;font-size:.85rem;margin-bottom:16px;line-height:1.45}"
  ".err{background:rgba(244,67,54,.15);border:1px solid rgba(244,67,54,.5);color:#ff8a80;padding:10px;border-radius:6px;font-size:.85rem;margin-bottom:16px;display:none}"
  "label{display:block;margin-top:14px;font-size:.9rem;color:#aaa}"
  ".row{display:flex;gap:8px;margin-top:6px;width:100%}"
  "select,input{width:100%;min-width:0;padding:10px;border-radius:6px;border:1px solid #444;background:#2a2a2a;color:#fff;font-size:16px}"
  "input{margin-top:6px}"
  ".btn-scan{width:auto;flex-shrink:0;margin-top:0;padding:0 14px;background:#333;border:1px solid #444;font-size:.9rem}"
  "button{width:100%;padding:12px;margin-top:20px;border:none;border-radius:6px;background:#0078d4;color:#fff;font-size:1rem;font-weight:600;cursor:pointer}"
  "button:disabled{background:#333;color:#888}"
  ".track{width:100%;height:10px;background:#2a2a2a;border-radius:999px;overflow:hidden;margin-top:14px;display:none}"
  ".fill{height:100%;width:100%;background:linear-gradient(90deg,#ff1744,#ff9100,#ffea00,#00e676,#00b0ff,#651fff,#ff1744);background-size:200% 100%;animation:flow 1.2s linear infinite}"
  "@keyframes flow{0%{background-position:0% 0%}100%{background-position:200% 0%}}"
  ".hidden{display:none}"
  "</style></head><body><div class='card'>"
  "<svg viewBox='0 0 360 112' style='width:100%;max-width:290px;display:block;margin:0 auto 12px auto;border-radius:10px;border:1px solid #333' xmlns='http://www.w3.org/2000/svg'>"
  "<rect width='360' height='112' rx='10' fill='#0d0d0f'/>"
  "<text x='20' y='54' fill='#f5f5f7' font-family='Arial Black,Impact,sans-serif' font-weight='900' font-style='italic' font-size='43' letter-spacing='2'>PHOTOLUX</text>"
  "<rect x='20' y='62' width='320' height='3' fill='#d32f2f'/>"
  "<rect x='20' y='68' width='320' height='3' fill='#d32f2f'/>"
  "<rect x='20' y='74' width='320' height='3' fill='#d32f2f'/>"
  "<g transform='translate(36,94)' stroke='#e0e0e0' stroke-width='1.6' fill='none'>"
  "<ellipse rx='13' ry='5'/><ellipse rx='13' ry='5' transform='rotate(60)'/><ellipse rx='13' ry='5' transform='rotate(120)'/><circle r='2' fill='#e0e0e0'/>"
  "</g>"
  "<text x='340' y='101' text-anchor='end' fill='#e0e0e0' font-family='Arial Black,sans-serif' font-weight='900' font-style='italic' font-size='18' letter-spacing='1.5'>MARK II</text>"
  "</svg>"
  "<div class='subhdr'>Wi-Fi Setup</div>"
  "<div class='notice'><strong>Note:</strong> Photolux supports <strong>2.4 GHz</strong> Wi-Fi networks only.<br>5 GHz networks will not appear.</div>"
  "<div class='err' id='errBox'></div>"
  "<form id='wifiForm' onsubmit='submitWifi(event)'>"
  "<label>Available 2.4 GHz Networks</label>"
  "<div class='row'><select id='netSelect' onchange='onNetChange()'><option value=''>Scanning...</option></select>"
  "<button type='button' class='btn-scan' onclick='scanNets()'>Rescan</button></div>"
  "<div id='manGrp' class='hidden'><label>Network Name (SSID)</label><input type='text' id='ssid' name='ssid' required></div>"
  "<div id='passGrp'><label>Passkey</label><input type='password' id='pass' name='pass'></div>"
  "<button type='submit' id='subBtn'>Save &amp; Connect</button>"
  "<div class='track' id='progTrack'><div class='fill'></div></div>"
  "</form></div>"
  "<script>"
  "function onNetChange(){"
    "var s=document.getElementById('netSelect'),o=s.options[s.selectedIndex],i=document.getElementById('ssid'),m=document.getElementById('manGrp'),p=document.getElementById('passGrp'),pi=document.getElementById('pass');"
    "if(s.value==='__manual__'){m.classList.remove('hidden');i.value='';p.classList.remove('hidden');pi.required=false;}"
    "else{m.classList.add('hidden');i.value=s.value;if(o&&o.dataset.secure==='true'){p.classList.remove('hidden');pi.required=true;}else{p.classList.add('hidden');pi.required=false;pi.value='';}}"
  "}"
  "async function scanNets(){"
    "var s=document.getElementById('netSelect');s.innerHTML='<option value=\"\">Scanning...</option>';"
    "try{var r=await fetch('/scan'),nets=await r.json();s.innerHTML='';"
    "nets.forEach(function(n){var o=document.createElement('option');o.value=n.ssid;o.dataset.secure=n.secure;var pct=n.rssi>=-50?100:(n.rssi<=-100?0:2*(n.rssi+100));o.textContent=n.ssid+' ('+pct+'% | '+(n.secure?'Passkey':'Open')+')';s.appendChild(o);});"
    "var m=document.createElement('option');m.value='__manual__';m.textContent='Other / Hidden Network...';s.appendChild(m);onNetChange();}"
    "catch(e){s.innerHTML='<option value=\"__manual__\">Enter SSID manually</option>';onNetChange();}"
  "}"
  "function copyText(url,btnId){"
    "if(navigator.clipboard){navigator.clipboard.writeText(url);}"
    "else{var ta=document.createElement('textarea');ta.value=url;document.body.appendChild(ta);ta.select();document.execCommand('copy');document.body.removeChild(ta);}"
    "var b=document.getElementById(btnId);if(b){var orig=b.textContent;b.textContent='Copied!';b.style.background='#2e7d32';setTimeout(function(){b.textContent=orig;b.style.background='#333';},2000);}"
  "}"
  "async function submitWifi(e){"
    "e.preventDefault();"
    "var ssid=document.getElementById('ssid').value.trim(),pass=document.getElementById('pass').value;"
    "var btn=document.getElementById('subBtn'),trk=document.getElementById('progTrack'),err=document.getElementById('errBox');"
    "err.style.display='none';btn.disabled=true;btn.textContent='Verifying Wi-Fi & Getting IP...';trk.style.display='block';"
    "try{"
      "var r=await fetch('/save',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'ssid='+encodeURIComponent(ssid)+'&pass='+encodeURIComponent(pass)});"
      "var d=await r.json();"
      "if(!r.ok||!d.ok)throw new Error(d.error||'Could not connect. Check passkey and try again.');"
      "var localUrl='http://'+d.host+'.local';"
      "var ipUrl='http://'+d.ip;"
      "document.querySelector('.card').innerHTML="
        "'<h2 style=\"color:#81c784;text-align:center;margin-top:0\">Connected!</h2>'"
        "+'<p style=\"color:#ccc;text-align:center;line-height:1.4;margin-bottom:14px\">Photolux joined <strong>'+ssid+'</strong>. Save either address below:</p>'"
        "+'<div style=\"background:#16222a;border:2px solid #00e5ff;border-radius:10px;padding:12px;text-align:center;margin-bottom:12px\">'"
        "+'<div style=\"font-size:.72rem;text-transform:uppercase;letter-spacing:.06em;color:#80deea;font-weight:700;margin-bottom:4px\">Recommended Local Address</div>'"
        "+'<div style=\"font-family:monospace;font-size:1.38rem;font-weight:800;color:#00e5ff;word-break:break-all;margin-bottom:8px\">'+localUrl+'</div>'"
        "+'<button id=\"cpLocalBtn\" style=\"margin:0;padding:9px;background:#333;border:1px solid #00e5ff;color:#fff;font-size:.9rem\" onclick=\"copyText(\\''+localUrl+'\\',\\'cpLocalBtn\\')\">Copy .local Address</button>'"
        "+'</div>'"
        "+'<div style=\"background:#262117;border:2px solid #ffd54f;border-radius:10px;padding:12px;text-align:center;margin-bottom:14px\">'"
        "+'<div style=\"font-size:.72rem;text-transform:uppercase;letter-spacing:.06em;color:#ffe082;font-weight:700;margin-bottom:4px\">Direct IP Address</div>'"
        "+'<div style=\"font-family:monospace;font-size:1.38rem;font-weight:800;color:#ffd54f;word-break:break-all;margin-bottom:8px\">'+ipUrl+'</div>'"
        "+'<button id=\"cpIpBtn\" style=\"margin:0;padding:9px;background:#333;border:1px solid #ffd54f;color:#fff;font-size:.9rem\" onclick=\"copyText(\\''+ipUrl+'\\',\\'cpIpBtn\\')\">Copy IP Address</button>'"
        "+'</div>'"
        "+'<div style=\"background:#252525;border:1px solid #383838;border-radius:8px;padding:12px;font-size:.86rem;color:#ddd;line-height:1.55\">'"
        "+'<strong>What to do next:</strong><ol style=\"margin:6px 0 0 18px;padding:0\">'"
        "+'<li>Switch back to <strong>'+ssid+'</strong>.</li>'"
        "+'<li>Open <a href=\"'+localUrl+'\" style=\"color:#00e5ff\"><strong>'+localUrl+'</strong></a> or <a href=\"'+ipUrl+'\" style=\"color:#ffd54f\"><strong>'+ipUrl+'</strong></a> in your browser to configure your devices.</li>'"
        "+'</ol></div>';"
    "}catch(ex){"
      "err.textContent=ex.message;err.style.display='block';btn.disabled=false;btn.textContent='Save & Connect';trk.style.display='none';"
    "}"
  "}"
  "window.addEventListener('DOMContentLoaded',scanNets);"
  "</script></body></html>";

const char DASHBOARD_PAGE_HTML[] PROGMEM =
  "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no'>"
  "<title>Photolux Mark II</title><style>"
  "*{box-sizing:border-box}"

  // Base Theme (Lux Default UI — Dark Armor, Electric Cyan & Crimson Accents)
  "body{font-family:'Arial Black',Impact,sans-serif;background:radial-gradient(circle at 50% 0%,#0c2448 0%,#050608 75%);color:#f5f5f4;margin:0;padding:14px 10px;display:flex;justify-content:center;letter-spacing:.03em}"
  ".wrap{width:100%;max-width:780px}"
  ".conn-err-banner{display:none;background:#450a0a;border:2px solid #ef4444;border-radius:4px;color:#fecaca;padding:12px 14px;margin-bottom:14px;font-family:sans-serif;font-size:.88rem;line-height:1.45;box-shadow:0 6px 20px rgba(220,38,38,.45)}"
  ".conn-err-banner.active{display:flex;align-items:center;gap:10px}"
  ".top-row{display:flex;align-items:stretch;gap:8px;margin-bottom:14px}"
  ".top-row>.card{flex:1;min-width:0;margin-bottom:0}"
  ".theme-box{width:84px;flex-shrink:0;background:linear-gradient(165deg,#121318 0%,#070709 100%);padding:8px 6px;border-radius:3px;border:2px solid #3f3f46;border-top:4px solid #38bdf8;border-bottom:4px solid #991b1b;box-shadow:0 8px 22px rgba(0,0,0,.78),inset 0 0 16px rgba(56,189,248,.12);display:flex;flex-direction:column;justify-content:center;gap:5px}"
  ".theme-box-lbl{font-size:.58rem;text-align:center;color:#7dd3fc;text-transform:uppercase;letter-spacing:.08em;font-weight:800;margin-bottom:1px;font-family:sans-serif}"
  ".theme-box button{width:100%;display:block;text-align:center;padding:5px 4px}"
  ".card{background:linear-gradient(165deg,#121318 0%,#070709 100%);padding:16px 14px;border-radius:3px;border:2px solid #3f3f46;border-top:4px solid #38bdf8;border-bottom:4px solid #991b1b;margin-bottom:14px;position:relative;overflow:hidden;box-shadow:0 8px 22px rgba(0,0,0,.78),inset 0 0 16px rgba(56,189,248,.12);color:#f5f5f4}"
  ".hdr{display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:10px}"
  ".sec-hdr{display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:8px;margin-bottom:8px}"
  ".sec-hdr h3{margin:0}"
  "h3{margin:0 0 8px 0;font-size:1.02rem;color:#f5f5f4;text-transform:uppercase;letter-spacing:.07em;border-bottom:2px solid #dc2626;padding-bottom:6px;text-shadow:0 0 10px rgba(56,189,248,.5)}"
  "h3::before{content:'\\26A1\\00a0';color:#38bdf8}"
  ".meta{font-size:.78rem;color:#d6d3d1;margin-top:6px;line-height:1.45;font-family:sans-serif}"
  ".btns{display:flex;gap:5px;flex-wrap:wrap;align-items:center}"
  "button{padding:8px 12px;border:1.5px solid #f87171;border-radius:2px;background:linear-gradient(180deg,#dc2626,#7f1d1d);color:#fff;font-size:.82rem;font-weight:900;text-transform:uppercase;cursor:pointer}"
  "button:disabled,.sec:disabled{background:#18181b;border-color:#27272a;color:#52525b;cursor:not-allowed;opacity:.65}"
  ".sec{background:#0f172a;border:1.5px solid #38bdf8;color:#7dd3fc}"
  ".dng{background:#2a0a0a;border:1.5px solid #dc2626;color:#fca5a5}"
  ".okbtn{background:#0c2d48;border:1.5px solid #38bdf8;color:#bae6fd}"
  ".icon-btn{display:inline-flex;align-items:center;justify-content:center;vertical-align:middle}"

  // Hostname Rename Box (Base Lux Theme)
  ".host-pill{display:inline-flex;align-items:center;background:#09090b;border:1.5px solid #38bdf8;border-radius:4px;padding-right:8px}"
  ".host-pill input{width:145px;border:none !important;background:transparent !important;color:#f5f5f4 !important;padding:6px 8px;font-size:.84rem;font-family:monospace;outline:none}"
  ".host-suffix{color:#38bdf8;font-family:monospace;font-size:.84rem;font-weight:700}"

  // 7 Selectable Theme Toggle Buttons — Locked to their own styles across all active themes
  "#luxBtn{background:#0d0d0f !important;border:1.5px solid #52525b !important;border-top:2.5px solid #38bdf8 !important;border-bottom:2.5px solid #d32f2f !important;border-radius:3px !important;color:#f5f5f7 !important;font-family:'Arial Black',Impact,sans-serif !important;font-weight:900 !important;font-style:italic !important;font-size:.78rem !important;line-height:1 !important;letter-spacing:.08em !important;text-transform:uppercase !important;box-shadow:none !important;text-shadow:none !important}"
  "#retroBtn{background:#190926 !important;border:1.5px solid #ff2a85 !important;border-radius:4px !important;color:#00f0ff !important;font-family:'Arial Black',sans-serif !important;font-style:italic !important;font-weight:900 !important;font-size:.78rem !important;line-height:1 !important;letter-spacing:.03em !important;text-transform:uppercase !important;box-shadow:0 0 10px rgba(255,42,133,.7),inset 0 0 6px rgba(0,240,255,.4) !important;text-shadow:0 0 8px #00f0ff !important}"
  "#lcarsBtn{background:#ff9933 !important;border:none !important;border-left:5px solid #cc99cc !important;border-radius:999px !important;color:#000 !important;font-family:'Arial Narrow','Trebuchet MS',sans-serif !important;font-style:normal !important;font-weight:900 !important;font-size:.74rem !important;line-height:1 !important;letter-spacing:.04em !important;text-transform:uppercase !important;box-shadow:none !important;text-shadow:none !important}"
  "#dosBtn{background:#000 !important;border:1.5px solid #33ff33 !important;border-radius:0 !important;color:#33ff33 !important;font-family:'Courier New',Courier,monospace !important;font-style:normal !important;font-weight:900 !important;font-size:.78rem !important;line-height:1 !important;letter-spacing:.02em !important;box-shadow:none !important;text-shadow:0 0 6px rgba(51,255,51,.7) !important}"
  "#win31Btn{background:#c0c0c0 !important;border-top:2px solid #fff !important;border-left:2px solid #fff !important;border-right:2px solid #000 !important;border-bottom:2px solid #000 !important;border-radius:0 !important;color:#000080 !important;font-family:'MS Sans Serif',Tahoma,sans-serif !important;font-style:normal !important;font-weight:900 !important;font-size:.78rem !important;line-height:1 !important;letter-spacing:normal !important;box-shadow:inset -1px -1px 0 #808080 !important;text-shadow:none !important}"
  "#mac7Btn{background:#fff !important;border:1.5px solid #000 !important;border-radius:5px !important;color:#000 !important;font-family:Geneva,'Lucida Grande',sans-serif !important;font-style:normal !important;font-weight:800 !important;font-size:.78rem !important;line-height:1 !important;letter-spacing:normal !important;text-transform:none !important;box-shadow:2px 2px 0 #000 !important;text-shadow:none !important}"
  "#blackAlbumBtn{background:#09090b !important;border:1.5px solid #3f3f46 !important;border-radius:3px !important;color:#a1a1aa !important;font-family:'Arial Black',Impact,sans-serif !important;font-style:normal !important;font-weight:900 !important;font-size:.72rem !important;line-height:1 !important;letter-spacing:.05em !important;text-transform:uppercase !important;box-shadow:inset 0 0 6px rgba(255,255,255,.06) !important;text-shadow:none !important}"
  ".theme-box button.active-theme{outline:2px solid #ffd54f !important;outline-offset:1px !important}"

  ".act-grp{display:inline-flex;gap:5px;justify-content:flex-end;align-items:center}"
  ".test-icon-btn{padding:5px 7px;background:#0f172a;border:1px solid #38bdf8;color:#ffd54f;display:inline-flex;align-items:center;justify-content:center}"
  ".plus-btn{padding:5px 10px;font-size:1rem;font-weight:700;line-height:1.1;min-width:30px}"
  ".rem-btn{padding:5px 9px;font-size:.76rem}"
  ".next-btn{width:100%;padding:12px;margin-top:6px;margin-bottom:18px;font-size:.94rem;background:linear-gradient(90deg,#991b1b,#0284c7);border:2px solid #f5f5f4;border-radius:2px;color:#fff;display:flex;justify-content:center;align-items:center;gap:6px}"
  ".tabs{display:flex;gap:6px;margin-bottom:14px;border-bottom:2px solid #38bdf8;padding-bottom:10px;flex-wrap:wrap}"
  ".tab{background:#121318;border:1.5px solid #52525b;color:#e7e5e4;padding:8px 11px;border-radius:2px;font-size:.8rem;font-weight:700;text-transform:uppercase}"
  ".tab.active{background:linear-gradient(90deg,#0284c7,#1d4ed8);border-color:#bae6fd;color:#fff;box-shadow:0 0 14px rgba(56,189,248,.65)}"
  ".pane{display:none}.pane.active{display:block}"
  ".guide{font-size:.86rem;color:#d6d3d1;line-height:1.45;margin-bottom:10px;font-family:sans-serif}"
  ".opt-note{background:#111217;border:1.5px solid #52525b;border-left:4px solid #dc2626;color:#e7e5e4;padding:10px 12px;border-radius:3px;font-size:.83rem;line-height:1.45;margin-bottom:14px;font-family:sans-serif}"
  ".bar{font-size:.82rem;color:#d6d3d1;margin-bottom:10px;word-break:break-word;display:flex;align-items:center;gap:6px;flex-wrap:wrap;font-family:sans-serif}"

  // 1. 80s Synthwave Neon Theme
  "body.retro80{background:radial-gradient(circle at 50% 0%,#240b36 0%,#090814 68%);color:#e8f8ff;font-family:sans-serif}"
  "body.retro80 .card,body.retro80 .theme-box{background:linear-gradient(180deg,rgba(19,14,42,.94),rgba(11,10,26,.96));border:1.5px solid #00f0ff;border-radius:12px;box-shadow:0 0 16px rgba(0,240,255,.22),inset 0 0 14px rgba(255,42,133,.12)}"
  "body.retro80 .theme-box-lbl{color:#ff70a6}"
  "body.retro80 h3{color:#00f0ff;border-bottom:1px solid #7b2cbf;text-shadow:0 0 8px rgba(0,240,255,.55);letter-spacing:.04em}"
  "body.retro80 h3::before{content:'\\2605\\00a0';color:#ff2a85}"
  "body.retro80 .tabs{border-bottom:1px solid #7b2cbf}"
  "body.retro80 .tab{background:#130e2a;border:1px solid #9d4edd;border-radius:8px;color:#e0aaff}"
  "body.retro80 .tab.active{background:linear-gradient(90deg,#ff2a85,#7b2cbf);border-color:#00f0ff;color:#fff;box-shadow:0 0 14px rgba(0,240,255,.55)}"
  "body.retro80 button{background:linear-gradient(90deg,#ff2a85,#b5179e);border:1px solid #ff70a6;border-radius:6px;box-shadow:0 0 10px rgba(255,42,133,.4)}"
  "body.retro80 button:disabled,body.retro80 .sec:disabled{background:#1a162e;border-color:#322c54;color:#5c5482;box-shadow:none}"
  "body.retro80 .sec{background:#161433;border:1px solid #00f0ff;color:#00f0ff;box-shadow:0 0 8px rgba(0,240,255,.25)}"
  "body.retro80 .dng{background:#2a0b1e;border:1px solid #ff2a85;color:#ff70a6}"
  "body.retro80 .okbtn{background:#0b3b2c;border:1px solid #00ff9d;color:#00ff9d;box-shadow:0 0 8px rgba(0,255,157,.35)}"
  "body.retro80 .next-btn{background:linear-gradient(90deg,#ff2a85,#7b2cbf);border:1px solid #00f0ff;border-radius:8px}"
  "body.retro80 .ip-txt{background:#141230;border:1px solid #00f0ff;color:#00f0ff}"
  "body.retro80 .st-on{background:rgba(0,255,157,.16);border:1px solid #00ff9d;color:#00ff9d;box-shadow:0 0 8px rgba(0,255,157,.3)}"
  "body.retro80 th{color:#ff70a6;border-bottom:1px solid #7b2cbf}"
  "body.retro80 td{border-bottom:1px solid rgba(0,240,255,.2)}"
  "body.retro80 .tile{background:#130e2a;border-color:#7b2cbf;border-radius:10px}"
  "body.retro80 .tile.online{background:linear-gradient(180deg,#122938,#0e1b29);border-color:#00ff9d;box-shadow:0 0 16px rgba(0,255,157,.35)}"
  "body.retro80 .chassis,body.retro80 .cfg-panel,body.retro80 .p-box,body.retro80 details{border:1px solid #ff2a85;border-radius:10px;box-shadow:0 0 14px rgba(255,42,133,.2);background:#130e2a}"
  "body.retro80 .opt-note{background:rgba(0,240,255,.08);border:1px solid #00f0ff;border-radius:8px;color:#b8f8ff}"
  "body.retro80 input[type='text'],body.retro80 input[type='url'],body.retro80 input[type='number'],body.retro80 textarea{background:#161433;border-color:#00f0ff;color:#e8f8ff}"
  "body.retro80 .host-pill{background:#161433;border-color:#00f0ff}"
  "body.retro80 .host-pill input{color:#e8f8ff !important}"
  "body.retro80 .host-suffix{color:#00f0ff}"

  // 2. Star Trek LCARS Theme
  "body.lcars{background:#000;color:#ffcc99;font-family:'Arial Narrow','Trebuchet MS',sans-serif;letter-spacing:.03em}"
  "body.lcars .card{background:#000;border:none;border-left:14px solid #ff9933;border-top:5px solid #cc99cc;border-bottom:5px solid #9999ff;border-radius:26px 10px 10px 26px;padding:16px 16px 16px 18px;box-shadow:none}"
  "body.lcars .theme-box{background:#000;border:none;border-right:10px solid #9999ff;border-top:5px solid #ff9933;border-bottom:5px solid #cc99cc;border-radius:10px 22px 22px 10px;box-shadow:none}"
  "body.lcars .theme-box-lbl{color:#ff9933}"
  "body.lcars .card:nth-of-type(even){border-left-color:#9999ff;border-top-color:#ff9933;border-bottom-color:#ffcc99}"
  "body.lcars h3{color:#ff9933;border-bottom:none;text-shadow:none;text-transform:uppercase;font-size:1.06rem;letter-spacing:.08em}"
  "body.lcars h3::before{content:''}"
  "body.lcars .meta,body.lcars .bar,body.lcars .guide{color:#ffcc99}"
  "body.lcars .tabs{border-bottom:3px solid #ff9933;padding-bottom:10px;gap:8px}"
  "body.lcars .tab{background:#9999ff;border:none;border-radius:999px;color:#000;font-weight:800;text-transform:uppercase;padding:8px 14px;letter-spacing:.05em}"
  "body.lcars .tab.active{background:#ffcc99;color:#000;box-shadow:0 0 0 2px #000,0 0 0 4px #ff9933}"
  "body.lcars button{background:#ff9933;border:none;border-radius:999px;color:#000;font-weight:800;text-transform:uppercase;letter-spacing:.05em}"
  "body.lcars button:disabled,body.lcars .sec:disabled{background:#262220;color:#665c54;opacity:.6}"
  "body.lcars .sec{background:#cc99cc;color:#000}"
  "body.lcars .dng{background:#ff6666;color:#000}"
  "body.lcars .okbtn{background:#00e676;color:#000}"
  "body.lcars .next-btn{border-radius:999px;border:none;background:#ff9933;color:#000;font-weight:900;letter-spacing:.08em}"
  "body.lcars .ip-txt{background:#1a1526;border:1px solid #9999ff;border-radius:999px;color:#9999ff;padding:1px 8px}"
  "body.lcars .mac-sub{color:#cc99cc}"
  "body.lcars .dev-name{color:#ffcc99;text-transform:uppercase}"
  "body.lcars .st-pill{border-radius:999px;background:#262220;color:#ffcc99;padding:2px 8px}"
  "body.lcars .st-on{background:#00e676;color:#000;border:none}"
  "body.lcars th{color:#9999ff;border-bottom:2px solid #9999ff}"
  "body.lcars td{border-bottom:1px solid #332940}"
  "body.lcars .tile{background:#0a0812;border:2px solid #9999ff;border-radius:20px}"
  "body.lcars .tile.online{background:#081710;border-color:#00e676;box-shadow:none}"
  "body.lcars .opt-note,body.lcars details{background:#0b0914;border:none;border-left:10px solid #9999ff;border-radius:18px 8px 8px 18px;color:#ffcc99}"
  "body.lcars summary{color:#ff9933;text-transform:uppercase}"
  "body.lcars input[type='text'],body.lcars input[type='url'],body.lcars input[type='number'],body.lcars textarea{background:#12101c;border:1px solid #9999ff;border-radius:12px;color:#ffcc99}"
  "body.lcars .host-pill{background:#12101c;border-color:#9999ff;border-radius:999px}"
  "body.lcars .host-pill input{color:#ffcc99 !important}"
  "body.lcars .host-suffix{color:#ff9933}"
  "body.lcars .chassis,body.lcars .cfg-panel,body.lcars .p-box{background:#08070f;border:2px solid #ff9933;border-radius:22px}"

  // 3. MS-DOS 6.22 Text-Mode Terminal Theme + Animated CRT Line Scan Overlay
  "body.dos{background:#000;color:#33ff33;font-family:'Courier New',Courier,monospace;letter-spacing:.02em;text-shadow:0 0 4px rgba(51,255,51,.35)}"
  "body.dos::before{content:'';position:fixed;inset:0;pointer-events:none;z-index:9998;background:repeating-linear-gradient(0deg,rgba(0,0,0,.42) 0px,rgba(0,0,0,.42) 1px,transparent 1px,transparent 3px)}"
  "body.dos::after{content:'';position:fixed;left:0;right:0;top:-18%;height:18%;pointer-events:none;z-index:9999;background:linear-gradient(180deg,transparent 0%,rgba(51,255,51,.05) 55%,rgba(51,255,51,.14) 96%,rgba(180,255,180,.28) 100%);animation:dosScanSweep 4.8s linear infinite}"
  "@keyframes dosScanSweep{0%{top:-18%}100%{top:102%}}"
  "body.dos .card,body.dos .theme-box{background:#000;border:3px double #33ff33;border-radius:0;box-shadow:none}"
  "body.dos .theme-box-lbl{color:#ffb000;font-family:'Courier New',Courier,monospace}"
  "body.dos h3{color:#ffb000;text-transform:uppercase;letter-spacing:.06em;border-bottom:1px solid #33ff33;padding-bottom:6px;text-shadow:0 0 5px rgba(255,176,0,.45)}"
  "body.dos h3::before{content:'== ';color:#33ff33}"
  "body.dos h3::after{content:' ==';color:#33ff33}"
  "body.dos .meta,body.dos .bar,body.dos .guide{color:#ffb000;font-family:'Courier New',Courier,monospace}"
  "body.dos .tabs{border-bottom:2px solid #33ff33;padding-bottom:8px;gap:4px}"
  "body.dos .tab{background:#000;border:1px solid #33ff33;border-radius:0;color:#ffb000;font-family:'Courier New',Courier,monospace;font-weight:700;text-transform:uppercase;padding:6px 9px}"
  "body.dos .tab.active{background:#33ff33;color:#000;text-shadow:none;box-shadow:none}"
  "body.dos button{background:#000;border:1.5px solid #33ff33;border-radius:0;color:#33ff33;font-family:'Courier New',Courier,monospace;font-weight:700;text-transform:uppercase}"
  "body.dos button:hover:not(:disabled){background:#33ff33;color:#000;text-shadow:none}"
  "body.dos button:disabled,body.dos .sec:disabled{background:#000;border-color:#1b5e20;color:#1b5e20;opacity:.75}"
  "body.dos .sec{border-color:#ffb000;color:#ffb000}"
  "body.dos .dng{border-color:#ff5252;color:#ff5252}"
  "body.dos .okbtn{background:#33ff33;color:#000;text-shadow:none}"
  "body.dos .next-btn{border-radius:0;border:2px solid #ffb000;color:#ffb000;background:#000}"
  "body.dos .ip-txt{background:#000;border:1px solid #33ff33;border-radius:0;color:#33ff33}"
  "body.dos .mac-sub{color:#ffb000}"
  "body.dos .dev-name{color:#33ff33;font-family:'Courier New',Courier,monospace}"
  "body.dos .dev-src{color:#ffb000;font-family:'Courier New',Courier,monospace}"
  "body.dos .st-pill{border-radius:0;background:#000;border:1px solid #ffb000;color:#ffb000}"
  "body.dos .st-on{border-color:#33ff33;color:#33ff33}"
  "body.dos th{color:#ffb000;border-bottom:1px dashed #33ff33}"
  "body.dos td{border-bottom:1px dashed #1f6e1f}"
  "body.dos .tile{background:#000;border:1.5px solid #33ff33;border-radius:0}"
  "body.dos .tile.online{background:#041404;border:2px solid #33ff33;box-shadow:none}"
  "body.dos .tname{color:#33ff33}"
  "body.dos .tip{color:#ffb000}"
  "body.dos .opt-note,body.dos details,body.dos .cfg-panel,body.dos .p-box{background:#000;border:1.5px solid #33ff33;border-radius:0;color:#33ff33;font-family:'Courier New',Courier,monospace}"
  "body.dos summary{color:#ffb000}"
  "body.dos input[type='text'],body.dos input[type='url'],body.dos input[type='number'],body.dos textarea{background:#000;border:1px solid #33ff33;border-radius:0;color:#33ff33;font-family:'Courier New',Courier,monospace}"
  "body.dos .host-pill{background:#000;border-color:#33ff33;border-radius:0}"
  "body.dos .host-pill input{color:#33ff33 !important}"
  "body.dos .host-suffix{color:#ffb000}"
  "body.dos .warn-note{background:#000;border:1px dashed #ffb000;border-radius:0;color:#ffb000;font-family:'Courier New',Courier,monospace}"
  "body.dos .warn-note a{color:#33ff33}"

  // 4. Windows 3.1 Program Manager Theme
  "body.win31{background:#008080;color:#000;font-family:'MS Sans Serif',Tahoma,Arial,sans-serif;letter-spacing:normal}"
  "body.win31 .card,body.win31 .theme-box{background:#c0c0c0;border-top:2px solid #fff;border-left:2px solid #fff;border-right:2px solid #000;border-bottom:2px solid #000;border-radius:0;box-shadow:inset -1px -1px 0 #808080,inset 1px 1px 0 #dfdfdf;color:#000}"
  "body.win31 .card{padding:12px}"
  "body.win31 .theme-box-lbl{color:#000080}"
  "body.win31 h3{background:#000080;color:#fff;border-bottom:none;text-shadow:none;text-transform:none;font-size:.92rem;font-weight:700;padding:4px 8px;margin:-6px -6px 10px -6px;letter-spacing:.02em}"
  "body.win31 h3::before{content:''}"
  "body.win31 .sec-hdr{background:#000080;padding:3px 6px;margin:-6px -6px 10px -6px}"
  "body.win31 .sec-hdr h3{margin:0;padding:2px 4px}"
  "body.win31 .meta,body.win31 .bar,body.win31 .guide{color:#000}"
  "body.win31 .tabs{background:#c0c0c0;border-top:2px solid #fff;border-left:2px solid #fff;border-right:2px solid #000;border-bottom:2px solid #000;padding:6px;gap:4px}"
  "body.win31 .tab{background:#c0c0c0;border-top:2px solid #fff;border-left:2px solid #fff;border-right:2px solid #000;border-bottom:2px solid #000;border-radius:0;color:#000;font-weight:700;text-transform:none;box-shadow:inset -1px -1px 0 #808080}"
  "body.win31 .tab.active{background:#000080;color:#fff;border-top:2px solid #000;border-left:2px solid #000;border-right:2px solid #fff;border-bottom:2px solid #fff;box-shadow:none}"
  "body.win31 button{background:#c0c0c0;border-top:2px solid #fff;border-left:2px solid #fff;border-right:2px solid #000;border-bottom:2px solid #000;border-radius:0;color:#000;font-weight:700;text-transform:none;box-shadow:inset -1px -1px 0 #808080}"
  "body.win31 button:active:not(:disabled){border-top:2px solid #000;border-left:2px solid #000;border-right:2px solid #fff;border-bottom:2px solid #fff;box-shadow:none}"
  "body.win31 button:disabled,body.win31 .sec:disabled{background:#c0c0c0;color:#808080;text-shadow:1px 1px 0 #fff;opacity:1}"
  "body.win31 .sec{background:#c0c0c0;color:#000}"
  "body.win31 .dng{color:#800000}"
  "body.win31 .okbtn{background:#008000;color:#fff}"
  "body.win31 .next-btn{border-radius:0;background:#c0c0c0;color:#000080;font-weight:800}"
  "body.win31 .ip-txt{background:#fff;border-top:1px solid #808080;border-left:1px solid #808080;border-right:1px solid #fff;border-bottom:1px solid #fff;border-radius:0;color:#000080;font-weight:700}"
  "body.win31 .mac-sub{color:#404040}"
  "body.win31 .dev-name{color:#000;font-weight:700}"
  "body.win31 .dev-src{color:#404040}"
  "body.win31 .st-pill{border-radius:0;background:#dfdfdf;border:1px solid #808080;color:#000}"
  "body.win31 .st-on{background:#008000;color:#fff;border-color:#004000}"
  "body.win31 th{background:#dfdfdf;color:#000;border-bottom:2px solid #808080}"
  "body.win31 td{border-bottom:1px solid #808080}"
  "body.win31 .tile{background:#c0c0c0;border-top:2px solid #fff;border-left:2px solid #fff;border-right:2px solid #000;border-bottom:2px solid #000;border-radius:0;color:#000}"
  "body.win31 .tile.online{background:#dfdfdf;border-color:#000080;box-shadow:inset 0 0 0 2px #008000}"
  "body.win31 .tname{color:#000}"
  "body.win31 .tip{color:#404040}"
  "body.win31 .opt-note,body.win31 details,body.win31 .cfg-panel,body.win31 .p-box{background:#c0c0c0;border-top:2px solid #808080;border-left:2px solid #808080;border-right:2px solid #fff;border-bottom:2px solid #fff;border-radius:0;color:#000}"
  "body.win31 summary{color:#000080;font-weight:700}"
  "body.win31 input[type='text'],body.win31 input[type='url'],body.win31 input[type='number'],body.win31 textarea{background:#fff !important;border-top:2px solid #808080;border-left:2px solid #808080;border-right:2px solid #fff;border-bottom:2px solid #fff;border-radius:0;color:#000 !important}"
  "body.win31 .host-pill{background:#fff !important;border-top:2px solid #808080;border-left:2px solid #808080;border-right:2px solid #fff;border-bottom:2px solid #fff;border-radius:0}"
  "body.win31 .host-pill input{background:#fff !important;color:#000 !important}"
  "body.win31 .host-suffix{color:#000080}"
  "body.win31 #hostHint{color:#333 !important}"
  "body.win31 .p-box label,body.win31 .ov-grid label,body.win31 #cfgTitle{color:#000 !important}"
  "body.win31 .warn-note{background:#ffffcc;border:1px solid #000;border-radius:0;color:#000}"
  "body.win31 .warn-note a{color:#000080}"

  // 5. Classic Mac OS System 7 Theme
  "body.mac7{background-color:#d8d8d8;background-image:repeating-conic-gradient(#a8a8a8 0% 25%,#e8e8e8 0% 50%);background-size:4px 4px;color:#000;font-family:Geneva,'Lucida Grande',Helvetica,sans-serif;letter-spacing:normal}"
  "body.mac7 .card,body.mac7 .theme-box{background:#fff;border:1.5px solid #000;border-radius:4px;box-shadow:3px 3px 0 #000;color:#000}"
  "body.mac7 .card{padding:14px}"
  "body.mac7 .theme-box-lbl{color:#000}"
  "body.mac7 h3{background:repeating-linear-gradient(0deg,#000 0px,#000 1px,#fff 1px,#fff 3px);color:#000;text-shadow:none;text-transform:none;font-size:.96rem;font-weight:800;padding:3px 8px;margin:-4px -4px 10px -4px;border-bottom:1.5px solid #000;text-align:center}"
  "body.mac7 h3::before{content:''}"
  "body.mac7 .sec-hdr{background:repeating-linear-gradient(0deg,#000 0px,#000 1px,#fff 1px,#fff 3px);padding:3px 6px;margin:-4px -4px 10px -4px;border-bottom:1.5px solid #000}"
  "body.mac7 .sec-hdr h3{background:#fff;border:none;margin:0;padding:1px 8px}"
  "body.mac7 .meta,body.mac7 .bar,body.mac7 .guide{color:#000}"
  "body.mac7 .tabs{background:#fff;border:1.5px solid #000;border-radius:4px;box-shadow:2px 2px 0 #000;padding:6px;gap:5px}"
  "body.mac7 .tab{background:#fff;border:1.5px solid #000;border-radius:6px;color:#000;font-weight:700;text-transform:none}"
  "body.mac7 .tab.active{background:#000;color:#fff;box-shadow:none}"
  "body.mac7 button{background:#fff;border:1.5px solid #000;border-radius:6px;color:#000;font-weight:700;text-transform:none;box-shadow:1px 1px 0 #000}"
  "body.mac7 button:active:not(:disabled){background:#000;color:#fff;box-shadow:none}"
  "body.mac7 button:disabled,body.mac7 .sec:disabled{background:#f2f2f2;border-color:#999;color:#999;box-shadow:none;opacity:1}"
  "body.mac7 .sec{background:#fff;color:#000}"
  "body.mac7 .dng{background:#fff;border-style:dashed;color:#000}"
  "body.mac7 .okbtn{background:#000;color:#fff}"
  "body.mac7 .next-btn{border-radius:8px;border:2px solid #000;background:#fff;color:#000;box-shadow:3px 3px 0 #000;font-weight:800}"
  "body.mac7 .ip-txt{background:#f2f2f2;border:1px solid #000;border-radius:4px;color:#000;font-weight:700}"
  "body.mac7 .mac-sub{color:#333}"
  "body.mac7 .dev-name{color:#000;font-weight:700}"
  "body.mac7 .dev-src{color:#444}"
  "body.mac7 .st-pill{border-radius:4px;background:#fff;border:1px solid #000;color:#000}"
  "body.mac7 .st-on{background:#000;color:#fff}"
  "body.mac7 th{background:#efefef;color:#000;border-bottom:1.5px solid #000}"
  "body.mac7 td{border-bottom:1px solid #ccc}"
  "body.mac7 .tile{background:#fff;border:1.5px solid #000;border-radius:6px;box-shadow:2px 2px 0 #000;color:#000}"
  "body.mac7 .tile.online{background:#fff;border:2px solid #000;box-shadow:3px 3px 0 #000}"
  "body.mac7 .tname{color:#000}"
  "body.mac7 .tip{color:#333}"
  "body.mac7 .tile.online .tstat{background:#000;color:#fff}"
  "body.mac7 .opt-note,body.mac7 details,body.mac7 .cfg-panel,body.mac7 .p-box{background:#fff;border:1.5px solid #000;border-radius:4px;box-shadow:2px 2px 0 #000;color:#000}"
  "body.mac7 summary{color:#000;font-weight:700}"
  "body.mac7 input[type='text'],body.mac7 input[type='url'],body.mac7 input[type='number'],body.mac7 textarea{background:#fff !important;border:1.5px solid #000;border-radius:3px;color:#000 !important}"
  "body.mac7 .host-pill{background:#fff !important;border:1.5px solid #000;border-radius:4px}"
  "body.mac7 .host-pill input{background:#fff !important;color:#000 !important}"
  "body.mac7 .host-suffix{color:#000}"
  "body.mac7 #hostHint{color:#333 !important}"
  "body.mac7 .p-box label,body.mac7 .ov-grid label,body.mac7 #cfgTitle{color:#000 !important}"
  "body.mac7 .warn-note{background:#f7f7f7;border:1.5px dashed #000;border-radius:4px;color:#000}"
  "body.mac7 .warn-note a{color:#000}"

  // 6. Metallica Black Album Theme (Matte Black-on-Black + Semi-Transparent Coiled Snake SVG)
  "body.blackalbum{background:radial-gradient(circle at 50% 0%,#141417 0%,#030304 78%);color:#d4d4d8;font-family:'Arial Black',Impact,sans-serif;letter-spacing:.04em}"
  "body.blackalbum .card{background-color:#09090b;background-image:url(\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 120 110'%3E%3Cg fill='none' stroke='%23d4d4d8' stroke-linecap='round' stroke-linejoin='round' opacity='.075'%3E%3Cpath d='M36 90c-16-4-24-15-20-26 4-11 22-14 44-12 20 2 34-4 34-13 0-9-14-14-34-12-18 2-28-4-26-12 2-7 13-11 26-9 8 1 13 5 11 10-2 4-8 5-12 3' stroke-width='5.5'/%3E%3Cpath d='M32 94l-7 7m4-11l-7 7m4-11l-6 6' stroke-width='2.5'/%3E%3Cpath d='M55 24l-5-4m5 4l-6 2' stroke-width='1.8'/%3E%3C/g%3E%3C/svg%3E\"),linear-gradient(170deg,#0f0f12 0%,#060608 100%);background-repeat:no-repeat,no-repeat;background-position:right 10px bottom 6px,center;background-size:122px 112px,100% 100%;border:1.5px solid #27272a;border-top:3px solid #52525b;border-bottom:3px solid #18181b;border-radius:3px;box-shadow:0 10px 26px rgba(0,0,0,.9),inset 0 0 22px rgba(255,255,255,.025);color:#d4d4d8}"
  "body.blackalbum .theme-box{background:linear-gradient(170deg,#0f0f12 0%,#060608 100%);border:1.5px solid #27272a;border-top:3px solid #52525b;border-bottom:3px solid #18181b;border-radius:3px;box-shadow:0 10px 26px rgba(0,0,0,.9)}"
  "body.blackalbum .theme-box-lbl{color:#71717a}"
  "body.blackalbum h3{color:#e4e4e7;text-transform:uppercase;letter-spacing:.08em;border-bottom:1.5px solid #3f3f46;padding-bottom:6px;text-shadow:none}"
  "body.blackalbum h3::before{content:'\\25C6\\00a0';color:#71717a}"
  "body.blackalbum .meta,body.blackalbum .bar,body.blackalbum .guide{color:#a1a1aa;font-family:sans-serif}"
  "body.blackalbum .tabs{border-bottom:1.5px solid #27272a;padding-bottom:10px;gap:6px}"
  "body.blackalbum .tab{background:#0c0c0e;border:1.5px solid #27272a;border-radius:2px;color:#a1a1aa;text-transform:uppercase}"
  "body.blackalbum .tab.active{background:linear-gradient(180deg,#27272a,#18181b);border-color:#a1a1aa;color:#f4f4f5;box-shadow:0 0 12px rgba(255,255,255,.08)}"
  "body.blackalbum button{background:linear-gradient(180deg,#27272a,#121215);border:1.5px solid #71717a;border-radius:2px;color:#f4f4f5;font-weight:900;text-transform:uppercase;box-shadow:none}"
  "body.blackalbum button:hover:not(:disabled){background:#3f3f46;border-color:#d4d4d8}"
  "body.blackalbum button:disabled,body.blackalbum .sec:disabled{background:#0c0c0e;border-color:#1f1f23;color:#3f3f46;opacity:.75}"
  "body.blackalbum .sec{background:#121215;border:1.5px solid #52525b;color:#d4d4d8}"
  "body.blackalbum .dng{background:#180c0c;border:1.5px solid #7f1d1d;color:#fca5a5}"
  "body.blackalbum .okbtn{background:#18181b;border:1.5px solid #a1a1aa;color:#f4f4f5}"
  "body.blackalbum .next-btn{border-radius:2px;background:linear-gradient(90deg,#18181b,#27272a);border:1.5px solid #71717a;color:#f4f4f5}"
  "body.blackalbum .ip-txt{background:#09090b;border:1px solid #3f3f46;border-radius:2px;color:#d4d4d8}"
  "body.blackalbum .mac-sub{color:#71717a}"
  "body.blackalbum .dev-name{color:#e4e4e7;font-family:sans-serif}"
  "body.blackalbum .dev-src{color:#71717a;font-family:sans-serif}"
  "body.blackalbum .st-pill{border-radius:2px;background:#121215;border:1px solid #27272a;color:#71717a}"
  "body.blackalbum .st-on{background:#27272a;border-color:#a1a1aa;color:#f4f4f5}"
  "body.blackalbum th{color:#a1a1aa;border-bottom:1.5px solid #3f3f46}"
  "body.blackalbum td{border-bottom:1px solid #1f1f23}"
  "body.blackalbum .tile{background:#0c0c0e;border:1.5px solid #27272a;border-radius:3px}"
  "body.blackalbum .tile.online{background:#141418;border-color:#71717a;box-shadow:0 0 14px rgba(255,255,255,.07)}"
  "body.blackalbum .tname{color:#e4e4e7}"
  "body.blackalbum .tip{color:#71717a}"
  "body.blackalbum .tile.online .tstat{background:#27272a;color:#f4f4f5}"
  "body.blackalbum .opt-note,body.blackalbum details,body.blackalbum .cfg-panel,body.blackalbum .p-box{background:#0c0c0e;border:1.5px solid #27272a;border-left:4px solid #52525b;border-radius:3px;color:#d4d4d8;font-family:sans-serif}"
  "body.blackalbum summary{color:#d4d4d8;font-weight:800}"
  "body.blackalbum input[type='text'],body.blackalbum input[type='url'],body.blackalbum input[type='number'],body.blackalbum textarea{background:#050506;border:1px solid #3f3f46;border-radius:2px;color:#e4e4e7}"
  "body.blackalbum .host-pill{background:#050506;border-color:#52525b}"
  "body.blackalbum .host-pill input{color:#e4e4e7 !important}"
  "body.blackalbum .host-suffix{color:#a1a1aa}"
  "body.blackalbum .warn-note{background:#121215;border-color:#52525b;color:#a1a1aa;font-family:sans-serif}"
  "body.blackalbum .warn-note a{color:#e4e4e7}"

  // Import Spinner & Red Error Notification Box
  ".imp-status{display:none;align-items:center;gap:8px;padding:9px 11px;border-radius:6px;font-size:.82rem;line-height:1.4;margin-top:10px;word-break:break-word;font-family:sans-serif}"
  ".imp-status.working{display:flex;background:rgba(100,181,246,.12);border:1px solid rgba(100,181,246,.38);color:#90caf9}"
  ".imp-status.error{display:flex;background:rgba(244,67,54,.16);border:1px solid rgba(244,67,54,.55);color:#ff8a80}"
  ".spin{width:15px;height:15px;border:2px solid rgba(255,255,255,.25);border-top-color:#64b5f6;border-radius:50%;animation:spinAnim .75s linear infinite;flex-shrink:0}"
  "@keyframes spinAnim{to{transform:rotate(360deg)}}"

  // Photolux Left-to-Right Radar Sweep Bar
  ".radar-box{position:relative;width:100%;height:46px;background:#0d0d0f;border:2px solid #f5f5f7;border-radius:10px;overflow:hidden;margin-bottom:12px;display:none;box-shadow:0 4px 14px rgba(0,0,0,.6),inset 0 0 12px rgba(211,47,47,.22)}"
  ".radar-box.active{display:block}"
  ".radar-grid{position:absolute;inset:0;background-image:linear-gradient(90deg,rgba(255,255,255,.07) 1px,transparent 1px),linear-gradient(0deg,rgba(255,255,255,.07) 1px,transparent 1px);background-size:24px 23px}"
  ".radar-beam{position:absolute;top:0;bottom:0;width:38%;left:-38%;background:linear-gradient(90deg,transparent 0%,rgba(211,47,47,.12) 45%,rgba(255,23,68,.55) 94%,#ff5252 100%);border-right:3px solid #ff1744;box-shadow:4px 0 14px rgba(255,23,68,.85);animation:photoluxSweep 1.35s ease-in-out infinite alternate}"
  ".radar-label{position:relative;z-index:2;height:100%;display:flex;align-items:center;justify-content:center;font-family:'Arial Black',Impact,sans-serif;font-style:italic;font-size:.78rem;letter-spacing:.14em;color:#f5f5f7;text-transform:uppercase;text-shadow:0 1px 4px rgba(0,0,0,.95)}"
  "@keyframes photoluxSweep{0%{left:-34%}100%{left:96%}}"

  // Error Exclamation Badge & Red Border Alerts
  ".err-badge{display:inline-flex;align-items:center;justify-content:center;width:17px;height:17px;border-radius:50%;border:1.5px solid #ff5252;background:rgba(255,23,68,.18);color:#ff5252;font-weight:900;font-size:.72rem;line-height:1;flex-shrink:0}"
  ".tile.test-err{border-color:#ff5252 !important;box-shadow:0 0 12px rgba(255,82,82,.35) !important}"
  ".btn-err{border:1.5px solid #ff5252 !important;color:#ff8a80 !important}"

  "table{width:100%;border-collapse:collapse;table-layout:fixed}"
  "th,td{text-align:left;padding:7px 4px;border-bottom:1px solid #27272a;vertical-align:middle;word-wrap:break-word}"
  "th{color:#38bdf8;font-size:.68rem;text-transform:uppercase;letter-spacing:.03em;border-bottom:2px solid #dc2626}"
  ".col-ip{width:34%}.col-name{width:40%}.col-stat{width:26%;text-align:right}"
  ".ip-txt{font-family:monospace;font-size:.74rem;color:#7dd3fc;background:#09111e;border:1px solid #38bdf8;padding:1px 5px;border-radius:2px;display:inline-block}"
  ".mac-sub{font-family:monospace;font-size:.65rem;color:#a8a29e;margin-top:2px;display:block}"
  ".dev-name{font-weight:600;font-size:.79rem;color:#f5f5f4;line-height:1.25;display:block;font-family:sans-serif}"
  ".dev-src{font-size:.64rem;color:#a8a29e;display:block;margin-top:1px;font-family:sans-serif}"
  ".st-pill{font-size:.62rem;font-weight:700;padding:1px 5px;border-radius:2px;background:#18181b;border:1px solid #52525b;color:#d6d3d1;display:inline-block;margin-top:3px}"
  ".st-on{background:rgba(56,189,248,.18);border-color:#38bdf8;color:#bae6fd}"
  "input[type='text'],input[type='url'],input[type='number'],textarea{width:100%;padding:9px;border-radius:2px;border:1px solid #38bdf8;background:#09090b;color:#f5f5f4;font-family:monospace;font-size:15px}"
  ".urow{display:flex;gap:8px;margin-bottom:14px}.urow button{white-space:nowrap}"
  "textarea{height:80px;margin-bottom:10px}"
  "details{background:#111217;border:1.5px solid #52525b;border-left:4px solid #dc2626;border-radius:3px;padding:10px 12px;margin-bottom:12px;font-size:.83rem;color:#e7e5e4;font-family:sans-serif}"
  "summary{cursor:pointer;font-weight:800;color:#38bdf8}ol{margin:8px 0 4px 18px;padding:0;line-height:1.5}"

  // Live Status Tile Grid
  ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(160px,1fr));gap:10px}"
  ".tile{background:#111217;border:2px solid #3f3f46;border-radius:3px;padding:12px 8px;text-align:center;display:flex;flex-direction:column;align-items:center;justify-content:space-between}"
  ".tile.online{border-color:#38bdf8;box-shadow:0 0 14px rgba(56,189,248,.4);background:#0a1524}"
  ".tile.offline{opacity:.68}"
  ".bulb-ico{font-size:1.55rem;margin-bottom:4px;display:block}"
  ".tname{font-weight:600;font-size:.74rem;color:#fff;margin-bottom:3px;line-height:1.25;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-family:sans-serif}"
  ".tip{font-size:.68rem;color:#a8a29e;margin-bottom:5px;font-family:monospace}"
  ".tstat{display:inline-block;padding:2px 7px;border-radius:999px;font-size:.64rem;font-weight:700;margin-bottom:8px}"
  ".tile.online .tstat{background:rgba(56,189,248,.22);color:#bae6fd}"
  ".tile.offline .tstat{background:rgba(158,158,158,.2);color:#9e9e9e}"
  ".tile-actions{display:flex;gap:5px;width:100%}"
  ".tile-test{flex:1;padding:5px 6px;background:#0f172a;border:1px solid #38bdf8;color:#ffd54f;border-radius:2px;display:flex;align-items:center;justify-content:center;gap:4px}"
  ".tile-ren{padding:5px 8px;display:inline-flex;align-items:center;justify-content:center;border-radius:2px}"
  ".tile-ren-box{width:100%;margin-top:6px;display:flex;flex-direction:column;gap:4px}"
  ".tile-ren-box input{padding:5px 6px;font-size:.78rem;font-family:sans-serif}"
  ".tile-ren-btns{display:flex;gap:4px}"
  ".tile-ren-btns button{flex:1;padding:4px 6px;font-size:.66rem}"

  // Photolux Mark II Hardware Illustration Styles + 20x20 Multi-Color Swatch Strip
  ".chassis{background:repeating-linear-gradient(135deg,#18181b 0px,#18181b 12px,#202025 12px,#202025 24px);"
  "border:3px solid #3a3a42;border-radius:18px;padding:16px;max-width:560px;margin:0 auto 16px auto;"
  "box-shadow:0 14px 32px rgba(0,0,0,.7),inset 0 1px 0 rgba(255,255,255,.08)}"
  ".hw-tbl{width:100%;border-collapse:separate;border-spacing:6px;table-layout:fixed}"
  ".hw-tbl td{border:none;padding:0;vertical-align:middle;text-align:center}"
  ".keycap{height:80px;border-radius:8px;display:flex;flex-direction:column;justify-content:space-between;align-items:center;"
  "padding:6px 3px;position:relative;transition:transform .12s,box-shadow .12s}"
  ".key-set{cursor:pointer;border:2px solid rgba(255,255,255,.25);box-shadow:0 5px 0 rgba(0,0,0,.55)}"
  ".key-set:hover{transform:translateY(-2px)}"
  ".key-set.selected{outline:3px solid #ffd54f;outline-offset:2px}"
  ".k-red{background:linear-gradient(180deg,#e53935,#b71c1c);color:#fff}"
  ".k-grn{background:linear-gradient(180deg,#2e7d32,#1b5e20);color:#fff}"
  ".k-blu{background:linear-gradient(180deg,#1e88e5,#0d47a1);color:#fff}"
  ".k-wht{background:linear-gradient(180deg,#f5f5f5,#cfd8dc);color:#111}"
  ".k-gry{background:linear-gradient(180deg,#52525b,#27272a);color:#f4f4f5}"
  ".k-led{width:8px;height:8px;border-radius:50%;background:#ff1744;border:1px solid #300;box-shadow:0 0 6px #ff1744}"
  ".klbl{font-size:.7rem;font-weight:800;letter-spacing:.02em;text-transform:uppercase}"
  ".ksub{font-size:.54rem;line-height:1.2;opacity:.92;font-family:monospace}"
  ".swatch-strip{display:flex;justify-content:center;align-items:center;gap:4px;margin-top:6px;min-height:22px}"
  ".mini-swatch{width:20px;height:20px;border-radius:4px;border:1.5px solid rgba(255,255,255,.5);cursor:pointer;flex-shrink:0;transition:transform .1s,box-shadow .1s}"
  ".mini-swatch:hover{transform:scale(1.12)}"
  ".mini-swatch.active-slot{outline:2px solid #ffd54f;outline-offset:1px;box-shadow:0 0 6px rgba(255,213,79,.85)}"
  ".key-locked{background:#2a2a2e;border:1px solid #3c3c42;color:#666;opacity:.45;cursor:not-allowed;height:44px;font-size:.68rem;font-weight:600}"
  ".rocker-pair{display:flex;flex-direction:column;gap:8px;justify-content:center}"
  ".rocker-locked{background:#2d2d32;border:1px solid #404046;color:#777;opacity:.45;cursor:not-allowed;height:44px;border-radius:6px;font-size:.68rem;font-weight:700;display:flex;align-items:center;justify-content:center}"
  ".jewel-ring{width:76px;height:76px;border-radius:50%;background:radial-gradient(circle,#26262b 35%,#141417 75%);"
  "border:3px solid #38383f;margin:0 auto;display:flex;align-items:center;justify-content:center;opacity:.5;position:relative}"
  ".jewel-dot{width:9px;height:9px;border-radius:50%;background:#555;position:absolute}"

  // Slot Selector Bar & Spectrum Sliders
  ".slot-bar{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:8px;margin-top:8px;padding-bottom:8px;border-bottom:1px solid #34343a}"
  ".slot-pills{display:flex;align-items:center;gap:6px;flex-wrap:wrap}"
  ".slot-pill{display:inline-flex;align-items:center;gap:5px;padding:4px 9px;border-radius:4px;background:#1c1d24;border:1.5px solid #4a4a52;color:#ddd;font-size:.74rem;font-weight:700;cursor:pointer;text-transform:none}"
  ".slot-pill.active{border-color:#ffd54f;background:#262833;color:#ffd54f}"
  ".slot-dot{width:12px;height:12px;border-radius:3px;border:1px solid rgba(255,255,255,.5);display:inline-block}"
  ".cfg-panel{background:#111217;border:1.5px solid #52525b;border-left:4px solid #dc2626;border-radius:3px;padding:14px;font-family:sans-serif}"
  ".p-box{background:#161820;border:1px solid #34343a;border-radius:4px;padding:10px}"
  ".p-box label{display:flex;justify-content:space-between;align-items:center;font-size:.78rem;color:#bbb;margin-bottom:6px;font-weight:600;flex-wrap:wrap;gap:4px}"
  ".spec-stage{display:flex;align-items:stretch;gap:12px;height:165px;margin-top:8px;user-select:none}"
  ".grad-wrap{position:relative;flex:1;height:100%;border-radius:8px;overflow:hidden;border:1px solid #555;cursor:crosshair;touch-action:none}"
  "#gradCanvas{width:100%;height:100%;display:block}"
  ".grad-cursor{position:absolute;width:16px;height:16px;border-radius:50%;border:2px solid #fff;box-shadow:0 0 4px #000,inset 0 0 2px #000;transform:translate(-50%,-50%);pointer-events:none}"
  ".vbar-col{display:flex;flex-direction:column;align-items:center;width:34px;flex-shrink:0}"
  ".vbar-lbl{font-size:.62rem;font-weight:700;color:#aaa;text-transform:uppercase;margin-bottom:4px;letter-spacing:.04em}"
  ".vbar-track{position:relative;width:22px;flex:1;border-radius:5px;border:1px solid #666;cursor:ns-resize;touch-action:none}"
  ".vbar-arrows{position:absolute;left:-7px;right:-7px;top:0%;height:0;pointer-events:none}"
  ".vbar-arrows::before{content:'';position:absolute;left:0;top:-5px;border-top:5px solid transparent;border-bottom:5px solid transparent;border-left:6px solid #f5f5f7}"
  ".vbar-arrows::after{content:'';position:absolute;right:0;top:-5px;border-top:5px solid transparent;border-bottom:5px solid transparent;border-right:6px solid #f5f5f7}"
  ".swatch-bar{display:flex;align-items:center;gap:10px;margin-top:10px}"
  ".swatch-box{width:40px;height:40px;border-radius:6px;border:1px solid #555;flex-shrink:0}"
  ".ov-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(88px,1fr));gap:8px;margin-top:10px}"
  ".ov-grid label{display:block;font-size:.72rem;color:#aaa;margin-bottom:4px}"
  ".save-status{font-size:.82rem;color:#81c784;font-weight:600;margin-top:12px;margin-bottom:6px;min-height:1.1em;display:flex;align-items:center;gap:6px;flex-wrap:wrap}"
  ".warn-note{margin-top:10px;padding:8px 11px;border-radius:3px;background:rgba(249,115,22,.14);border:1px solid #f97316;color:#fed7aa;font-size:.8rem;line-height:1.4;font-family:sans-serif}"
  ".warn-note a{color:#38bdf8;font-weight:600;text-decoration:underline;cursor:pointer}"
  "</style></head><body><div class='wrap'>"

  // CRITICAL BACKEND CONNECTION ERROR BANNER
  "<div class='conn-err-banner' id='connErrBanner'>"
    "<span class='err-badge' style='width:22px;height:22px;font-size:.9rem'>!</span>"
    "<div><strong>Critical Connection Error:</strong> Cannot reach the Photolux device server. If you renamed the hostname or rebooted Photolux, close this outdated tab and open the new <code>.local</code> or IP address.</div>"
  "</div>"

  // TOP ROW: MAIN HEADER CARD + NARROW VERTICAL THEME BOX ON THE RIGHT
  "<div class='top-row'>"
    "<div class='card hdr'><div>"
      "<div class='plx-logo' data-w='200px'></div>"
      "<div class='meta' id='meta'>Loading device info...</div>"
      "<div id='hostRenameBox' style='display:none;margin-top:8px'>"
        "<div style='display:flex;align-items:center;gap:6px;flex-wrap:wrap'>"
          "<div class='host-pill'>"
            "<input type='text' id='hostIn' maxlength='32' placeholder='regula-1'>"
            "<span class='host-suffix'>.local</span>"
          "</div>"
          "<button style='padding:6px 10px;font-size:.78rem' onclick='saveNewHost()'>Save</button>"
          "<button class='sec' style='padding:6px 10px;font-size:.78rem' onclick='toggleHostRename(false)'>Cancel</button>"
        "</div>"
        "<div id='hostHint' style='font-size:.72rem;color:#999;margin-top:4px'>Letters, numbers, and hyphens only. <code>.local</code> is added automatically.</div>"
      "</div>"
    "</div>"
    "<div class='btns'>"
      "<button class='dng' onclick='resetWifi()'>Reset Wi-Fi</button>"
    "</div></div>"

    "<div class='theme-box' aria-label='Theme Selector'>"
      "<div class='theme-box-lbl'>Themes</div>"
      "<button id='luxBtn' onclick='setThemeMode(\"default\")' title='Switch to Lux Theme'>Lux</button>"
      "<button id='retroBtn' onclick='setThemeMode(\"retro80\")' title='Switch to 80s Synthwave Theme'>80s</button>"
      "<button id='lcarsBtn' onclick='setThemeMode(\"lcars\")' title='Switch to LCARS Interface'>LCARS</button>"
      "<button id='dosBtn' onclick='setThemeMode(\"dos\")' title='Switch to MS-DOS Terminal Theme'>C:\\&gt;</button>"
      "<button id='win31Btn' onclick='setThemeMode(\"win31\")' title='Switch to Windows 3.1 Theme'>3.1</button>"
      "<button id='mac7Btn' onclick='setThemeMode(\"mac7\")' title='Switch to Classic Mac OS Theme'>Mac</button>"
      "<button id='blackAlbumBtn' onclick='setThemeMode(\"blackalbum\")' title='Switch to Metallica Black Album Theme'>Snake</button>"
    "</div>"
  "</div>"

  "<div class='tabs'>"
  "<button class='tab active' id='tabBtn0' onclick='showTab(0)'>1. Discovery &amp; Import</button>"
  "<button class='tab' id='tabBtn1' onclick='showTab(1)'>2. Device Directory (<span id='dirCnt'>0</span>)</button>"
  "<button class='tab' id='tabBtn2' onclick='showTab(2)'>3. Live Status (<span id='statCnt'>0</span>)</button>"
  "<button class='tab' id='tabBtn3' onclick='showTab(3)'>4. Controller Setup</button>"
  "</div>"

  // TAB 1: DISCOVERY & IMPORT
  "<div class='pane active' id='pane0'>"
  "<div class='card'>"
  "<div class='sec-hdr'><h3>Discovered Devices</h3><div class='btns'><button id='scanBtn' onclick='scanLan()'>Scan &amp; Resolve IPs</button><button class='sec' onclick='clearDevices()'>Clear Catalog</button></div></div>"
  "<div class='guide'>Review the device list below. If all your devices are available, proceed to the <strong>Device Directory</strong>. If not, rescan and consider importing using the controls below. If your custom bulb names are not showing (only device IDs appear), continue below to import the WiZ v2 JSON to load their proper names.</div>"
  "<div class='radar-box' id='radarBox'>"
    "<div class='radar-grid'></div>"
    "<div class='radar-beam'></div>"
    "<div class='radar-label'>SCANNING NETWORK...</div>"
  "</div>"
  "<div class='bar' id='bar'>Loading Photolux device catalog...</div>"
  "<div id='tbl'></div>"
  "</div>"

  "<div class='opt-note'><strong>Optional Cloud Import:</strong> Importing via the WiZ v2 local integration below is completely optional and is only needed if the local network scan above does not find all of your devices (for example, if some lights were powered off at the wall switch during the scan).</div>"

  "<div class='card'><h3>Import &amp; Save from WiZ v2 Local Integration</h3>"
  "<details><summary>How to get the shareable JSON link from the WiZ v2 app</summary><ol>"
  "<li>Open the <strong>WiZ v2</strong> mobile app and confirm you are signed into your Home.</li>"
  "<li>Tap <strong>Settings</strong> (gear icon in the bottom bar or top-right).</li>"
  "<li>Scroll down and tap <strong>Integrations</strong> (or <strong>Local Integrations</strong>).</li>"
  "<li>Tap <strong>Local communication</strong> / <strong>Generate local config link</strong>.</li>"
  "<li>Copy the generated <code>https://...</code> AWS link (or copy the JSON on that page) and paste it below.</li>"
  "</ol></details>"
  "<div style='font-size:.82rem;color:#aaa;margin-bottom:6px;font-family:sans-serif'>Option A: Paste Shareable AWS Link (URL)</div>"
  "<div class='urow'><input type='url' id='urlIn' placeholder='https://...amazonaws.com/...json'>"
  "<button id='urlBtn' onclick='fetchUrl()'>Fetch &amp; Save</button></div>"
  "<div style='font-size:.82rem;color:#aaa;margin-bottom:6px;font-family:sans-serif'>Option B: Paste Raw JSON Directly</div>"
  "<textarea id='jsonIn' placeholder='Paste WiZ v2 JSON here...'></textarea>"
  "<button class='sec' id='jsonBtn' onclick='saveRawJson()'>Extract &amp; Save JSON</button>"
  "<div class='imp-status' id='impStatusBox'></div>"
  "</div>"
  "<button class='next-btn' onclick='showTab(1)'>Next: Device Directory &rarr;</button>"
  "</div>"

  // TAB 2: DEVICE DIRECTORY
  "<div class='pane' id='pane1'>"
  "<div class='card'>"
  "<div class='sec-hdr'><h3>Available Devices (Resolved IPs)</h3><button class='sec' id='addAllBtn' onclick='addAllDevices()'>Add All</button></div>"
  "<div class='bar' id='dirBar'>Tap the test icon to verify an online device, or <strong>+</strong> / <strong>Add All</strong> to pair with Photolux.</div>"
  "<div id='dirTbl'></div></div>"
  "<div class='card'>"
  "<div class='sec-hdr'><h3>Added Devices (Saved on Photolux)</h3><button class='dng' onclick='clearAddedDevices()'>Clear Added</button></div>"
  "<div class='bar' id='addedBar'>Changes are written to Photolux in real time.</div>"
  "<div id='addedTbl'></div></div>"
  "<button class='next-btn' onclick='showTab(2)'>Next: Live Status &rarr;</button>"
  "</div>"

  // TAB 3: LIVE STATUS ICON GRID
  "<div class='pane' id='pane2'>"
  "<div class='card hdr'><div><h3>Active Devices Status</h3><div class='meta' id='statusMeta'>Visual status of devices paired with Photolux</div></div>"
  "<button id='pingBtn' onclick='refreshLiveStatus()'>Refresh Status</button></div>"
  "<div class='card'><div id='statusGrid'></div></div>"
  "<button class='next-btn' onclick='showTab(3)'>Next: Controller Setup &rarr;</button>"
  "</div>"

  // TAB 4: CONTROLLER SETUP (HARDWARE BUTTON MAPPING — 4 PRESETS PER BUTTON)
  "<div class='pane' id='pane3'>"
  "<div class='card'><h3>Hardware Button Mapping</h3>"
  "<div class='bar'>Tap any of the switches and squares below them to assign up to four presets per button.</div>"

  "<div class='chassis'>"
  "<table class='hw-tbl'>"
  "<tr>"
  "<td style='width:20%'><div class='keycap key-set k-red selected' id='hwBtn0' onclick='selectHwBtn(0)'>"
    "<span class='klbl' id='hwLbl0'>RED</span><span class='ksub' id='hwSub0'>Color 1/4<br>Dim:70%</span><span class='k-led'></span>"
  "</div><div class='swatch-strip' id='swStrip0'></div></td>"
  "<td style='width:20%'><div class='keycap key-set k-grn' id='hwBtn1' onclick='selectHwBtn(1)'>"
    "<span class='klbl' id='hwLbl1'>GREEN</span><span class='ksub' id='hwSub1'>Color 1/4<br>Dim:60%</span><span class='k-led'></span>"
  "</div><div class='swatch-strip' id='swStrip1'></div></td>"
  "<td style='width:20%'><div class='keycap key-set k-blu' id='hwBtn2' onclick='selectHwBtn(2)'>"
    "<span class='klbl' id='hwLbl2'>BLUE</span><span class='ksub' id='hwSub2'>Color 1/4<br>Dim:58%</span><span class='k-led'></span>"
  "</div><div class='swatch-strip' id='swStrip2'></div></td>"
  "<td style='width:20%'><div class='keycap key-set k-wht' id='hwBtn3' onclick='selectHwBtn(3)'>"
    "<span class='klbl' id='hwLbl3'>WHITE</span><span class='ksub' id='hwSub3'>Color 1/4<br>Dim:77%</span><span class='k-led'></span>"
  "</div><div class='swatch-strip' id='swStrip3'></div></td>"
  "<td style='width:20%' rowspan='2'><div class='rocker-pair'>"
    "<div class='rocker-locked' title='Fixed function: Dim Up'>DIM +</div>"
    "<div class='rocker-locked' title='Fixed function: Dim Down'>DIM &minus;</div>"
  "</div></td>"
  "</tr>"

  "<tr>"
  "<td colspan='4'><div class='plx-logo' data-w='100%'></div></td>"
  "</tr>"

  "<tr>"
  "<td colspan='2'><div class='jewel-ring' title='Status Ring (Auto-Mirrors Active Devices)'>"
    "<div class='jewel-dot'></div>"
    "<div class='jewel-dot' style='transform:translate(0,-22px)'></div>"
    "<div class='jewel-dot' style='transform:translate(19px,-11px)'></div>"
    "<div class='jewel-dot' style='transform:translate(19px,11px)'></div>"
    "<div class='jewel-dot' style='transform:translate(0,22px)'></div>"
    "<div class='jewel-dot' style='transform:translate(-19px,11px)'></div>"
    "<div class='jewel-dot' style='transform:translate(-19px,-11px)'></div>"
  "</div></td>"
  "<td><div class='keycap key-locked' title='Fixed function: Power On'>ON</div></td>"
  "<td><div class='keycap key-locked' title='Fixed function: Night Light'>SLEEP</div></td>"
  "<td><div class='keycap key-locked' title='Fixed function: Power Off'>OFF</div></td>"
  "</tr>"
  "</table>"
  "</div>"

  "<div class='cfg-panel'>"
  "<div class='slot-bar'>"
    "<strong id='cfgTitle' style='color:#fff;font-size:.95rem'>Editing Button 1 — Preset 1 of 4</strong>"
    "<div class='slot-pills' id='slotPills'></div>"
  "</div>"

  "<div class='p-box' style='margin-top:10px'>"
    "<label>"
      "<span>Color, White &amp; Brightness</span>"
      "<span><code id='hexReadout'>#FE004D</code> &middot; <span id='dimReadout'>70%</span> &middot; W:<span id='wReadout'>43</span></span>"
    "</label>"
    "<div class='spec-stage'>"
      "<div class='grad-wrap' id='gradWrap'>"
        "<canvas id='gradCanvas' width='320' height='165'></canvas>"
        "<div class='grad-cursor' id='gradCursor' style='left:94.9%;top:33.3%'></div>"
      "</div>"
      "<div class='vbar-col' title='Hue to Pure White'>"
        "<span class='vbar-lbl'>White</span>"
        "<div class='vbar-track' id='wBarTrack'>"
          "<div class='vbar-arrows' id='wBarCursor' style='top:16.9%'></div>"
        "</div>"
      "</div>"
      "<div class='vbar-col' title='Brightness (100% to 10%)'>"
        "<span class='vbar-lbl'>Dim</span>"
        "<div class='vbar-track' id='dimBarTrack'>"
          "<div class='vbar-arrows' id='dimBarCursor' style='top:33.3%'></div>"
        "</div>"
      "</div>"
    "</div>"
    "<div class='swatch-bar'>"
      "<div class='swatch-box' id='swatchPreview' style='background:#FE004D'></div>"
      "<div style='flex:1'><label style='margin-bottom:2px'><span>Button Label</span></label><input type='text' id='cfgLabel' maxlength='12' oninput='onLabelInput()'></div>"
    "</div>"
  "</div>"

  "<details style='margin-top:10px;margin-bottom:0'>"
    "<summary>Decimal &amp; Hex Overrides (R, G, B, W, Dim)</summary>"
    "<div class='ov-grid'>"
      "<div><label>Hex (#RRGGBB)</label><input type='text' id='cfgHex' maxlength='7' placeholder='#FE004D' oninput='onHexOverride()'></div>"
      "<div><label>Red (0-255)</label><input type='number' id='cfgR' min='0' max='255' oninput='onDecimalOverride()'></div>"
      "<div><label>Green (0-255)</label><input type='number' id='cfgG' min='0' max='255' oninput='onDecimalOverride()'></div>"
      "<div><label>Blue (0-255)</label><input type='number' id='cfgB' min='0' max='255' oninput='onDecimalOverride()'></div>"
      "<div><label>White (0-255)</label><input type='number' id='cfgW' min='0' max='255' oninput='onDecimalOverride()'></div>"
      "<div><label>Dim (10-100%)</label><input type='number' id='cfgDim' min='10' max='100' oninput='onDecimalOverride()'></div>"
    "</div>"
  "</details>"

  "<div class='save-status' id='cfgStatus'>Saved on Photolux</div>"
  "<div style='display:flex;gap:8px;flex-wrap:wrap'>"
    "<button onclick='saveCtrlButton()'>Save to Photolux</button>"
    "<button class='sec' id='testBtn' onclick='testCtrlButton()'>Test on Active Devices</button>"
    "<button class='sec' onclick='downloadColorConfig()'>Download Configuration</button>"
    "<button class='sec' onclick='triggerUploadColorConfig()'>Upload Configuration</button>"
    "<input type='file' id='cfgUploadInput' accept='.json,application/json' style='display:none' onchange='handleUploadColorConfig(event)'>"
  "</div>"
  "<div class='warn-note' id='noDevNotice'>No active devices configured yet. <a onclick='showTab(1)'>Add devices in the Device Directory</a> before testing presets.</div>"
  "</div>"
  "</div></div>"

  "</div><script>"
  "var catalogList=[],addedList=[],failedIps={},currentHost='',activeTab=0,j1Shorted=false,renamingIp='';"
  "var BUTTON_KEYS=['button1','button2','button3','button4'];"
  "var DEFAULT_COLOR_NAMES=['Red','Green','Blue','White'];"
  "var buttonConfig={"
    "button1:{label:'Button 1',slots:[{r:254,g:0,b:77,w:43,dimming:70},{r:254,g:0,b:166,w:58,dimming:30},{r:254,g:224,b:193,w:0,dimming:77},{r:254,g:11,b:0,w:0,dimming:38}]},"
    "button2:{label:'Button 2',slots:[{r:0,g:237,b:254,w:1,dimming:60},{r:0,g:254,b:140,w:41,dimming:66},{r:0,g:255,b:95,w:0,dimming:100},{r:0,g:254,b:140,w:41,dimming:65}]},"
    "button3:{label:'Button 3',slots:[{r:0,g:173,b:254,w:0,dimming:58},{r:0,g:170,b:255,w:0,dimming:100},{r:0,g:60,b:254,w:0,dimming:32},{r:0,g:254,b:121,w:0,dimming:19}]},"
    "button4:{label:'Button 4',slots:[{r:243,g:0,b:254,w:189,dimming:77},{r:0,g:254,b:214,w:111,dimming:61},{r:0,g:200,b:254,w:79,dimming:92},{r:193,g:254,b:0,w:206,dimming:54}]}"
  "};"
  "var selBtnIdx=0,selSlotIdx=0;"
  "var PENCIL_SVG='<svg viewBox=\"0 0 24 24\" width=\"13\" height=\"13\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2.2\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"display:block\"><path d=\"M12 20h9\"/><path d=\"M16.5 3.5a2.121 2.121 0 0 1 3 3L7 19l-4 1 1-4L16.5 3.5z\"/></svg>';"
  "var TEST_BULB_SVG='<svg viewBox=\"0 0 24 24\" width=\"16\" height=\"16\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"display:block;margin:0 auto\">'"
    "+'<path d=\"M12 2v2M4.93 4.93l1.41 1.41M2 12h2M20 12h2M17.66 6.34l1.41-1.41\"/>'"
    "+'<path d=\"M9 18h6M10 21h4\"/>'"
    "+'<path d=\"M8.5 14.5A5.5 5.5 0 1 1 15.5 14.5c-.6.6-1 1.4-1 2.5h-5c0-1.1-.4-1.9-1-2.5z\"/>'"
    "+'<path d=\"M10.2 11.8l1.3 1.3 2.6-2.6\" stroke=\"#81c784\" stroke-width=\"2.2\"/>'"
    "+'</svg>';"
  "function setBackendConnected(ok){"
    "var b=document.getElementById('connErrBanner');"
    "if(b)b.classList.toggle('active',!ok);"
  "}"
  "async function apiFetch(url,opts){"
    "var ctrl=new AbortController();"
    "var tid=setTimeout(function(){ctrl.abort();},18000);"
    "var merged=Object.assign({},opts||{},{signal:ctrl.signal});"
    "try{"
      "var r=await fetch(url,merged);"
      "clearTimeout(tid);"
      "setBackendConnected(true);"
      "return r;"
    "}catch(e){"
      "clearTimeout(tid);"
      "setBackendConnected(false);"
      "throw e;"
    "}"
  "}"
  "function renderLogos(){"
    "document.querySelectorAll('.plx-logo').forEach(function(el){"
      "var w=el.dataset.w||'200px';"
      "el.innerHTML='<svg viewBox=\"0 0 360 112\" style=\"width:'+w+';display:block;border-radius:8px;border:1px solid #333\" xmlns=\"http://www.w3.org/2000/svg\">'"
        "+'<rect width=\"360\" height=\"112\" rx=\"10\" fill=\"#0d0d0f\"/>'"
        "+'<text x=\"20\" y=\"54\" fill=\"#f5f5f7\" font-family=\"Arial Black,Impact,sans-serif\" font-weight=\"900\" font-style=\"italic\" font-size=\"43\" letter-spacing=\"2\">PHOTOLUX</text>'"
        "+'<rect x=\"20\" y=\"62\" width=\"320\" height=\"3\" fill=\"#d32f2f\"/><rect x=\"20\" y=\"68\" width=\"320\" height=\"3\" fill=\"#d32f2f\"/><rect x=\"20\" y=\"74\" width=\"320\" height=\"3\" fill=\"#d32f2f\"/>'"
        "+'<g transform=\"translate(36,94)\" stroke=\"#e0e0e0\" stroke-width=\"1.6\" fill=\"none\"><ellipse rx=\"13\" ry=\"5\"/><ellipse rx=\"13\" ry=\"5\" transform=\"rotate(60)\"/><ellipse rx=\"13\" ry=\"5\" transform=\"rotate(120)\"/><circle r=\"2\" fill=\"#e0e0e0\"/></g>'"
        "+'<text x=\"340\" y=\"101\" text-anchor=\"end\" fill=\"#e0e0e0\" font-family=\"Arial Black,sans-serif\" font-weight=\"900\" font-style=\"italic\" font-size=\"18\" letter-spacing=\"1.5\">MARK II</text>'"
        "+'</svg>';"
    "});"
  "}"
  "var THEMES=['retro80','lcars','dos','win31','mac7','blackalbum'];"
  "function applyThemeClass(mode){"
    "THEMES.forEach(function(t){document.body.classList.remove(t);});"
    "if(THEMES.indexOf(mode)!==-1)document.body.classList.add(mode);"
    "var btnMap={"
      "luxBtn:'default',"
      "retroBtn:'retro80',"
      "lcarsBtn:'lcars',"
      "dosBtn:'dos',"
      "win31Btn:'win31',"
      "mac7Btn:'mac7',"
      "blackAlbumBtn:'blackalbum'"
    "};"
    "Object.keys(btnMap).forEach(function(id){"
      "var el=document.getElementById(id);"
      "if(el)el.classList.toggle('active-theme',mode===btnMap[id]);"
    "});"
  "}"
  "function applySavedTheme(){"
    "var saved=localStorage.getItem('photolux_theme')||'default';"
    "if(saved!=='default'&&THEMES.indexOf(saved)===-1){"
      "saved='default';"
      "localStorage.setItem('photolux_theme','default');"
    "}"
    "applyThemeClass(saved);"
  "}"
  "function setThemeMode(target){"
    "var cur=localStorage.getItem('photolux_theme')||'default';"
    "var next=(target==='default'||cur===target)?'default':target;"
    "localStorage.setItem('photolux_theme',next);"
    "applyThemeClass(next);"
  "}"
  "function clamp(v,mn,mx){v=parseInt(v,10);if(isNaN(v))v=mn;return Math.max(mn,Math.min(mx,v));}"
  "function toHex(n){return clamp(n,0,255).toString(16).padStart(2,'0').toUpperCase();}"
  "function rgbToHex(r,g,b){return '#'+toHex(r)+toHex(g)+toHex(b);}"
  "function rgbToHueRatio(r,g,b){"
    "var rn=r/255,gn=g/255,bn=b/255;"
    "var max=Math.max(rn,gn,bn),min=Math.min(rn,gn,bn),d=max-min;"
    "if(d===0)return 0;"
    "var h=0;"
    "if(max===rn)h=((gn-bn)/d)%6;"
    "else if(max===gn)h=(bn-rn)/d+2;"
    "else h=(rn-gn)/d+4;"
    "h=h/6;if(h<0)h+=1;"
    "return h;"
  "}"
  "function updateGradientCursorFromSlot(slot){"
    "var hRatio=rgbToHueRatio(slot.r,slot.g,slot.b);"
    "var yRatio=(100-clamp(slot.dimming,10,100))/90;"
    "var curEl=document.getElementById('gradCursor');"
    "if(curEl){"
      "curEl.style.left=(hRatio*100)+'%';"
      "curEl.style.top=(yRatio*100)+'%';"
    "}"
  "}"
  "function ensureFourSlots(b){"
    "if(!b.slots)b.slots=[];"
    "while(b.slots.length<4){"
      "var prev=b.slots.length?b.slots[b.slots.length-1]:{r:255,g:255,b:255,w:0,dimming:100};"
      "b.slots.push({r:prev.r,g:prev.g,b:prev.b,w:prev.w,dimming:prev.dimming});"
    "}"
    "if(b.slots.length>4)b.slots.length=4;"
  "}"
  "function getBtnObj(idx){"
    "var key=BUTTON_KEYS[clamp(idx,0,3)];"
    "if(!buttonConfig[key])buttonConfig[key]={label:'Button '+(idx+1),slots:[]};"
    "ensureFourSlots(buttonConfig[key]);"
    "return buttonConfig[key];"
  "}"
  "function slotCssColor(s){"
    "var wRatio=s.w/255;"
    "var visR=Math.round(s.r*(1-wRatio)+255*wRatio);"
    "var visG=Math.round(s.g*(1-wRatio)+248*wRatio);"
    "var visB=Math.round(s.b*(1-wRatio)+230*wRatio);"
    "var dimScale=Math.max(0.28,s.dimming/100);"
    "return 'rgb('+Math.round(visR*dimScale)+','+Math.round(visG*dimScale)+','+Math.round(visB*dimScale)+')';"
  "}"
  "function currentSlot(){"
    "var b=getBtnObj(selBtnIdx);"
    "selSlotIdx=clamp(selSlotIdx,0,3);"
    "return b.slots[selSlotIdx];"
  "}"
  "function initGradientCanvas(){"
    "var c=document.getElementById('gradCanvas'),ctx=c.getContext('2d');"
    "var hGrad=ctx.createLinearGradient(0,0,c.width,0);"
    "hGrad.addColorStop(0,'#ff0000');hGrad.addColorStop(0.17,'#ffff00');hGrad.addColorStop(0.33,'#00ff00');"
    "hGrad.addColorStop(0.5,'#00ffff');hGrad.addColorStop(0.67,'#0000ff');hGrad.addColorStop(0.83,'#ff00ff');hGrad.addColorStop(1,'#ff0000');"
    "ctx.fillStyle=hGrad;ctx.fillRect(0,0,c.width,c.height);"
    "var vGrad=ctx.createLinearGradient(0,0,0,c.height);"
    "vGrad.addColorStop(0,'rgba(0,0,0,0)');vGrad.addColorStop(1,'rgba(0,0,0,0.88)');"
    "ctx.fillStyle=vGrad;ctx.fillRect(0,0,c.width,c.height);"

    "var wrap=document.getElementById('gradWrap'),dragSpec=false;"
    "function pickSpectrum(clientX,clientY){"
      "var rect=c.getBoundingClientRect();"
      "var x=Math.max(0,Math.min(rect.width-1,clientX-rect.left));"
      "var y=Math.max(0,Math.min(rect.height-1,clientY-rect.top));"
      "var cx=Math.floor((x/rect.width)*c.width);"
      "var px=ctx.getImageData(cx,0,1,1).data;"
      "var cur=currentSlot();"
      "cur.r=px[0];cur.g=px[1];cur.b=px[2];"
      "var yRatio=y/rect.height;"
      "cur.dimming=clamp(Math.round(100-yRatio*90),10,100);"
      "document.getElementById('gradCursor').style.left=((x/rect.width)*100)+'%';"
      "document.getElementById('gradCursor').style.top=(yRatio*100)+'%';"
      "document.getElementById('cfgStatus').style.color='#81c784';"
      "document.getElementById('cfgStatus').textContent='Unsaved changes';"
      "renderHardwareUi();"
    "}"
    "wrap.addEventListener('pointerdown',function(e){dragSpec=true;wrap.setPointerCapture(e.pointerId);pickSpectrum(e.clientX,e.clientY);});"
    "wrap.addEventListener('pointermove',function(e){if(dragSpec)pickSpectrum(e.clientX,e.clientY);});"
    "wrap.addEventListener('pointerup',function(){dragSpec=false;});"

    "var wTrack=document.getElementById('wBarTrack'),dragW=false;"
    "function pickWhiteBar(clientY){"
      "var rect=wTrack.getBoundingClientRect();"
      "var y=Math.max(0,Math.min(rect.height,clientY-rect.top));"
      "var ratio=y/rect.height;"
      "currentSlot().w=clamp(Math.round(ratio*255),0,255);"
      "document.getElementById('cfgStatus').style.color='#81c784';"
      "document.getElementById('cfgStatus').textContent='Unsaved changes';"
      "renderHardwareUi();"
    "}"
    "wTrack.addEventListener('pointerdown',function(e){dragW=true;wTrack.setPointerCapture(e.pointerId);pickWhiteBar(e.clientY);});"
    "wTrack.addEventListener('pointermove',function(e){if(dragW)pickWhiteBar(e.clientY);});"
    "wTrack.addEventListener('pointerup',function(){dragW=false;});"

    "var dTrack=document.getElementById('dimBarTrack'),dragD=false;"
    "function pickDimBar(clientY){"
      "var rect=dTrack.getBoundingClientRect();"
      "var y=Math.max(0,Math.min(rect.height,clientY-rect.top));"
      "var ratio=y/rect.height;"
      "currentSlot().dimming=clamp(Math.round(100-ratio*90),10,100);"
      "document.getElementById('gradCursor').style.top=(ratio*100)+'%';"
      "document.getElementById('cfgStatus').style.color='#81c784';"
      "document.getElementById('cfgStatus').textContent='Unsaved changes';"
      "renderHardwareUi();"
    "}"
    "dTrack.addEventListener('pointerdown',function(e){dragD=true;dTrack.setPointerCapture(e.pointerId);pickDimBar(e.clientY);});"
    "dTrack.addEventListener('pointermove',function(e){if(dragD)pickDimBar(e.clientY);});"
    "dTrack.addEventListener('pointerup',function(){dragD=false;});"
  "}"
  "function showTab(idx){"
    "activeTab=idx;"
    "for(var i=0;i<4;i++){"
      "document.getElementById('tabBtn'+i).classList.toggle('active',i===idx);"
      "document.getElementById('pane'+i).classList.toggle('active',i===idx);"
    "}"
    "window.scrollTo({top:0,behavior:'smooth'});"
    "if(idx===1)renderDirectory();"
    "if(idx===2){renderStatusGrid();refreshLiveStatus();}"
    "if(idx===3)renderHardwareUi();"
  "}"
  "function getDisplayButtonLabel(idx){"
    "var b=getBtnObj(idx);"
    "if(j1Shorted)return 'Button '+(idx+1);"
    "if(!b.label || /^Button [1-4]$/i.test(b.label))return DEFAULT_COLOR_NAMES[idx];"
    "return b.label;"
  "}"
  "function renderHardwareUi(){"
    "var defaultCapClasses=['k-red','k-grn','k-blu','k-wht'];"
    "for(var i=0;i<4;i++){"
      "var b=getBtnObj(i);"
      "var capEl=document.getElementById('hwBtn'+i);"
      "capEl.classList.remove('k-red','k-grn','k-blu','k-wht','k-gry');"
      "if(j1Shorted){"
        "capEl.classList.add('k-gry');"
      "}else{"
        "capEl.classList.add(defaultCapClasses[i]);"
      "}"
      "document.getElementById('hwLbl'+i).textContent=getDisplayButtonLabel(i);"
      "var activeIdx=(i===selBtnIdx)?selSlotIdx:0;"
      "var dispSlot=b.slots[activeIdx];"
      "document.getElementById('hwSub'+i).innerHTML='Color '+(activeIdx+1)+'/4<br>Dim:'+dispSlot.dimming+'%';"
      "capEl.classList.toggle('selected',i===selBtnIdx);"

      "var stripHtml='';"
      "for(var s=0;s<4;s++){"
        "var isSel=(i===selBtnIdx && s===selSlotIdx);"
        "stripHtml+='<span class=\"mini-swatch'+(isSel?' active-slot':'')+'\" style=\"background:'+slotCssColor(b.slots[s])+'\" title=\"Preset '+(s+1)+'\" onclick=\"selectHwSlot('+i+','+s+')\"></span>';"
      "}"
      "document.getElementById('swStrip'+i).innerHTML=stripHtml;"
    "}"

    "var curBtn=getBtnObj(selBtnIdx);"
    "var cur=currentSlot();"
    "var pureHex=rgbToHex(cur.r,cur.g,cur.b);"
    "var wRatio=cur.w/255;"
    "var visR=Math.round(cur.r*(1-wRatio)+255*wRatio);"
    "var visG=Math.round(cur.g*(1-wRatio)+248*wRatio);"
    "var visB=Math.round(cur.b*(1-wRatio)+230*wRatio);"
    "var dimScale=cur.dimming/100;"

    "document.getElementById('cfgTitle').textContent='Editing Button '+(selBtnIdx+1)+' ('+getDisplayButtonLabel(selBtnIdx)+') — Preset '+(selSlotIdx+1)+' of 4';"

    "var pillsHtml='';"
    "for(var s=0;s<4;s++){"
      "pillsHtml+='<button type=\"button\" class=\"slot-pill'+(s===selSlotIdx?' active':'')+'\" onclick=\"selectHwSlot('+selBtnIdx+','+s+')\"><span class=\"slot-dot\" style=\"background:'+slotCssColor(curBtn.slots[s])+'\"></span>Preset '+(s+1)+'</button>';"
    "}"
    "document.getElementById('slotPills').innerHTML=pillsHtml;"

    "var lblInput=document.getElementById('cfgLabel');"
    "lblInput.value=getDisplayButtonLabel(selBtnIdx);"
    "lblInput.disabled=j1Shorted;"

    "document.getElementById('hexReadout').textContent=pureHex;"
    "document.getElementById('dimReadout').textContent=cur.dimming+'%';"
    "document.getElementById('wReadout').textContent=cur.w;"
    "document.getElementById('swatchPreview').style.background='rgb('+Math.round(visR*dimScale)+','+Math.round(visG*dimScale)+','+Math.round(visB*dimScale)+')';"

    "updateGradientCursorFromSlot(cur);"
    "document.getElementById('wBarTrack').style.background='linear-gradient(180deg, '+pureHex+' 0%, #ffffff 100%)';"
    "document.getElementById('wBarCursor').style.top=(wRatio*100)+'%';"
    "var dimPct=((100-cur.dimming)/90)*100;"
    "document.getElementById('dimBarTrack').style.background='linear-gradient(180deg, '+pureHex+' 0%, #111114 100%)';"
    "document.getElementById('dimBarCursor').style.top=dimPct+'%';"

    "document.getElementById('cfgHex').value=pureHex;"
    "document.getElementById('cfgR').value=cur.r;"
    "document.getElementById('cfgG').value=cur.g;"
    "document.getElementById('cfgB').value=cur.b;"
    "document.getElementById('cfgW').value=cur.w;"
    "document.getElementById('cfgDim').value=cur.dimming;"

    "var hasActive=(addedList&&addedList.length>0);"
    "document.getElementById('testBtn').disabled=!hasActive;"
    "document.getElementById('noDevNotice').style.display=hasActive?'none':'block';"
  "}"
  "function selectHwBtn(idx){selBtnIdx=idx;selSlotIdx=0;document.getElementById('cfgStatus').textContent='';renderHardwareUi();}"
  "function selectHwSlot(btnIdx,slotIdx){selBtnIdx=btnIdx;selSlotIdx=slotIdx;document.getElementById('cfgStatus').textContent='';renderHardwareUi();}"
  "function onLabelInput(){"
    "if(j1Shorted)return;"
    "var b=getBtnObj(selBtnIdx);"
    "b.label=document.getElementById('cfgLabel').value.trim()||('Button '+(selBtnIdx+1));"
    "document.getElementById('hwLbl'+selBtnIdx).textContent=getDisplayButtonLabel(selBtnIdx);"
    "document.getElementById('cfgStatus').style.color='#81c784';"
    "document.getElementById('cfgStatus').textContent='Unsaved changes';"
  "}"
  "function onHexOverride(){"
    "var raw=document.getElementById('cfgHex').value.trim();"
    "if(!raw.startsWith('#'))raw='#'+raw;"
    "if(/^#[0-9A-Fa-f]{6}$/.test(raw)){"
      "var cur=currentSlot();"
      "cur.r=parseInt(raw.substr(1,2),16);"
      "cur.g=parseInt(raw.substr(3,2),16);"
      "cur.b=parseInt(raw.substr(5,2),16);"
      "document.getElementById('cfgStatus').style.color='#81c784';"
      "document.getElementById('cfgStatus').textContent='Unsaved changes';"
      "renderHardwareUi();"
      "document.getElementById('cfgHex').value=raw.toUpperCase();"
    "}"
  "}"
  "function onDecimalOverride(){"
    "var cur=currentSlot();"
    "cur.r=clamp(document.getElementById('cfgR').value,0,255);"
    "cur.g=clamp(document.getElementById('cfgG').value,0,255);"
    "cur.b=clamp(document.getElementById('cfgB').value,0,255);"
    "cur.w=clamp(document.getElementById('cfgW').value,0,255);"
    "cur.dimming=clamp(document.getElementById('cfgDim').value,10,100);"
    "document.getElementById('cfgStatus').style.color='#81c784';"
    "document.getElementById('cfgStatus').textContent='Unsaved changes';"
    "renderHardwareUi();"
  "}"
  "function buildCanonicalConfigPayload(){"
    "var out={};"
    "for(var i=0;i<4;i++){"
      "var key=BUTTON_KEYS[i];"
      "var b=getBtnObj(i);"
      "out[key]={"
        "label:b.label||('Button '+(i+1)),"
        "slots:b.slots.map(function(s){"
          "return {r:clamp(s.r,0,255),g:clamp(s.g,0,255),b:clamp(s.b,0,255),w:clamp(s.w,0,255),dimming:clamp(s.dimming,10,100)};"
        "})"
      "};"
    "}"
    "return out;"
  "}"
  "function applyCanonicalConfigObject(obj){"
    "if(!obj||typeof obj!=='object')return false;"
    "var applied=false;"
    "for(var i=0;i<4;i++){"
      "var key=BUTTON_KEYS[i];"
      "if(obj[key]&&typeof obj[key]==='object'){"
        "var src=obj[key];"
        "var target=getBtnObj(i);"
        "if(typeof src.label==='string'&&src.label.trim().length>0){"
          "target.label=src.label.trim().substring(0,12);"
        "}"
        "if(Array.isArray(src.slots)){"
          "for(var s=0;s<4&&s<src.slots.length;s++){"
            "var sl=src.slots[s]||{};"
            "target.slots[s]={"
              "r:clamp(sl.r,0,255),"
              "g:clamp(sl.g,0,255),"
              "b:clamp(sl.b,0,255),"
              "w:clamp(sl.w,0,255),"
              "dimming:clamp(sl.dimming!=null?sl.dimming:100,10,100)"
            "};"
          "}"
        "}"
        "applied=true;"
      "}"
    "}"
    "return applied;"
  "}"
  "function downloadColorConfig(){"
    "var payload=buildCanonicalConfigPayload();"
    "var jsonStr=JSON.stringify(payload,null,2);"
    "var blob=new Blob([jsonStr],{type:'application/json'});"
    "var url=URL.createObjectURL(blob);"
    "var a=document.createElement('a');"
    "a.href=url;"
    "a.download=(currentHost||'photolux')+'-config.json';"
    "document.body.appendChild(a);"
    "a.click();"
    "document.body.removeChild(a);"
    "setTimeout(function(){URL.revokeObjectURL(url);},1000);"
    "var st=document.getElementById('cfgStatus');"
    "st.style.color='#81c784';"
    "st.textContent='Downloaded configuration JSON.';"
  "}"
  "function triggerUploadColorConfig(){"
    "var inp=document.getElementById('cfgUploadInput');"
    "inp.value='';"
    "inp.click();"
  "}"
  "function handleUploadColorConfig(e){"
    "var file=e.target.files&&e.target.files[0];"
    "if(!file)return;"
    "var st=document.getElementById('cfgStatus');"
    "var reader=new FileReader();"
    "reader.onload=function(ev){"
      "try{"
        "var parsed=JSON.parse(ev.target.result);"
        "if(!applyCanonicalConfigObject(parsed)){"
          "throw new Error('JSON must contain button1 through button4 entries.');"
        "}"
        "renderHardwareUi();"
        "st.style.color='#81c784';"
        "st.textContent='Loaded configuration from file — click Save to Photolux to store on device.';"
      "}catch(err){"
        "st.style.color='#ff8a80';"
        "st.innerHTML='<span class=\"err-badge\">!</span> Invalid configuration file: '+err.message;"
      "}"
    "};"
    "reader.readAsText(file);"
  "}"
  "async function saveCtrlButton(){"
    "if(!j1Shorted){"
      "var entered=document.getElementById('cfgLabel').value.trim();"
      "if(entered && entered!==DEFAULT_COLOR_NAMES[selBtnIdx]){"
        "getBtnObj(selBtnIdx).label=entered;"
      "}"
    "}"
    "renderHardwareUi();"
    "var st=document.getElementById('cfgStatus');st.style.color='#81c784';st.textContent='Saving all buttons to Photolux...';"
    "try{"
      "var r=await apiFetch('/api/ctrl',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(buildCanonicalConfigPayload())});"
      "st.textContent=r.ok?'Saved all buttons to Photolux!':'Save failed';"
    "}catch(e){"
      "st.style.color='#ff8a80';"
      "st.innerHTML='<span class=\"err-badge\">!</span> Could not reach Photolux to save.';"
    "}"
  "}"
  "async function testCtrlButton(){"
    "if(!addedList||!addedList.length)return;"
    "await saveCtrlButton();"
    "var tBtn=document.getElementById('testBtn'),st=document.getElementById('cfgStatus');"
    "tBtn.disabled=true;tBtn.classList.remove('btn-err');"
    "st.style.color='#64b5f6';st.textContent='Sending & verifying Preset '+(selSlotIdx+1)+' on active devices...';"
    "try{"
      "var r=await apiFetch('/api/test-ctrl?idx='+selBtnIdx+'&slot='+selSlotIdx,{method:'POST'});"
      "var d=await r.json();"
      "failedIps={};"
      "if(r.ok&&d.ok){"
        "st.style.color='#81c784';st.textContent='Verified Preset '+(selSlotIdx+1)+' on all '+d.applied+' active device(s)!';"
      "}else{"
        "var names=(d.failed||[]).map(function(x){failedIps[x.ip]=true;return x.name+' ('+x.ip+')';}).join(', ');"
        "tBtn.classList.add('btn-err');st.style.color='#ff8a80';"
        "st.innerHTML='<span class=\"err-badge\">!</span> Failed to verify: '+(names||'Unknown error');"
      "}"
    "}catch(e){"
      "tBtn.classList.add('btn-err');st.style.color='#ff8a80';"
      "st.innerHTML='<span class=\"err-badge\">!</span> Test request failed — Photolux unreachable.';"
    "}finally{"
      "tBtn.disabled=false;renderDirectory();renderStatusGrid();"
    "}"
  "}"
  "async function loadInfo(){"
    "try{"
      "var r=await apiFetch('/api/info'),d=await r.json();"
      "currentHost=d.host;"
      "j1Shorted=!!d.j1Shorted;"
      "document.getElementById('meta').innerHTML="
        "d.id+' | Wi-Fi: '+d.ssid+"
        "'<br>IP: <code>'+d.ip+'</code> | Host: <code>'+d.host+'.local</code> '+"
        "'<button class=\"sec icon-btn\" style=\"padding:3px 6px;margin-left:4px\" onclick=\"toggleHostRename(true)\" title=\"Rename Host\" aria-label=\"Rename Host\">'+PENCIL_SVG+'</button>';"
      "renderHardwareUi();"
    "}catch(e){}"
  "}"
  "function toggleHostRename(show){"
    "var box=document.getElementById('hostRenameBox');"
    "box.style.display=show?'block':'none';"
    "if(show){var inp=document.getElementById('hostIn');inp.value=currentHost;inp.focus();inp.select();}"
  "}"
  "async function saveNewHost(){"
    "var raw=document.getElementById('hostIn').value.trim();"
    "if(!raw)return;"
    "try{"
      "var r=await apiFetch('/api/rename-host',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({host:raw})});"
      "var d=await r.json();"
      "if(!r.ok||!d.ok){alert(d.error||'Could not rename host.');return;}"
      "toggleHostRename(false);"
      "document.getElementById('meta').innerHTML='Redirecting to <code>http://'+d.host+'.local</code>...';"
      "setTimeout(function(){"
        "window.location.href='http://'+d.host+'.local/?tab='+activeTab;"
      "},450);"
    "}catch(e){alert('Rename failed — cannot reach Photolux.');}"
  "}"
  "function isOnlineState(st){return (st==='ON'||st==='OFF'||st==='ONLINE');}"
  "function escHtml(s){return String(s||'').replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;');}"
  "function renderTbl(list){"
    "catalogList=list||[];"
    "var resolved=catalogList.filter(function(d){return !!d.ip;});"
    "document.getElementById('dirCnt').textContent=resolved.length;"
    "var el=document.getElementById('tbl');"
    "if(!catalogList.length){el.innerHTML='<p style=\"color:#777;text-align:center;font-size:.85rem\">No WiZ devices saved on Photolux yet. Tap Scan &amp; Resolve IPs or import via WiZ v2 below.</p>';renderDirectory();return;}"
    "var rows=catalogList.map(function(d,idx){"
      "var ipHtml=d.ip"
        "?'<span class=\"ip-txt\">'+escHtml(d.ip)+'</span>'"
        ":'<span style=\"color:#ffb74d;font-size:.74rem\">Unresolved</span> <button class=\"sec\" style=\"padding:2px 6px;font-size:.66rem;margin-left:3px\" onclick=\"setManualIp('+idx+')\">Set IP</button>';"
      "var macHtml='<span class=\"mac-sub\">'+escHtml(d.mac||'--')+'</span>';"
      "var online=isOnlineState(d.state);"
      "var stCls=online?'st-pill st-on':'st-pill';"
      "return '<tr><td class=\"col-ip\">'+ipHtml+macHtml+'</td><td class=\"col-name\"><span class=\"dev-name\">'+escHtml(d.name)+'</span><span class=\"dev-src\">'+escHtml(d.source)+'</span></td><td class=\"col-stat\"><span class=\"'+stCls+'\">'+escHtml(d.state)+'</span></td></tr>';"
    "}).join('');"
    "el.innerHTML='<table><thead><tr><th class=\"col-ip\">IP / MAC</th><th class=\"col-name\">Name</th><th class=\"col-stat\">Status</th></tr></thead><tbody>'+rows+'</tbody></table>';"
    "renderDirectory();"
  "}"
  "async function setManualIp(idx){"
    "var dev=catalogList[idx];"
    "if(!dev)return;"
    "var entered=prompt('Enter the local IP address for '+dev.name+' (e.g. 192.168.1.45):',dev.ip||'');"
    "if(!entered)return;"
    "entered=entered.trim();"
    "if(!/^\\d{1,3}(\\.\\d{1,3}){3}$/.test(entered)){alert('Invalid IPv4 address format.');return;}"
    "dev.ip=entered;"
    "dev.state='OFFLINE';"
    "dev.source='Manual IP';"
    "var bar=document.getElementById('bar');"
    "bar.textContent='Saving manual IP '+entered+' & verifying reachability...';"
    "try{"
      "var r=await apiFetch('/api/save-devices',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({devices:catalogList})});"
      "if(!r.ok)throw new Error('Failed to save');"
      "await scanLan();"
    "}catch(e){bar.textContent='Error saving manual IP.';}"
  "}"
  "function isAdded(ip){return addedList.some(function(x){return x.ip===ip;});}"
  "async function testSingleDevice(ip,btn,statusElId){"
    "var barEl=document.getElementById(statusElId);"
    "delete failedIps[ip];"
    "btn.classList.remove('btn-err');"
    "var tile=btn.closest('.tile');if(tile)tile.classList.remove('test-err');"
    "btn.disabled=true;btn.style.opacity='0.5';"
    "if(barEl)barEl.textContent='Testing device at '+ip+'...';"
    "try{"
      "var r=await apiFetch('/api/identify?ip='+encodeURIComponent(ip),{method:'POST'});"
      "if(r.ok){"
        "if(barEl)barEl.textContent='Test confirmed on '+ip+'.';"
      "}else{"
        "failedIps[ip]=true;btn.classList.add('btn-err');if(tile)tile.classList.add('test-err');"
        "if(barEl)barEl.innerHTML='<span class=\"err-badge\">!</span> Device at <strong>'+escHtml(ip)+'</strong> did not confirm the test.';"
      "}"
    "}catch(e){"
      "failedIps[ip]=true;btn.classList.add('btn-err');if(tile)tile.classList.add('test-err');"
      "if(barEl)barEl.innerHTML='<span class=\"err-badge\">!</span> Test request failed for <strong>'+escHtml(ip)+'</strong>.';"
    "}finally{"
      "btn.disabled=false;btn.style.opacity='';renderDirectory();renderStatusGrid();"
    "}"
  "}"
  "function renderDirectory(){"
    "var resolved=catalogList.filter(function(d){return !!d.ip;});"
    "document.getElementById('dirCnt').textContent=resolved.length;"
    "var addAllBtn=document.getElementById('addAllBtn');"
    "if(addAllBtn){"
      "var anyUnadded=resolved.some(function(d){return !isAdded(d.ip);});"
      "addAllBtn.disabled=!anyUnadded;"
    "}"
    "var dirEl=document.getElementById('dirTbl');"
    "if(!resolved.length){dirEl.innerHTML='<p style=\"color:#777;text-align:center;font-size:.85rem\">No devices with resolved IP addresses yet. Run Scan &amp; Resolve IPs on Tab 1.</p>';}"
    "else{"
      "var rows=resolved.map(function(d){"
        "var already=isAdded(d.ip);"
        "var stTxt=d.state||'OFFLINE';"
        "var online=isOnlineState(stTxt);"
        "var hasErr=!!failedIps[d.ip];"
        "var stCls=online?'st-pill st-on':'st-pill';"
        "var errTag=hasErr?'<span class=\"err-badge\" title=\"Verification failed\">!</span>':'';"
        "var testBtn='<button class=\"test-icon-btn'+(hasErr?' btn-err':'')+'\" '+(online?'':'disabled ')+'onclick=\"testSingleDevice(\\''+d.ip+'\\',this,\\'dirBar\\')\" title=\"Test Device\">'+TEST_BULB_SVG+'</button>';"
        "var addBtn=already?'<button class=\"okbtn plus-btn\" disabled title=\"Added\">&#10003;</button>':'<button class=\"plus-btn\" onclick=\"addDeviceByIp(\\''+d.ip+'\\')\" title=\"Add Device\">+</button>';"
        "return '<tr><td class=\"col-ip\"><span class=\"ip-txt\">'+escHtml(d.ip)+'</span><span class=\"mac-sub\">'+escHtml(d.mac||'--')+'</span></td><td class=\"col-name\"><span class=\"dev-name\">'+escHtml(d.name)+'</span><span class=\"'+stCls+'\">'+escHtml(stTxt)+'</span></td><td class=\"col-stat\"><span class=\"act-grp\">'+errTag+testBtn+addBtn+'</span></td></tr>';"
      "}).join('');"
      "dirEl.innerHTML='<table><thead><tr><th class=\"col-ip\">IP / MAC</th><th class=\"col-name\">Name &amp; Status</th><th class=\"col-stat\">Test / Add</th></tr></thead><tbody>'+rows+'</tbody></table>';"
    "}"
    "renderAddedTable();"
  "}"
  "function renderAddedTable(){"
    "document.getElementById('statCnt').textContent=addedList.length;"
    "var addEl=document.getElementById('addedTbl');"
    "if(!addedList.length){addEl.innerHTML='<p style=\"color:#777;text-align:center;font-size:.85rem\">No devices added yet. Tap + or Add All above.</p>';renderStatusGrid();renderHardwareUi();return;}"
    "var rows=addedList.map(function(d){"
      "return '<tr><td class=\"col-ip\"><span class=\"ip-txt\">'+escHtml(d.ip)+'</span><span class=\"mac-sub\">'+escHtml(d.mac||'--')+'</span></td><td class=\"col-name\"><span class=\"dev-name\">'+escHtml(d.name)+'</span></td><td class=\"col-stat\"><button class=\"dng rem-btn\" onclick=\"removeDeviceByIp(\\''+d.ip+'\\')\">Remove</button></td></tr>';"
    "}).join('');"
    "addEl.innerHTML='<table><thead><tr><th class=\"col-ip\">IP / MAC</th><th class=\"col-name\">Name</th><th class=\"col-stat\">Action</th></tr></thead><tbody>'+rows+'</tbody></table>';"
    "renderStatusGrid();"
    "renderHardwareUi();"
  "}"
  "async function saveAddedRealtime(){"
    "var bar=document.getElementById('addedBar');"
    "bar.textContent='Writing to Photolux...';"
    "try{"
      "var r=await apiFetch('/api/active',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({devices:addedList})});"
      "if(r.ok){bar.textContent='Saved '+addedList.length+' active device(s) on Photolux.';}"
      "else{bar.textContent='Error writing to Photolux.';}"
    "}catch(e){bar.textContent='Connection lost while saving to Photolux.';}"
  "}"
  "async function addDeviceByIp(ip){"
    "if(isAdded(ip))return;"
    "var item=catalogList.find(function(x){return x.ip===ip;});"
    "if(!item)return;"
    "addedList.push({ip:item.ip,name:item.name,mac:item.mac,state:item.state||'OFFLINE',source:'Directory'});"
    "renderDirectory();"
    "await saveAddedRealtime();"
  "}"
  "async function addAllDevices(){"
    "var resolved=catalogList.filter(function(d){return !!d.ip;});"
    "var changed=false;"
    "resolved.forEach(function(item){"
      "if(!isAdded(item.ip)){"
        "addedList.push({ip:item.ip,name:item.name,mac:item.mac,state:item.state||'OFFLINE',source:'Directory'});"
        "changed=true;"
      "}"
    "});"
    "if(!changed)return;"
    "renderDirectory();"
    "await saveAddedRealtime();"
  "}"
  "async function removeDeviceByIp(ip){"
    "addedList=addedList.filter(function(x){return x.ip!==ip;});"
    "renderDirectory();"
    "await saveAddedRealtime();"
  "}"
  "function startRenameTile(ip){"
    "renamingIp=ip;"
    "renderStatusGrid();"
    "var inp=document.getElementById('renTileIn');"
    "if(inp){inp.focus();inp.select();}"
  "}"
  "function cancelRenameTile(){"
    "renamingIp='';"
    "renderStatusGrid();"
  "}"
  "async function commitRenameTile(ip){"
    "var inp=document.getElementById('renTileIn');"
    "var meta=document.getElementById('statusMeta');"
    "if(!inp)return;"
    "var newName=inp.value.trim();"
    "if(!newName){cancelRenameTile();return;}"
    "meta.textContent='Saving device name to Photolux catalog...';"
    "try{"
      "var r=await apiFetch('/api/rename-device',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({ip:ip,name:newName})});"
      "var d=await r.json();"
      "if(!r.ok||!d.ok)throw new Error(d.error||'Rename failed');"
      "addedList.forEach(function(x){if(x.ip===ip)x.name=newName;});"
      "catalogList.forEach(function(x){if(x.ip===ip)x.name=newName;});"
      "renamingIp='';"
      "renderTbl(catalogList);"
      "meta.textContent='Renamed device to \"'+newName+'\" and saved to catalog.';"
    "}catch(e){"
      "meta.textContent='Could not save device name.';"
    "}"
  "}"
  "function renderStatusGrid(){"
    "var grid=document.getElementById('statusGrid');"
    "if(!addedList.length){grid.innerHTML='<p style=\"color:#777;text-align:center;font-size:.85rem\">No added devices yet. Go to Tab 2 (Device Directory) to add devices.</p>';return;}"
    "var tiles=addedList.map(function(d){"
      "var online=isOnlineState(d.state);"
      "var hasErr=!!failedIps[d.ip];"
      "var cls=(online?'tile online':'tile offline')+(hasErr?' test-err':'');"
      "var label=online?d.state:'OFFLINE';"
      "var errTag=hasErr?'<span class=\"err-badge\" title=\"Verification failed\">!</span>':'';"
      "var isEditing=(renamingIp===d.ip);"
      "var bodyHtml='';"
      "if(isEditing){"
        "bodyHtml='<div class=\"tile-ren-box\">'"
          "+'<input type=\"text\" id=\"renTileIn\" maxlength=\"48\" value=\"'+escHtml(d.name)+'\" onkeydown=\"if(event.key===\\'Enter\\')commitRenameTile(\\''+d.ip+'\\');if(event.key===\\'Escape\\')cancelRenameTile();\">'"
          "+'<div class=\"tile-ren-btns\">'"
            "+'<button onclick=\"commitRenameTile(\\''+d.ip+'\\')\">Save</button>'"
            "+'<button class=\"sec\" onclick=\"cancelRenameTile()\">Cancel</button>'"
          "+'</div>'"
        "+'</div>';"
      "}else{"
        "bodyHtml='<div class=\"tname\" title=\"'+escHtml(d.name)+'\">'+escHtml(d.name)+'</div>'"
          "+'<div class=\"tip\">'+escHtml(d.ip)+'</div>'"
          "+'<span class=\"tstat\">'+escHtml(label)+'</span>'"
          "+'<div class=\"tile-actions\">'"
            "+'<button class=\"tile-test'+(hasErr?' btn-err':'')+'\" '+(online?'':'disabled ')+'onclick=\"testSingleDevice(\\''+d.ip+'\\',this,\\'statusMeta\\')\" title=\"Test Device\">'+errTag+TEST_BULB_SVG+'</button>'"
            "+'<button class=\"sec tile-ren\" onclick=\"startRenameTile(\\''+d.ip+'\\')\" title=\"Rename Device\" aria-label=\"Rename Device\">'+PENCIL_SVG+'</button>'"
          "+'</div>';"
      "}"
      "return '<div class=\"'+cls+'\"><span class=\"bulb-ico\">&#128161;</span>'+bodyHtml+'</div>';"
    "}).join('');"
    "grid.innerHTML='<div class=\"grid\">'+tiles+'</div>';"
  "}"
  "async function refreshLiveStatus(){"
    "if(!addedList.length)return;"
    "var btn=document.getElementById('pingBtn'),meta=document.getElementById('statusMeta');"
    "btn.disabled=true;meta.textContent='Pinging added devices via Photolux...';"
    "try{"
      "var r=await apiFetch('/api/ping-active');"
      "if(r.ok){"
        "var d=await r.json();"
        "addedList=d.devices||addedList;"
        "addedList.forEach(function(ad){"
          "catalogList.forEach(function(cd){"
            "if((ad.mac&&cd.mac===ad.mac)||(ad.ip&&cd.ip===ad.ip))cd.state=ad.state;"
          "});"
        "});"
        "renderTbl(catalogList);"
        "meta.textContent='Updated just now ('+addedList.filter(function(x){return isOnlineState(x.state);}).length+'/'+addedList.length+' online)';"
      "}"
    "}catch(e){meta.textContent='Status check failed — Photolux unreachable.';}finally{btn.disabled=false;}"
  "}"
  "async function loadAllData(){"
    "try{"
      "var rCtrl=await apiFetch('/api/ctrl');"
      "if(rCtrl.ok){"
        "var dCtrl=await rCtrl.json();"
        "applyCanonicalConfigObject(dCtrl);"
      "}"
    "}catch(e){}"
    "try{"
      "var rAct=await apiFetch('/api/active');"
      "if(rAct.ok){var dAct=await rAct.json();addedList=dAct.devices||[];}"
    "}catch(e){}"
    "renderHardwareUi();"
    "try{"
      "var r=await apiFetch('/api/saved'),d=await r.json();"
      "renderTbl(d.devices||[]);"
      "if(activeTab===0){"
        "scanLan();"
      "}else{"
        "var bar=document.getElementById('bar');"
        "if(bar)bar.textContent='Loaded '+(d.devices?d.devices.length:0)+' saved device(s) from Photolux catalog.';"
        "if(activeTab===2)refreshLiveStatus();"
      "}"
    "}catch(e){"
      "if(activeTab===0)scanLan();"
    "}"
  "}"
  "async function scanLan(){"
    "var b=document.getElementById('scanBtn'),bar=document.getElementById('bar'),radar=document.getElementById('radarBox');"
    "b.disabled=true;radar.classList.add('active');bar.textContent='Waking devices & verifying live status on network...';"
    "try{"
      "var r=await apiFetch('/api/discover'),d=await r.json();"
      "var onlineCnt=d.devices.filter(function(x){return isOnlineState(x.state);}).length;"
      "bar.textContent='Network scan done in '+d.elapsedMs+' ms — '+onlineCnt+' online / '+d.devices.length+' saved on Photolux.';"
      "renderTbl(d.devices);"
    "}catch(e){bar.textContent='Scan failed — Photolux unreachable.';}finally{b.disabled=false;radar.classList.remove('active');}"
  "}"
  "function normMac(m){return (m||'').replace(/[:\\-]/g,'').trim().toLowerCase();}"
  "function extractDevices(obj,src){"
    "var rooms={},out=[],seen={};"
    "if(obj&&Array.isArray(obj.rooms)){"
      "obj.rooms.forEach(function(rm){if(rm&&rm.room_id!=null)rooms[rm.room_id]=(rm.name||'').trim();});"
    "}"
    "var devList=(obj&&Array.isArray(obj.devices))?obj.devices:(Array.isArray(obj)?obj:[]);"
    "devList.forEach(function(n){"
      "if(!n||typeof n!=='object')return;"
      "if(n.type&&n.type!=='light')return;"
      "var mac=normMac(n.mac_address||n.mac||n.macAddress);"
      "var ip=n.ip||n.ipAddress||n.localIp||'';"
      "var key=mac||ip;"
      "if(!key||seen[key])return;"
      "seen[key]=1;"
      "var rName=(n.room_id!=null&&rooms[n.room_id])?rooms[n.room_id]:'';"
      "var dName=(n.name||n.alias||(mac.length>=6?'wiz_'+mac.slice(-6):'WiZ Device')).trim();"
      "var fullName=rName?(rName+' — '+dName):dName;"
      "if(mac.length>=6)fullName+=' (wiz_'+mac.slice(-6)+')';"
      "out.push({ip:ip,name:fullName,mac:mac,state:'OFFLINE',source:src});"
    "});"
    "return out;"
  "}"
  "async function persistAndResolve(list){"
    "var r=await apiFetch('/api/save-devices',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({devices:list})});"
    "if(!r.ok)throw new Error('Failed to write devices to Photolux');"
    "var radar=document.getElementById('radarBox');if(radar)radar.classList.add('active');"
    "try{"
      "var scanRes=await apiFetch('/api/discover');"
      "if(scanRes.ok){var scanData=await scanRes.json();return scanData.devices||list;}"
    "}finally{if(radar)radar.classList.remove('active');}"
    "return list;"
  "}"
  "function setImportStatus(mode,msg){"
    "var box=document.getElementById('impStatusBox');"
    "if(!box)return;"
    "if(!mode){box.className='imp-status';box.innerHTML='';return;}"
    "if(mode==='working'){box.className='imp-status working';box.innerHTML='<span class=\"spin\"></span><span>'+msg+'</span>';}"
    "else if(mode==='error'){box.className='imp-status error';box.innerHTML='<span class=\"err-badge\">!</span><span>'+msg+'</span>';}"
  "}"
  "async function fetchUrl(){"
    "var u=document.getElementById('urlIn').value.trim(),uBtn=document.getElementById('urlBtn'),jBtn=document.getElementById('jsonBtn'),bar=document.getElementById('bar');"
    "if(!u.startsWith('http')){setImportStatus('error','Enter a valid http:// or https:// AWS integration link.');return;}"
    "uBtn.disabled=true;jBtn.disabled=true;"
    "setImportStatus('working','Fetching configuration JSON from AWS...');"
    "bar.textContent='Downloading configuration via Photolux...';"
    "try{"
      "var r=await apiFetch('/api/fetch-url',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({url:u})});"
      "var text=await r.text();"
      "if(!r.ok)throw new Error(text||('HTTP '+r.status));"
      "setImportStatus('working','Parsing JSON & extracting devices...');"
      "var payload;"
      "try{payload=JSON.parse(text);}catch(parseErr){throw new Error('Invalid JSON returned from URL: '+parseErr.message);}"
      "document.getElementById('jsonIn').value=JSON.stringify(payload,null,2);"
      "var list=extractDevices(payload,'WiZ v2 Link');"
      "if(!list.length)throw new Error('No WiZ lighting devices found in the downloaded JSON.');"
      "setImportStatus('working','Saving '+list.length+' device(s) & resolving local IPs...');"
      "renderTbl(list);"
      "var resolved=await persistAndResolve(list);"
      "var onlineCnt=resolved.filter(function(x){return isOnlineState(x.state);}).length;"
      "bar.textContent='Saved '+resolved.length+' device(s) to Photolux ('+onlineCnt+' online).';"
      "renderTbl(resolved);"
      "setImportStatus(null,'');"
    "}catch(e){"
      "bar.textContent='Import failed.';"
      "setImportStatus('error',e.message);"
    "}finally{uBtn.disabled=false;jBtn.disabled=false;}"
  "}"
  "async function saveRawJson(){"
    "var raw=document.getElementById('jsonIn').value.trim(),uBtn=document.getElementById('urlBtn'),jBtn=document.getElementById('jsonBtn'),bar=document.getElementById('bar');"
    "if(!raw){setImportStatus('error','Paste your WiZ v2 JSON into the text box before extracting.');return;}"
    "uBtn.disabled=true;jBtn.disabled=true;"
    "setImportStatus('working','Parsing & extracting devices from JSON...');"
    "await new Promise(function(res){setTimeout(res,30);});"
    "try{"
      "var payload;"
      "try{payload=JSON.parse(raw);}catch(parseErr){throw new Error('JSON syntax error: '+parseErr.message);}"
      "var list=extractDevices(payload,'WiZ v2 JSON');"
      "if(!list.length)throw new Error('No WiZ lighting devices found in the pasted JSON.');"
      "setImportStatus('working','Saving '+list.length+' device(s) & resolving local IPs...');"
      "bar.textContent='Parsed '+list.length+' device(s). Writing to Photolux & resolving local IPs...';"
      "var resolved=await persistAndResolve(list);"
      "var onlineCnt=resolved.filter(function(x){return isOnlineState(x.state);}).length;"
      "bar.textContent='Saved '+resolved.length+' device(s) to Photolux ('+onlineCnt+' online).';"
      "renderTbl(resolved);"
      "setImportStatus(null,'');"
    "}catch(e){"
      "bar.textContent='JSON import failed.';"
      "setImportStatus('error',e.message);"
    "}finally{uBtn.disabled=false;jBtn.disabled=false;}"
  "}"
  "async function clearDevices(){if(!confirm('Clear saved catalog from Photolux?'))return;try{await apiFetch('/api/clear-devices',{method:'POST'});document.getElementById('bar').textContent='Cleared Photolux catalog.';renderTbl([]);}catch(e){}}"
  "async function clearAddedDevices(){if(!addedList.length)return;if(!confirm('Remove all added devices from Photolux?'))return;try{var r=await apiFetch('/api/clear-active',{method:'POST'});if(r.ok){addedList=[];failedIps={};document.getElementById('addedBar').textContent='Cleared all added devices from Photolux.';renderDirectory();}else{document.getElementById('addedBar').textContent='Error clearing added devices.';}}catch(e){}}"
  "async function resetWifi(){if(!confirm('Reset Wi-Fi and reboot Photolux into setup mode?'))return;try{await apiFetch('/reset');document.body.innerHTML='<h2 style=\"text-align:center;margin-top:20vh\">Rebooting Photolux into setup portal...</h2>';}catch(e){}}"
  "setInterval(function(){"
    "var c=new AbortController();"
    "var t=setTimeout(function(){c.abort();},4000);"
    "fetch('/api/info',{signal:c.signal}).then(function(r){clearTimeout(t);setBackendConnected(r.ok);}).catch(function(){clearTimeout(t);setBackendConnected(false);});"
  "},8000);"
  "window.addEventListener('DOMContentLoaded',function(){"
    "renderLogos();"
    "applySavedTheme();"
    "var params=new URLSearchParams(window.location.search);"
    "var t=parseInt(params.get('tab'),10);"
    "if(!isNaN(t)&&t>=0&&t<=3)showTab(t);"
    "initGradientCanvas();loadInfo();loadAllData();"
  "});"
  "</script></body></html>";

void sendSetupPage() {
  server.send_P(200, "text/html", SETUP_PAGE_HTML);
}

void sendDashboardPage() {
  server.send_P(200, "text/html", DASHBOARD_PAGE_HTML);
}

// ==========================================
// API Route Handlers
// ==========================================
void handleApiInfo() {
  IPAddress ip = WiFi.localIP();
  JsonDocument doc;
  doc["id"] = getUniqueSSID();
  doc["host"] = getActiveMdnsHost();
  doc["ssid"] = savedSSID;
  doc["ip"] = ip.toString();
  doc["j1Shorted"] = (digitalRead(JUMPER_J1_PIN) == LOW);
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleApiRenameHost() {
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing body\"}");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain")) || !doc["host"].is<const char*>()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid JSON\"}");
    return;
  }

  String cleanHost = sanitizeHostname(doc["host"].as<String>());
  if (cleanHost.length() == 0) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Enter letters, numbers, or hyphens.\"}");
    return;
  }

  preferences.begin("device-cfg", false);
  preferences.putString("host", cleanHost);
  preferences.end();

  savedHost = cleanHost;
  uniqueMdnsHost = cleanHost;

  MDNS.end();
  WiFi.setHostname(uniqueMdnsHost.c_str());
  MDNS.begin(uniqueMdnsHost.c_str());
  MDNS.addService("http", "tcp", 80);

  triggerSaveSequenceAnimation();
  server.send(200, "application/json", "{\"ok\":true,\"host\":\"" + uniqueMdnsHost + "\"}");
}

void handleApiRenameDevice() {
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing body\"}");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain"))) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid JSON\"}");
    return;
  }

  String ip = doc["ip"] | "";
  String newName = doc["name"] | "";
  ip.trim();
  newName.trim();
  if (ip.length() == 0 || newName.length() == 0) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"IP and name required\"}");
    return;
  }

  String matchedMac = "";
  for (auto& d : activeDevices) {
    if (d.ip == ip) {
      d.name = newName;
      if (d.mac.length() > 0) matchedMac = d.mac;
    }
  }
  for (auto& d : savedDevices) {
    if (d.ip == ip || (matchedMac.length() > 0 && d.mac == matchedMac)) {
      d.name = newName;
    }
  }

  saveActiveDevicesToNVS(activeDevices);
  saveDevicesToNVS(savedDevices);

  server.send(200, "application/json", "{\"ok\":true}");
}

void handleApiSaved() {
  JsonDocument doc;
  JsonArray arr = doc["devices"].to<JsonArray>();
  for (const auto& d : savedDevices) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ip"] = d.ip;
    obj["name"] = d.name;
    obj["mac"] = d.mac;
    obj["state"] = d.state;
    obj["source"] = d.source;
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleApiActive() {
  if (server.method() == HTTP_POST) {
    if (!server.hasArg("plain")) {
      server.send(400, "application/json", "{\"error\":\"Missing body\"}");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain")) || !doc["devices"].is<JsonArray>()) {
      server.send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
      return;
    }
    std::vector<DiscoveredDevice> incoming;
    for (JsonObject obj : doc["devices"].as<JsonArray>()) {
      String ip = obj["ip"] | "";
      if (ip.length() == 0) continue;
      incoming.push_back({
        ip,
        obj["name"] | "WiZ Device",
        normalizeMac(obj["mac"] | ""),
        obj["state"] | "OFFLINE",
        obj["source"] | "Directory"
      });
    }
    saveActiveDevicesToNVS(incoming);
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }

  JsonDocument doc;
  JsonArray arr = doc["devices"].to<JsonArray>();
  for (const auto& d : activeDevices) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ip"] = d.ip;
    obj["name"] = d.name;
    obj["mac"] = d.mac;
    obj["state"] = d.state;
    obj["source"] = d.source;
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleApiCtrl() {
  if (server.method() == HTTP_POST) {
    if (!server.hasArg("plain")) {
      server.send(400, "application/json", "{\"error\":\"Missing body\"}");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain")) || !doc.is<JsonObject>()) {
      server.send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
      return;
    }
    for (int i = 0; i < 4; i++) {
      String key = "button" + String(i + 1);
      if (!doc[key].is<JsonObject>()) continue;
      JsonObject obj = doc[key];
      buttonConfigs[i].label = obj["label"] | buttonConfigs[i].label;
      if (obj["slots"].is<JsonArray>()) {
        JsonArray sArr = obj["slots"].as<JsonArray>();
        for (int s = 0; s < 4 && s < (int)sArr.size(); s++) {
          JsonObject sObj = sArr[s];
          buttonConfigs[i].slots[s].r       = sObj["r"] | 0;
          buttonConfigs[i].slots[s].g       = sObj["g"] | 0;
          buttonConfigs[i].slots[s].b       = sObj["b"] | 0;
          buttonConfigs[i].slots[s].w       = sObj["w"] | 0;
          buttonConfigs[i].slots[s].dimming = constrain((int)(sObj["dimming"] | 100), 10, 100);
        }
      }
    }
    saveCtrlConfigToNVS();
    triggerSaveSequenceAnimation();
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }

  JsonDocument doc;
  for (int i = 0; i < 4; i++) {
    String key = "button" + String(i + 1);
    JsonObject obj = doc[key].to<JsonObject>();
    obj["label"] = buttonConfigs[i].label;
    JsonArray sArr = obj["slots"].to<JsonArray>();
    for (int s = 0; s < 4; s++) {
      JsonObject sObj = sArr.add<JsonObject>();
      sObj["r"]       = buttonConfigs[i].slots[s].r;
      sObj["g"]       = buttonConfigs[i].slots[s].g;
      sObj["b"]       = buttonConfigs[i].slots[s].b;
      sObj["w"]       = buttonConfigs[i].slots[s].w;
      sObj["dimming"] = buttonConfigs[i].slots[s].dimming;
    }
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleApiTestCtrl() {
  if (activeDevices.empty()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"No active devices\"}");
    return;
  }
  int idx = constrain(server.arg("idx").toInt(), 0, 3);
  int slotIdx = constrain(server.arg("slot").toInt(), 0, 3);
  ColorSlot slot = buttonConfigs[idx].slots[slotIdx];

  String payload = "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"r\":" + String(slot.r) +
                   ",\"g\":" + String(slot.g) + ",\"b\":" + String(slot.b) +
                   ",\"w\":" + String(slot.w) + ",\"dimming\":" + String(slot.dimming) + "}}";

  JsonDocument resDoc;
  JsonArray failedArr = resDoc["failed"].to<JsonArray>();
  int okCount = 0;

  for (const auto& d : activeDevices) {
    IPAddress targetIP;
    if (d.ip.length() == 0 || !targetIP.fromString(d.ip)) continue;
    if (sendWizVerified(targetIP, payload, true, slot.r, slot.g, slot.b, slot.w)) {
      okCount++;
    } else {
      JsonObject f = failedArr.add<JsonObject>();
      f["ip"] = d.ip;
      f["name"] = d.name;
    }
  }

  ExpectedState expected = {1, slot.r, slot.g, slot.b, slot.w, slot.dimming};
  syncNeoPixelFromActiveBulbs(true, expected);

  resDoc["ok"] = (failedArr.size() == 0);
  resDoc["applied"] = okCount;
  String out;
  serializeJson(resDoc, out);
  server.send(failedArr.size() == 0 ? 200 : 207, "application/json", out);
}

void handleApiIdentify() {
  String ipStr = server.arg("ip");
  IPAddress targetIP;
  if (ipStr.length() == 0 || !targetIP.fromString(ipStr)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid IP\"}");
    return;
  }

  JsonDocument pilotDoc;
  if (!queryWizPilot(targetIP, pilotDoc)) {
    server.send(504, "application/json", "{\"ok\":false,\"error\":\"Device unreachable\"}");
    return;
  }

  JsonObject res = pilotDoc["result"];
  bool prevState = res["state"] | false;
  int prevDim    = res["dimming"] | 100;
  int prevR      = res["r"] | 0;
  int prevG      = res["g"] | 0;
  int prevB      = res["b"] | 0;
  int prevW      = res["w"] | 0;
  int prevC      = res["c"] | 0;
  int prevTemp   = res["temp"] | 0;
  int prevScene  = res["sceneId"] | 0;

  bool step1 = sendWizVerified(targetIP, "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"r\":255,\"g\":0,\"b\":0,\"w\":0,\"dimming\":100}}");
  if (step1) delay(320);

  // Step 2: Cool 5000K white at half brightness (50%) to match red/blue perceived output
  bool step2 = sendWizVerified(targetIP, "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"temp\":5000,\"dimming\":50}}");
  if (step2) delay(320);

  bool step3 = sendWizVerified(targetIP, "{\"method\":\"setPilot\",\"params\":{\"state\":true,\"r\":0,\"g\":0,\"b\":255,\"w\":0,\"dimming\":100}}");
  if (step3) delay(320);

  JsonDocument restoreDoc;
  restoreDoc["method"] = "setPilot";
  JsonObject p = restoreDoc["params"].to<JsonObject>();
  p["state"] = true;
  p["dimming"] = prevDim;

  if (prevScene > 0) {
    p["sceneId"] = prevScene;
  } else if (prevTemp > 0) {
    p["temp"] = prevTemp;
  } else if (prevR > 0 || prevG > 0 || prevB > 0 || prevW > 0 || prevC > 0) {
    p["r"] = prevR;
    p["g"] = prevG;
    p["b"] = prevB;
    p["w"] = prevW;
    if (prevC > 0) p["c"] = prevC;
  } else {
    p["w"] = 255;
  }

  String restorePayload;
  serializeJson(restoreDoc, restorePayload);
  bool restored = sendWizVerified(targetIP, restorePayload);

  if (!prevState) {
    delay(50);
    restored = sendWizVerified(targetIP, "{\"method\":\"setPilot\",\"params\":{\"state\":false}}") && restored;
  }

  if (!step1 || !step2 || !step3 || !restored) {
    server.send(502, "application/json", "{\"ok\":false,\"error\":\"Device did not confirm all steps\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleApiPingActive() {
  for (auto& d : activeDevices) {
    d.state = "OFFLINE";
    IPAddress targetIP;
    if (!targetIP.fromString(d.ip)) continue;

    JsonDocument doc;
    if (queryWizPilot(targetIP, doc)) {
      bool isOn = doc["result"]["state"] | false;
      d.state = isOn ? "ON" : "OFF";
    }

    for (auto& sd : savedDevices) {
      if ((d.mac.length() > 0 && sd.mac == d.mac) || (d.ip.length() > 0 && sd.ip == d.ip)) {
        sd.state = d.state;
      }
    }
  }

  saveActiveDevicesToNVS(activeDevices);
  syncNeoPixelFromActiveBulbs(false);

  JsonDocument outDoc;
  JsonArray arr = outDoc["devices"].to<JsonArray>();
  for (const auto& d : activeDevices) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ip"] = d.ip;
    obj["name"] = d.name;
    obj["mac"] = d.mac;
    obj["state"] = d.state;
    obj["source"] = d.source;
  }
  String out;
  serializeJson(outDoc, out);
  server.send(200, "application/json", out);
}

void handleApiSaveDevices() {
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"error\":\"Missing body\"}");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain")) || !doc["devices"].is<JsonArray>()) {
    server.send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
    return;
  }
  std::vector<DiscoveredDevice> incoming;
  for (JsonObject obj : doc["devices"].as<JsonArray>()) {
    String ip = obj["ip"] | "";
    String mac = normalizeMac(obj["mac"] | "");
    if (ip.length() == 0 && mac.length() == 0) continue;
    incoming.push_back({ip, obj["name"] | "WiZ Device", mac, "OFFLINE", obj["source"] | "Imported"});
  }
  saveDevicesToNVS(incoming);
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleApiClearDevices() {
  clearDevicesFromNVS();
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleApiClearActive() {
  clearActiveDevicesFromNVS();
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleApiFetchUrl() {
  String targetUrl = "";
  if (server.hasArg("plain")) {
    JsonDocument reqDoc;
    if (!deserializeJson(reqDoc, server.arg("plain")) && reqDoc["url"].is<const char*>()) {
      targetUrl = reqDoc["url"].as<String>();
    }
  }
  targetUrl.trim();

  if (targetUrl.length() == 0) {
    server.send(400, "text/plain", "Missing URL");
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  http.useHTTP10(true);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);

  if (!http.begin(client, targetUrl)) {
    server.send(500, "text/plain", "HTTP begin() failed");
    return;
  }

  int httpCode = http.GET();
  if (httpCode != HTTP_CODE_OK) {
    String errBody = http.getString();
    http.end();
    if (httpCode == 403) {
      server.send(403, "text/plain", "AWS link expired (links expire after 15 min). Generate a fresh link in the WiZ app.");
    } else {
      server.send(502, "text/plain", "AWS returned HTTP " + String(httpCode) + ": " + errBody.substring(0, 120));
    }
    return;
  }

  WiFiClient* stream = http.getStreamPtr();
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");

  uint8_t buf[512];
  unsigned long lastData = millis();

  while (http.connected() || stream->available()) {
    size_t avail = stream->available();
    if (avail > 0) {
      int bytesRead = stream->readBytes(buf, min(avail, sizeof(buf)));
      if (bytesRead > 0) {
        server.sendContent((const char*)buf, bytesRead);
        lastData = millis();
      }
    } else {
      if (millis() - lastData > 3000) break;
      delay(5);
    }
  }

  server.sendContent("");
  http.end();
}

void handleApiDiscover() {
  unsigned long scanStart = millis();
  IPAddress localIP = WiFi.localIP();
  IPAddress broadcastIP(localIP[0], localIP[1], localIP[2], 255);
  std::vector<DiscoveredDevice> mergedDevices = savedDevices;

  for (auto& d : mergedDevices) {
    d.state = "OFFLINE";
  }

  auto mergeReply = [&](IPAddress remoteIP, const String& rawJson) {
    JsonDocument doc;
    if (!deserializeJson(doc, rawJson) && doc["result"].is<JsonObject>()) {
      JsonObject res = doc["result"];
      String modName = res["moduleName"] | "";
      String macAddr = normalizeMac(res["mac"] | "");
      String devName = res["name"] | "";
      String ipStr   = remoteIP.toString();
      bool hasState  = res["state"].is<bool>();
      String stateStr = hasState ? (res["state"].as<bool>() ? "ON" : "OFF") : "ONLINE";

      for (auto& d : mergedDevices) {
        bool macMatch = (macAddr.length() > 0 && d.mac == macAddr);
        bool ipMatch  = (d.ip.length() > 0 && d.ip == ipStr);
        if (macMatch || ipMatch) {
          d.ip = ipStr;
          if (macAddr.length() > 0) d.mac = macAddr;
          if (hasState) {
            d.state = stateStr;
          } else if (d.state == "OFFLINE") {
            d.state = "ONLINE";
          }
          return;
        }
      }

      if (devName.length() == 0) {
        if (macAddr.length() >= 6) {
          String suffix = macAddr.substring(macAddr.length() - 6);
          devName = "wiz_" + suffix + (modName.length() > 0 ? " (" + modName + ")" : "");
        } else {
          devName = modName.length() > 0 ? modName : "WiZ Device";
        }
      }
      mergedDevices.push_back({ipStr, devName, macAddr, stateStr, "WiZ UDP (38899)"});
    }
  };

  auto drainUdp = [&]() {
    int packetSize = udp.parsePacket();
    while (packetSize > 0) {
      IPAddress rIP = udp.remoteIP();
      char buf[512];
      int len = udp.read(buf, sizeof(buf) - 1);
      if (len > 0) {
        buf[len] = '\0';
        mergeReply(rIP, String(buf));
      }
      packetSize = udp.parsePacket();
    }
  };

  while (udp.parsePacket() > 0) { udp.flush(); }

  String regProbe = "{\"method\":\"registration\",\"params\":{\"phoneMac\":\"aaaaaaaaaaaa\",\"register\":false,\"phoneIp\":\"" + localIP.toString() + "\",\"id\":\"1\"}}";
  const char* sysProbe   = "{\"method\":\"getSystemConfig\",\"params\":{}}";
  const char* pilotProbe = "{\"method\":\"getPilot\",\"params\":{}}";

  for (int b = 0; b < 4; b++) {
    updateRadarScanAnimation();
    udp.beginPacket(broadcastIP, WIZ_PORT);
    udp.print(regProbe);
    udp.endPacket();
    delay(60);

    updateRadarScanAnimation();
    udp.beginPacket(broadcastIP, WIZ_PORT);
    udp.print(sysProbe);
    udp.endPacket();
    delay(60);

    updateRadarScanAnimation();
    udp.beginPacket(broadcastIP, WIZ_PORT);
    udp.print(pilotProbe);
    udp.endPacket();
    delay(150);
    drainUdp();
  }

  for (int host = 1; host <= 254; host++) {
    if (host == localIP[3]) continue;
    IPAddress targetIP(localIP[0], localIP[1], localIP[2], host);

    udp.beginPacket(targetIP, WIZ_PORT);
    udp.print(regProbe);
    udp.endPacket();
    delay(8);

    udp.beginPacket(targetIP, WIZ_PORT);
    udp.print(sysProbe);
    udp.endPacket();
    delay(8);

    udp.beginPacket(targetIP, WIZ_PORT);
    udp.print(pilotProbe);
    udp.endPacket();
    delay(8);

    if (host % 3 == 0) {
      drainUdp();
      updateRadarScanAnimation();
    }
  }

  unsigned long listenStart = millis();
  while (millis() - listenStart < 800) {
    drainUdp();
    updateRadarScanAnimation();
    delay(10);
  }

  bool hasUnresolved = false;
  for (const auto& d : mergedDevices) {
    if (d.ip.length() == 0) { hasUnresolved = true; break; }
  }
  if (hasUnresolved) {
    delay(250);
    for (int host = 1; host <= 254; host++) {
      if (host == localIP[3]) continue;
      IPAddress targetIP(localIP[0], localIP[1], localIP[2], host);
      udp.beginPacket(targetIP, WIZ_PORT);
      udp.print(sysProbe);
      udp.endPacket();
      delay(12);
      if (host % 3 == 0) {
        drainUdp();
        updateRadarScanAnimation();
      }
    }
    unsigned long extraListen = millis();
    while (millis() - extraListen < 700) {
      drainUdp();
      updateRadarScanAnimation();
      delay(10);
    }
  }

  for (auto& d : mergedDevices) {
    updateRadarScanAnimation();
    d.state = "OFFLINE";
    IPAddress targetIP;
    if (d.ip.length() == 0 || !targetIP.fromString(d.ip)) continue;
    JsonDocument pDoc;
    if (queryWizPilot(targetIP, pDoc)) {
      bool isOn = pDoc["result"]["state"] | false;
      d.state = isOn ? "ON" : "OFF";
    }
  }

  std::sort(mergedDevices.begin(), mergedDevices.end(), [](const DiscoveredDevice& a, const DiscoveredDevice& b) {
    if (a.ip.length() == 0 && b.ip.length() == 0) return a.name < b.name;
    if (a.ip.length() == 0) return false;
    if (b.ip.length() == 0) return true;
    IPAddress ipA, ipB;
    ipA.fromString(a.ip);
    ipB.fromString(b.ip);
    return ipA[3] < ipB[3];
  });

  if (!mergedDevices.empty()) {
    saveDevicesToNVS(mergedDevices);
  }

  restoreJewelState();

  JsonDocument outDoc;
  outDoc["elapsedMs"] = millis() - scanStart;
  JsonArray arr = outDoc["devices"].to<JsonArray>();
  for (const auto& d : mergedDevices) {
    JsonObject obj = arr.add<JsonObject>();
    obj["ip"] = d.ip;
    obj["name"] = d.name;
    obj["mac"] = d.mac;
    obj["state"] = d.state;
    obj["source"] = d.source;
  }

  String jsonResponse;
  serializeJson(outDoc, jsonResponse);
  server.send(200, "application/json", jsonResponse);
}

void handleWifiScan() {
  WiFi.scanDelete();
  int n = WiFi.scanNetworks(true);
  unsigned long scanStart = millis();

  while (n == WIFI_SCAN_RUNNING && millis() - scanStart < 8000) {
    server.handleClient();
    dnsServer.processNextRequest();
    updatePortalVisuals();
    delay(20);
    n = WiFi.scanComplete();
  }

  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      String ssid = WiFi.SSID(i);
      if (ssid.length() == 0) continue;
      JsonObject obj = arr.add<JsonObject>();
      obj["ssid"] = ssid;
      obj["rssi"] = WiFi.RSSI(i);
      obj["secure"] = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
    }
  }
  WiFi.scanDelete();
  String json;
  serializeJson(doc, json);
  server.send(200, "application/json", json);
}

void handleSave() {
  if (!server.hasArg("ssid")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"SSID required\"}");
    return;
  }

  String newSSID = server.arg("ssid");
  String newPass = server.arg("pass");
  newSSID.trim();

  if (newSSID.length() == 0) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"SSID required\"}");
    return;
  }

  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_15dBm);
  WiFi.begin(newSSID.c_str(), newPass.c_str());

  unsigned long startAttempt = millis();
  unsigned long lastAnimFrame = 0;
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 12000) {
    if (millis() - lastAnimFrame >= 15) {
      lastAnimFrame = millis();
      stepConnectingSwirl();
    }
    delay(5);
  }

  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(false);
    WiFi.mode(WIFI_AP);
    server.send(401, "application/json", "{\"ok\":false,\"error\":\"Connection failed after 12s. Please check your passkey and try again.\"}");
    return;
  }

  apClientConnected = false;
  for (int i = 0; i < 4; i++) {
    setLed(BTN_LEDS[i], false);
  }
  connectedIdlePulse = true;
  updateConnectedIdlePulse();

  String assignedIP = WiFi.localIP().toString();
  String mdnsHost   = getActiveMdnsHost();
  preferences.begin("wifi-creds", false);
  preferences.putString("ssid", newSSID);
  preferences.putString("pass", newPass);
  preferences.end();

  server.send(200, "application/json", "{\"ok\":true,\"ip\":\"" + assignedIP + "\",\"host\":\"" + mdnsHost + "\"}");

  unsigned long waitEnd = millis() + 15000;
  while (millis() < waitEnd) {
    server.handleClient();
    dnsServer.processNextRequest();
    updateConnectedIdlePulse();
    delay(5);
  }
  ESP.restart();
}

void onWiFiEvent(WiFiEvent_t event) {
  if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
    if (inConfigMode) {
      apClientConnected = true;
    }
  } else if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
    if (inConfigMode && WiFi.softAPgetStationNum() == 0) {
      apClientConnected = false;
    }
  }
}

void startConfigPortal() {
  inConfigMode = true;
  apClientConnected = false;
  connectedIdlePulse = false;

  String uniqueSSID = getUniqueSSID();
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(true, true);
  delay(100);

  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_15dBm);
  WiFi.softAPConfig(apIP, apIP, IPAddress(255, 255, 255, 0));
  if (strlen(AP_PASS) >= 8) WiFi.softAP(uniqueSSID.c_str(), AP_PASS, 1);
  else WiFi.softAP(uniqueSSID.c_str(), nullptr, 1);

  dnsServer.start(DNS_PORT, "*", apIP);
  server.on("/", HTTP_GET, sendSetupPage);
  server.on("/scan", HTTP_GET, handleWifiScan);
  server.on("/save", HTTP_POST, handleSave);
  server.onNotFound(sendSetupPage);
  server.begin();
}

bool connectToSavedWiFi() {
  preferences.begin("wifi-creds", true);
  savedSSID = preferences.getString("ssid", "");
  savedPass = preferences.getString("pass", "");
  preferences.end();

  if (savedSSID.length() == 0) return false;

  uniqueMdnsHost = getActiveMdnsHost();
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setHostname(uniqueMdnsHost.c_str());
  WiFi.setTxPower(WIFI_POWER_15dBm);
  WiFi.begin(savedSSID.c_str(), savedPass.c_str());

  unsigned long startAttempt = millis();
  unsigned long lastAnimFrame = 0;
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 12000) {
    if (millis() - lastAnimFrame >= 15) {
      lastAnimFrame = millis();
      stepConnectingSwirl();
    }
    delay(5);
  }

  if (WiFi.status() == WL_CONNECTED) {
    apClientConnected = false;
    for (int i = 0; i < 4; i++) {
      setLed(BTN_LEDS[i], false);
    }
    connectedIdlePulse = true;
    updateConnectedIdlePulse();
    return true;
  }
  return false;
}

void setup() {
  Serial.begin(115200);

  // Keep Feather V2 onboard NeoPixel / STEMMA power off so only the external Jewel lights
  #ifdef NEOPIXEL_I2C_POWER
    pinMode(NEOPIXEL_I2C_POWER, OUTPUT);
    digitalWrite(NEOPIXEL_I2C_POWER, LOW);
  #endif

  // Configure Jumper J1 pin (GPIO 34 is input-only; relies on external pull-up)
  pinMode(JUMPER_J1_PIN, INPUT);
  lastJ1Shorted = (digitalRead(JUMPER_J1_PIN) == LOW);

  // Configure discrete LEDs (Active-LOW: Button 1-4 LEDs start OFF; Bottom LED mirrors Jumper J1)
  for (int i = 0; i < 4; i++) {
    pinMode(BTN_LEDS[i], OUTPUT);
    setLed(BTN_LEDS[i], false);
  }
  pinMode(LED_BOTTOM_PIN, OUTPUT);
  setLed(LED_BOTTOM_PIN, lastJ1Shorted);

  strip.begin();
  strip.clear();
  strip.show();

  // 1. Run 1.5s rainbow startup animation immediately on boot
  runStartupSpinner(STARTUP_SPINNER_MS);

  // Configure all 9 active-HIGH buttons with INPUT_PULLDOWN
  for (int i = 0; i < numPins; i++) {
    pinMode(monitorPins[i], INPUT_PULLDOWN);
    lastStates[i] = digitalRead(monitorPins[i]);
  }

  // Ensure LEDs 1-4 reflect initial button states at startup
  for (int i = 0; i < 4; i++) {
    setLed(BTN_LEDS[i], lastStates[i] == HIGH);
  }

  WiFi.onEvent(onWiFiEvent);

  loadDevicesFromNVS();
  loadActiveDevicesFromNVS();
  loadCtrlConfigFromNVS();

  if (!connectToSavedWiFi()) {
    startConfigPortal();
  } else {
    MDNS.begin(uniqueMdnsHost.c_str());
    MDNS.addService("http", "tcp", 80);
    udp.begin(WIZ_PORT);

    // Sync NeoPixel Jewel with active devices on boot (or keep whitish-green pulse if none)
    syncNeoPixelFromActiveBulbs(false);

    server.on("/", HTTP_GET, sendDashboardPage);
    server.on("/api/info", HTTP_GET, handleApiInfo);
    server.on("/api/rename-host", HTTP_POST, handleApiRenameHost);
    server.on("/api/rename-device", HTTP_POST, handleApiRenameDevice);
    server.on("/api/saved", HTTP_GET, handleApiSaved);
    server.on("/api/active", HTTP_ANY, handleApiActive);
    server.on("/api/ctrl", HTTP_ANY, handleApiCtrl);
    server.on("/api/test-ctrl", HTTP_POST, handleApiTestCtrl);
    server.on("/api/identify", HTTP_POST, handleApiIdentify);
    server.on("/api/ping-active", HTTP_GET, handleApiPingActive);
    server.on("/api/save-devices", HTTP_POST, handleApiSaveDevices);
    server.on("/api/clear-devices", HTTP_POST, handleApiClearDevices);
    server.on("/api/clear-active", HTTP_POST, handleApiClearActive);
    server.on("/api/discover", HTTP_GET, handleApiDiscover);
    server.on("/api/fetch-url", HTTP_POST, handleApiFetchUrl);
    server.on("/reset", HTTP_GET, []() {
      preferences.begin("wifi-creds", false);
      preferences.clear();
      preferences.end();
      server.send(200, "text/plain", "Rebooting Photolux...");
      delay(1000);
      ESP.restart();
    });
    server.begin();
  }
}

void loop() {
  unsigned long now = millis();

  // Monitor Jumper J1 (A2 / GPIO 34) -> Turn Bottom LED (GPIO 4) ON when shorted to GND
  bool j1Shorted = (digitalRead(JUMPER_J1_PIN) == LOW);
  if (j1Shorted != lastJ1Shorted) {
    lastJ1Shorted = j1Shorted;
    setLed(LED_BOTTOM_PIN, j1Shorted);
    delay(25);
  }

  // Expire 2-second save/rename chase animation when finished
  if (saveAnimActive && (long)(now - saveAnimUntilMs) >= 0) {
    saveAnimActive = false;
    restoreJewelState();
  }

  // Monitor all 9 active-HIGH buttons & drive discrete LEDs 1-4
  for (int i = 0; i < numPins; i++) {
    int currentState = digitalRead(monitorPins[i]);

    if (i < 4) {
      bool ledOn = false;
      if (saveAnimActive) {
        // Sequential chase LED 1 -> 2 -> 3 -> 4 -> 1 -> 2 -> 3 -> 4 across 2000 ms (250 ms per step)
        int chaseIdx = ((now - saveAnimStartMs) / 250UL) % 4;
        ledOn = (chaseIdx == i);
      } else if (inConfigMode && apClientConnected) {
        // Stay lit while a client is connected to Photolux_XX setup AP
        ledOn = true;
      } else {
        ledOn = (currentState == HIGH);
      }
      setLed(BTN_LEDS[i], ledOn);
    }

    if (currentState != lastStates[i]) {
      if (currentState == HIGH) {
        handleHardwareButtonPress(i);
      }
      lastStates[i] = currentState;
      delay(25);
    }
  }

  server.handleClient();

  if (inConfigMode) {
    dnsServer.processNextRequest();
    updatePortalVisuals();
  } else {
    updateSaveRainbowAnimation();
    updateChaserAnimation();
    updateConnectedIdlePulse();
  }
}