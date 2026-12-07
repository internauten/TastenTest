// Copyright (c) 2026 die.internauten.ch GmbH
// SPDX-License-Identifier: MIT
//
// Tastenfeld (8 Tasten) -> Raspberry Pi per I2C UND per MQTT. ESP32-C6.
// Variante von firmware_esp32c6 mit WLAN: AutoConnect (Konfigurationsportal) + MQTT.
// Core: arduino-esp32 ab 3.0 (Espressif). Board: ESP32C6 Dev Module
//   (USB CDC On Boot: Enabled, wenn Serial ueber USB-C gewuenscht ist).
// Bibliotheken (Library Manager): "AutoConnect" (Hieromon), "PubSubClient" (Nick O'Leary).
//
// WLAN/MQTT:
//   Ohne gespeicherte Zugangsdaten oder ohne Verbindung oeffnet der ESP32 einen Access Point
//   "TastenTest-Setup" (Passwort "tastentest", Captive Portal). Dort WLAN waehlen, danach unter Menue "MQTT" den
//   Broker eintragen. Die Einstellungen liegen im Flash (NVS). Die Konfigurationsseite ist
//   spaeter auch unter http://<IP-des-ESP32>/_ac erreichbar.
//   Tasten und I2C laufen unabhaengig vom WLAN weiter (WLAN/MQTT laufen in einem eigenen Task).
//   MQTT-Topics: <Praefix>/key/<ID 0..7>  Payload: PRESS_START | SHORT_PRESS | LONG_PRESS |
//                                         RELEASE | DOUBLE_CLICK
//                <Praefix>/status          "online" (retained), Last Will: "offline"
//   Ereignisse, die ohne MQTT-Verbindung entstehen, werden verworfen (nicht nachgeliefert).
//
// Verdrahtung (siehe hardware-esp32c6/TastenTest_ESP32C6.kicad_sch):
//   Tasten 0..7 : IO0, IO1, IO2, IO3, IO6, IO7, IO18, IO19 gegen GND (interner Pull-up)
//   I2C         : SDA = IO20, SCL = IO21  -> Pi SDA (GPIO2) / SCL (GPIO3)
//   INT         : IO22 -> Pi GPIO24, aktiv LOW solange Events im FIFO sind
//   GND         : ESP32-C6 GND <-> Pi GND
//   Nicht verwenden: IO4, IO5, IO8, IO15 (Strapping), IO9 (BOOT-Taste), IO12/13 (USB)
//
// Protokoll: Der Pi liest pro Transaktion 1 Byte (Master-Read).
//   Byte = (Typ << 4) | Tasten-ID (0..7);  0x00 = FIFO leer
//   Typ: 1 = PRESS_START, 2 = SHORT_PRESS, 3 = LONG_PRESS, 4 = RELEASE, 5 = DOUBLE_CLICK
// Ablauf (DOUBLE_CLICK_ENABLED = false, schnell):
//   kurz: START -> SHORT -> RELEASE,  lang: START -> LONG -> RELEASE
// Ablauf (DOUBLE_CLICK_ENABLED = true, SHORT erst nach DOUBLE_MS):
//   kurz:       START -> RELEASE, (nach DOUBLE_MS) SHORT
//   doppel:     START -> RELEASE, START -> DOUBLE -> RELEASE   (kein SHORT)
//   lang:       START -> LONG -> RELEASE

#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <AutoConnect.h>

const uint8_t I2C_ADDR = 0x42;
const uint8_t PIN_SDA = 20, PIN_SCL = 21, PIN_INT = 22;
const uint8_t BTN_PINS[8] = {0, 1, 2, 3, 6, 7, 18, 19};

const uint32_t DEBOUNCE_MS = 20;
const uint32_t LONG_MS = 500;

// true : Doppelklick aktiv; SHORT_PRESS wird um DOUBLE_MS verzoegert (traege Reaktion)
// false: kein Doppelklick; SHORT_PRESS kommt sofort beim Loslassen (schnell)
const bool DOUBLE_CLICK_ENABLED = true;
const uint32_t DOUBLE_MS = 300;  // max. Pause zwischen Loslassen und erneutem Druck

const char* EV_NAMES[6] = {"NONE", "PRESS_START", "SHORT_PRESS", "LONG_PRESS", "RELEASE", "DOUBLE_CLICK"};

enum : uint8_t { EV_NONE = 0, EV_START = 1, EV_SHORT = 2, EV_LONG = 3, EV_RELEASE = 4, EV_DOUBLE = 5 };

// ---- Queue fuer den MQTT-Task (Producer: loop) ----
QueueHandle_t mqttQueue = nullptr;

// ---- FIFO (Producer: loop, Consumer: I2C-Slave-Callback, anderer Task) ----
static portMUX_TYPE fifoMux = portMUX_INITIALIZER_UNLOCKED;
const uint8_t FIFO_SIZE = 64;  // Zweierpotenz
volatile uint8_t fifo[FIFO_SIZE];
volatile uint8_t fHead = 0, fTail = 0;

static inline void updateInt() {
  digitalWrite(PIN_INT, (fHead != fTail) ? LOW : HIGH);
}

void pushEvent(uint8_t type, uint8_t id) {
  portENTER_CRITICAL(&fifoMux);
  uint8_t next = (fHead + 1) & (FIFO_SIZE - 1);
  if (next != fTail) {  // bei Ueberlauf wird das neueste Event verworfen
    fifo[fHead] = (type << 4) | id;
    fHead = next;
  }
  updateInt();
  portEXIT_CRITICAL(&fifoMux);
  if (mqttQueue) {
    uint8_t b = (type << 4) | id;
    xQueueSend(mqttQueue, &b, 0);  // nicht blockierend; bei vollem Puffer verworfen
  }
}

void onRequest() {
  uint8_t b = 0;
  portENTER_CRITICAL(&fifoMux);
  if (fHead != fTail) {
    b = fifo[fTail];
    fTail = (fTail + 1) & (FIFO_SIZE - 1);
  }
  updateInt();
  portEXIT_CRITICAL(&fifoMux);
  Wire.write(b);
}


// ================= WLAN (AutoConnect) und MQTT, laufen in eigenem Task =================
struct MqttCfg {
  char host[64] = "";
  uint16_t port = 1883;
  char user[48] = "";
  char pass[48] = "";
  char prefix[48] = "tastentest";
} cfg;

Preferences prefs;
WebServer webServer;
AutoConnect portal(webServer);
AutoConnectConfig acConfig("TastenTest-Setup", "tastentest");  // Setup-AP (Passwort mind. 8 Zeichen)
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

// Konfigurationsseite "MQTT" (Menue des AutoConnect-Portals)
AutoConnectAux auxMqtt("/mqtt", "MQTT");
AutoConnectAux auxMqttSave("/mqtt_save", "MQTT", false);  // nicht im Menue
ACText(mqttInfo, "Broker fuer die Tasten-Ereignisse (ohne TLS)");
ACInput(inHost, "", "Broker (Host/IP)", "", "z. B. 192.168.1.10");
ACInput(inPort, "1883", "Port", "^[0-9]{1,5}$");
ACInput(inUser, "", "Benutzer (optional)");
ACInput(inPass, "", "Passwort (optional)", "", "", "", AC_Tag_BR);
ACInput(inPrefix, "tastentest", "Topic-Praefix");
ACSubmit(btnSave, "Speichern", "/mqtt_save");
ACText(saveInfo, "Gespeichert. Der ESP32 verbindet sich neu mit dem Broker.");

void loadCfg() {
  prefs.begin("mqtt", true);
  prefs.getString("host", cfg.host, sizeof(cfg.host));
  cfg.port = prefs.getUShort("port", 1883);
  prefs.getString("user", cfg.user, sizeof(cfg.user));
  prefs.getString("pass", cfg.pass, sizeof(cfg.pass));
  String p = prefs.getString("prefix", "tastentest");
  strlcpy(cfg.prefix, p.c_str(), sizeof(cfg.prefix));
  prefs.end();
}

void saveCfg() {
  prefs.begin("mqtt", false);
  prefs.putString("host", cfg.host);
  prefs.putUShort("port", cfg.port);
  prefs.putString("user", cfg.user);
  prefs.putString("pass", cfg.pass);
  prefs.putString("prefix", cfg.prefix);
  prefs.end();
}

String onMqttPage(AutoConnectAux& aux, PageArgument& args) {
  aux["inHost"].as<AutoConnectInput>().value = cfg.host;
  aux["inPort"].as<AutoConnectInput>().value = String(cfg.port);
  aux["inUser"].as<AutoConnectInput>().value = cfg.user;
  aux["inPass"].as<AutoConnectInput>().value = cfg.pass;
  aux["inPrefix"].as<AutoConnectInput>().value = cfg.prefix;
  return String();
}

String onMqttSave(AutoConnectAux& aux, PageArgument& args) {
  strlcpy(cfg.host, args.arg("inHost").c_str(), sizeof(cfg.host));
  long port = args.arg("inPort").toInt();
  cfg.port = (port > 0 && port < 65536) ? (uint16_t)port : 1883;
  strlcpy(cfg.user, args.arg("inUser").c_str(), sizeof(cfg.user));
  strlcpy(cfg.pass, args.arg("inPass").c_str(), sizeof(cfg.pass));
  String pre = args.arg("inPrefix");
  pre.trim();
  strlcpy(cfg.prefix, pre.length() ? pre.c_str() : "tastentest", sizeof(cfg.prefix));
  saveCfg();
  mqtt.disconnect();  // neu verbinden mit den neuen Werten
  mqtt.setServer(cfg.host, cfg.port);
  return String();
}

bool mqttConnect() {
  if (!cfg.host[0]) return false;
  char cid[32];
  snprintf(cid, sizeof(cid), "tastentest-%012llx", (unsigned long long)ESP.getEfuseMac());
  char willTopic[80];
  snprintf(willTopic, sizeof(willTopic), "%s/status", cfg.prefix);
  bool ok = cfg.user[0] ? mqtt.connect(cid, cfg.user, cfg.pass, willTopic, 0, true, "offline")
                        : mqtt.connect(cid, nullptr, nullptr, willTopic, 0, true, "offline");
  if (ok) mqtt.publish(willTopic, "online", true);
  return ok;
}

void netTask(void*) {
  loadCfg();
  auxMqtt.add({mqttInfo, inHost, inPort, inUser, inPass, inPrefix, btnSave});
  auxMqttSave.add({saveInfo});
  portal.join({auxMqtt, auxMqttSave});
  portal.on("/mqtt", onMqttPage, AC_EXIT_AHEAD);
  portal.on("/mqtt_save", onMqttSave, AC_EXIT_AHEAD);

  acConfig.autoReconnect = true;      // bekanntes WLAN nach Ausfall wieder verbinden
  acConfig.portalTimeout = 0;         // Portal bleibt offen, bis eine Verbindung steht
  acConfig.title = "TastenTest";
  portal.config(acConfig);
  mqtt.setServer(cfg.host, cfg.port);

  // blockiert in diesem Task, solange kein WLAN konfiguriert/verbunden ist (Portal laeuft dabei)
  portal.begin();

  uint32_t lastTry = 0;
  for (;;) {
    portal.handleClient();
    if (WiFi.status() == WL_CONNECTED && cfg.host[0]) {
      if (!mqtt.connected() && millis() - lastTry > 5000) {
        lastTry = millis();
        mqttConnect();
      }
      mqtt.loop();
    }
    uint8_t b;
    while (xQueueReceive(mqttQueue, &b, 0) == pdTRUE) {
      if (!mqtt.connected()) continue;  // ohne Verbindung verwerfen
      uint8_t type = b >> 4, id = b & 0x0F;
      char topic[80];
      snprintf(topic, sizeof(topic), "%s/key/%u", cfg.prefix, id);
      mqtt.publish(topic, EV_NAMES[type <= 5 ? type : 0]);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// ---- Tasten ----
struct Button {
  bool stable = false;      // entprellter Zustand (true = gedrueckt)
  bool raw = false;
  uint32_t rawSince = 0;
  uint32_t pressedAt = 0;
  bool longSent = false;
  bool pendingShort = false;  // SHORT_PRESS wartet auf Ablauf von DOUBLE_MS
  uint32_t prevReleaseAt = 0; // Loslassen des kurzen Drucks, der noch wartet
  bool dblCandidate = false;  // aktueller Druck ist der 2. Druck eines Doppelklicks
} btn[8];

void setup() {
  pinMode(PIN_INT, OUTPUT);
  digitalWrite(PIN_INT, HIGH);
  for (uint8_t i = 0; i < 8; i++) pinMode(BTN_PINS[i], INPUT_PULLUP);

  Wire.onRequest(onRequest);
  Wire.begin(I2C_ADDR, PIN_SDA, PIN_SCL, 100000);  // Slave-Modus; Takt wie am Pi (100 kHz)

  mqttQueue = xQueueCreate(64, sizeof(uint8_t));
  xTaskCreate(netTask, "net", 12288, nullptr, 1, nullptr);
}

void loop() {
  uint32_t now = millis();
  for (uint8_t i = 0; i < 8; i++) {
    Button &b = btn[i];
    bool r = (digitalRead(BTN_PINS[i]) == LOW);

    // Doppelklick-Fenster abgelaufen: verzoegertes SHORT_PRESS jetzt senden
    if (b.pendingShort && !b.stable && (now - b.prevReleaseAt) > DOUBLE_MS) {
      b.pendingShort = false;
      pushEvent(EV_SHORT, i);
    }

    if (r != b.raw) {  // Pegelwechsel -> Entprellzeit neu starten
      b.raw = r;
      b.rawSince = now;
    }
    if (b.raw != b.stable && (now - b.rawSince) >= DEBOUNCE_MS) {
      b.stable = b.raw;
      if (b.stable) {
        b.pressedAt = now;
        b.longSent = false;
        b.dblCandidate = DOUBLE_CLICK_ENABLED && b.pendingShort;
        pushEvent(EV_START, i);
      } else {
        if (!b.longSent) {
          if (!DOUBLE_CLICK_ENABLED) {
            pushEvent(EV_SHORT, i);
          } else if (b.dblCandidate) {
            b.pendingShort = false;  // 1. Klick geht im Doppelklick auf
            pushEvent(EV_DOUBLE, i);
          } else {
            b.pendingShort = true;   // SHORT erst senden, wenn kein 2. Klick folgt
            b.prevReleaseAt = now;
          }
        }
        b.dblCandidate = false;
        pushEvent(EV_RELEASE, i);
      }
    }
    if (b.stable && !b.longSent && (now - b.pressedAt) >= LONG_MS) {
      b.longSent = true;
      if (b.pendingShort) {  // 1. Klick vor dem langen Druck nicht verlieren
        b.pendingShort = false;
        pushEvent(EV_SHORT, i);
      }
      pushEvent(EV_LONG, i);
    }
  }
  delay(1);  // andere Tasks (WLAN/MQTT) zum Zug kommen lassen
}
