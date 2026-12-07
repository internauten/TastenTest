// Copyright (c) 2026 die.internauten.ch GmbH
// SPDX-License-Identifier: MIT
//
// Tastenfeld (8 Tasten) -> Raspberry Pi per I2C. ESP32-C6 als I2C-Slave.
// Core: arduino-esp32 ab 3.0 (Espressif). Board: ESP32C6 Dev Module
//   (USB CDC On Boot: Enabled, wenn Serial ueber USB-C gewuenscht ist).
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

const uint8_t I2C_ADDR = 0x42;
const uint8_t PIN_SDA = 20, PIN_SCL = 21, PIN_INT = 22;
const uint8_t BTN_PINS[8] = {0, 1, 2, 3, 6, 7, 18, 19};

const uint32_t DEBOUNCE_MS = 20;
const uint32_t LONG_MS = 500;

// true : Doppelklick aktiv; SHORT_PRESS wird um DOUBLE_MS verzoegert (traege Reaktion)
// false: kein Doppelklick; SHORT_PRESS kommt sofort beim Loslassen (schnell)
const bool DOUBLE_CLICK_ENABLED = true;
const uint32_t DOUBLE_MS = 300;  // max. Pause zwischen Loslassen und erneutem Druck

enum : uint8_t { EV_NONE = 0, EV_START = 1, EV_SHORT = 2, EV_LONG = 3, EV_RELEASE = 4, EV_DOUBLE = 5 };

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
}
