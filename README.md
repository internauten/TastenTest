# TastenTest

[![Software: MIT](https://img.shields.io/badge/Software-MIT-yellow.svg)](LICENSE) [![Hardware: CERN-OHL-P-2.0](https://img.shields.io/badge/Hardware-CERN--OHL--P--2.0-blue.svg)](hardware/LICENSE) [![KiCad](https://img.shields.io/badge/KiCad-10-314CB0?logo=kicad&logoColor=white)](hardware/) [![Raspberry Pi Pico](https://img.shields.io/badge/Raspberry%20Pi-Pico%20%2F%20Pico%202-C51A4A?logo=raspberrypi&logoColor=white)](https://www.raspberrypi.com/products/raspberry-pi-pico/) [![ESP32-C6](https://img.shields.io/badge/Espressif-ESP32--C6-E7352C?logo=espressif&logoColor=white)](hardware-esp32c6/) [![Sponsoring](https://img.shields.io/badge/Sponsoring-%E2%99%A5-ea4aaa?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/internauten)

Tastenfeld mit 8 Tasten, das seine Ereignisse per **I2C** an einen Raspberry Pi überträgt.
Ein Raspberry Pi Pico (oder Pico 2) liest die Tasten, entprellt sie, erkennt Klick-Beginn,
Short Press, Long Press und Klick-Ende und stellt diese Ereignisse dem Pi als I2C-Slave bereit.

> **Hinweis:** I2S ist ein Audio-Bus und für Tastenereignisse ungeeignet. Verwendet wird deshalb I2C.

> **Status:** Firmware, Pi-Skript und Schaltplan sind geschrieben, aber noch **nicht auf Hardware getestet**.
> Der Schaltplan wurde mit dem KiCad-ERC geprüft (0 Fehler).

## Inhalt

| Pfad | Beschreibung |
|---|---|
| [firmware/firmware.ino](firmware/firmware.ino) | Pico-Firmware (Arduino-Pico) |
| [raspi/tasten.py](raspi/tasten.py) | Python-Beispiel für den Pi: liest die Ereignisse aus |
| [hardware/](hardware/) | KiCad-Projekt (Schaltplan, Symbol, Leiterplatte) und Stückliste `BOM.csv` |
| [schema.svg](schema.svg) | Übersichtsschema (Blockdiagramm der Verdrahtung) |
| [firmware_esp32c6/](firmware_esp32c6/) | Firmware für die ESP32-C6-Variante (Arduino-ESP32) |
| [firmware_esp32c6_mqtt/](firmware_esp32c6_mqtt/) | ESP32-C6-Firmware mit WLAN (AutoConnect) und MQTT zusätzlich zu I2C |
| [hardware-esp32c6/](hardware-esp32c6/) | KiCad-Projekt (Schaltplan, Leiterplatte) und Stückliste der ESP32-C6-Variante |

## Funktionsweise

```
 8 Tasten ──► Pico (Entprellen, Zustandsautomat, FIFO) ──I2C──► Raspberry Pi
                          │                                        ▲
                          └────────── INT (aktiv LOW) ────────────┘
```

1. Der Pico fragt alle Tasten ab und entprellt sie (20 ms).
2. Pro Taste erzeugt ein kleiner Zustandsautomat die Ereignisse und legt sie in einen FIFO (64 Einträge).
3. Sobald der FIFO nicht leer ist, zieht der Pico die Leitung **INT** auf LOW.
4. Der Pi reagiert auf INT, liest den FIFO per I2C Byte für Byte leer und wertet die Ereignisse aus.

### Ereignisse

| Ereignis | Code | Wann |
|---|---|---|
| `PRESS_START` (Klick-Init) | 1 | Taste wird gedrückt (nach Entprellung) |
| `SHORT_PRESS` | 2 | Taste wird vor Ablauf der Long-Press-Zeit losgelassen |
| `LONG_PRESS` | 3 | Taste wird länger als 500 ms gehalten (einmalig, noch während sie gedrückt ist) |
| `RELEASE` (Klick-Ende) | 4 | Taste wird losgelassen (immer, auch nach Long Press) |
| `DOUBLE_CLICK` | 5 | Zweiter kurzer Druck, dessen Beginn höchstens 300 ms nach dem Loslassen des ersten kurzen Drucks lag (nur mit `DOUBLE_CLICK_ENABLED = true`) |

### Betriebsart: schnell oder mit Doppelklick

In [firmware/firmware.ino](firmware/firmware.ino) wählt die Konstante `DOUBLE_CLICK_ENABLED` die Betriebsart:

| | `false` (schnell) | `true` (mit Doppelklick) |
|---|---|---|
| `SHORT_PRESS` kommt | sofort beim Loslassen | erst `DOUBLE_MS` (300 ms) nach dem Loslassen |
| `DOUBLE_CLICK` | gibt es nicht | ja |
| kurzer Druck | `PRESS_START → SHORT_PRESS → RELEASE` | `PRESS_START → RELEASE`, nach 300 ms `SHORT_PRESS` |
| Doppelklick | zwei einzelne kurze Drücke | `PRESS_START → RELEASE`, `PRESS_START → DOUBLE_CLICK → RELEASE` (kein `SHORT_PRESS`) |
| langer Druck | `PRESS_START → LONG_PRESS → RELEASE` | `PRESS_START → LONG_PRESS → RELEASE` |

Hinweise zur Betriebsart mit Doppelklick:

- `RELEASE` (Klick-Ende) kommt weiterhin sofort. Das `SHORT_PRESS` folgt also **nach** dem `RELEASE`.
- Folgt auf einen kurzen Klick ein langer Druck, wird das wartende `SHORT_PRESS` des ersten Klicks unmittelbar vor `LONG_PRESS` gesendet.
- Ein dritter schneller Klick löst kein weiteres `DOUBLE_CLICK` aus. Erst der vierte bildet mit dem dritten wieder einen Doppelklick.
- In der schnellen Betriebsart lässt sich `SHORT_PRESS` erst beim Loslassen bestimmen und kommt deshalb unmittelbar vor `RELEASE`.

### I2C-Protokoll

- Der Pico ist **I2C-Slave** mit der Adresse `0x42`, der Pi der Master.
- Der Pi liest pro Transaktion **1 Byte**: `(Typ << 4) | Tasten-ID`
  - Typ: Code aus der Tabelle oben (1–5)
  - Tasten-ID: 0–7 (Taste 1 = ID 0)
  - `0x00` bedeutet: FIFO leer
- Beispiel: `0x23` = `SHORT_PRESS` von Taste 3 (ID 3).
- Läuft der FIFO über (mehr als 63 ungelesene Ereignisse), werden die neuesten Ereignisse verworfen.

### Wichtige Parameter

In [firmware/firmware.ino](firmware/firmware.ino):

| Konstante | Standard | Bedeutung |
|---|---|---|
| `I2C_ADDR` | `0x42` | I2C-Adresse des Pico |
| `DEBOUNCE_MS` | 20 | Entprellzeit |
| `LONG_MS` | 500 | Zeit bis `LONG_PRESS` |
| `DOUBLE_CLICK_ENABLED` | `true` | Doppelklick ein/aus (aus = schnelle Reaktion, siehe oben) |
| `DOUBLE_MS` | 300 | Maximale Pause zwischen zwei Klicks, zugleich Verzögerung von `SHORT_PRESS` |
| `BTN_PINS` | GP10–GP17 | Pins der Tasten |
| `PIN_SDA` / `PIN_SCL` / `PIN_INT` | GP4 / GP5 / GP6 | Bus- und Interrupt-Pins |

In [raspi/tasten.py](raspi/tasten.py): `I2C_BUS` (1), `I2C_ADDR` (0x42), `INT_GPIO` (24) und die Funktion `on_event()` für eigene Logik.

## Hardware

### Verdrahtung

| Signal | Pico | Raspberry Pi |
|---|---|---|
| Tasten 0–7 | GP10–GP17 gegen GND | – |
| SDA | GP4 (Pin 6) | GPIO2 (Pin 3) |
| SCL | GP5 (Pin 7) | GPIO3 (Pin 5) |
| INT | GP6 (Pin 9) | GPIO24 (Pin 18) |
| Versorgung | VSYS (Pin 39) über Diode D1 | 5 V (Pin 2) |
| GND | GND | GND (z. B. Pin 6) |

Alle Pegel sind 3,3 V, ein Pegelwandler wird nicht benötigt. Die Pull-ups auf SDA/SCL sind auf dem Pi bereits vorhanden.

### Tasten

Jeder Taster verbindet seinen GPIO mit GND. Im Ruhezustand hält der **interne Pull-up** (`INPUT_PULLUP`)
den Pin auf HIGH, beim Drücken liegt er auf LOW. Ein 100-nF-Kondensator parallel zum Taster
(zwischen GPIO und GND) dämpft das Prellen. Er ist optional.

### Anzahl der Tasten

Dieses Projekt ist für **8 Tasten** ausgelegt. Der Pico kann mehr:

- **Direkt verdrahtet:** bis zu **23 Tasten**. Der Pico (und der Pico 2) bringt 26 nutzbare GPIOs heraus (GP0–GP22, GP26–GP28). Davon belegen SDA, SCL und INT drei Pins. GP23–GP25 und GP29 sind intern belegt und nicht herausgeführt.
- **Als Matrix:** mit den 23 freien Pins z. B. 11 × 12 = 132 Tasten. Dafür braucht jede Taste eine Diode, und die Firmware muss die Matrix scannen.
- **Mit Portexpander:** z. B. MCP23017 (16 Eingänge pro Chip) am I2C des Pico, sinnvoll nur bei sehr vielen Tasten.

Grenzen des aktuellen Stands:

- Das Protokoll-Byte hat nur 4 Bit für die Tasten-ID, es unterstützt daher höchstens **16 Tasten** (ID 0–15). Für mehr Tasten muss das Format geändert werden, z. B. 5 Bit ID (32 Tasten) und 3 Bit Typ (Typen bis 7).
- Die Firmware ist auf 8 Tasten festgelegt (`BTN_PINS`, `btn[8]` und die Schleifen darüber). Das Pi-Skript wertet die ID mit `b & 0x0F` aus.
- Schaltplan und Leiterplatte müssen für weitere Tasten erweitert werden.

### Anschluss J1 (Stiftleiste 1×5 zum Pi)

| J1 | Signal | Pi-Pin |
|---|---|---|
| 1 | +5V | Pin 2 (5V) |
| 2 | GND | Pin 6 |
| 3 | SDA | Pin 3 (GPIO2) |
| 4 | SCL | Pin 5 (GPIO3) |
| 5 | INT | Pin 18 (GPIO24) |

### Stromversorgung

Die 5 V vom Pi gehen über die Schottky-Diode D1 (SS14) an **VSYS** des Pico. C9 (10 µF) puffert VSYS.
Die Diode verhindert, dass der Pi über den USB-Anschluss des Pico mit Strom gespeist wird, falls dort
gleichzeitig USB steckt. Der 3V3-Pin des Pico bleibt unbeschaltet.

### Leiterplatte (KiCad)

- Das Projekt liegt in [hardware/](hardware/): `TastenTest.kicad_sch` (Schaltplan), `TastenTest.kicad_pcb` (Leiterplatte), `TastenTest.kicad_sym` (Projektsymbol des Pico), `BOM.csv` (Stückliste).
- Der Pico wird als **Modul** auf die Leiterplatte gelötet (Castellated-Pads), Footprint `RaspberryPi_Pico_SMD`.
- Der Footprint gilt für **Pico und Pico 2** gleichermaßen (gleiche Bauform und Belegung). Welches Modul bestückt wird, bestimmt das Board in der Arduino IDE (siehe unten).
- Der Schaltplan enthält eigene Minimalsymbole. In KiCad unter *Werkzeuge → Symbole aus Bibliothek aktualisieren* lassen sich die Originalsymbole einsetzen, das beseitigt die ERC-Warnungen `lib_symbol_mismatch`.

### Stückliste

| Ref | Anz. | Wert | Footprint |
|---|---|---|---|
| U1 | 1 | Raspberry Pi Pico (oder Pico 2) | `Module:RaspberryPi_Pico_SMD` |
| SW1–SW8 | 8 | Taster 6×6 mm | `Button_Switch_THT:SW_PUSH_6mm` |
| C1–C8 | 8 | 100 nF | `Capacitor_SMD:C_0805_2012Metric` |
| C9 | 1 | 10 µF | `Capacitor_SMD:C_1206_3216Metric` |
| D1 | 1 | SS14 (Schottky) | `Diode_SMD:D_SMA` |
| J1 | 1 | Stiftleiste 1×5, RM 2,54 | `Connector_PinHeader_2.54mm:PinHeader_1x05_P2.54mm_Vertical` |

Die Zuordnung Taster → Pico-Pin: SW1 → GP10, SW2 → GP11, … SW8 → GP17 (Tasten-ID = Nummer − 1).

## Inbetriebnahme

### 1. Firmware auf den Pico

1. In der Arduino IDE den Core **"Raspberry Pi Pico/RP2040/RP2350"** von Earle Philhower (Arduino-Pico) installieren.
2. Board wählen: *Raspberry Pi Pico* bzw. *Raspberry Pi Pico 2*.
3. BOOTSEL-Taste am Pico gedrückt halten, USB anstecken, loslassen.
4. [firmware/firmware.ino](firmware/firmware.ino) öffnen und hochladen.

Das Flashen funktioniert auch auf der fertigen Platine am Pi: USB am Pico und gleichzeitig 5 V vom Pi sind durch D1 abgesichert.

### 2. Raspberry Pi

```bash
sudo raspi-config               # Interface Options -> I2C aktivieren
sudo apt install i2c-tools
pip install smbus2 gpiozero     # ggf. in einem venv
i2cdetect -y 1                  # 0x42 muss erscheinen
python3 raspi/tasten.py
```

Die Ausgabe sieht beim Drücken von Taste 3 (ID 2) so aus:

```
Taste 2: PRESS_START
Taste 2: SHORT_PRESS
Taste 2: RELEASE
```

## Variante ESP32-C6

Gleiche Funktion und gleiches I2C-Protokoll, aber mit einem **ESP32-C6-MINI-1-N4** (Modul mit 4 MB Flash und PCB-Antenne) statt des Pico.
Das KiCad-Projekt (Schaltplan, Leiterplatte) und die Stückliste liegen in [hardware-esp32c6/](hardware-esp32c6/), die Firmware in [firmware_esp32c6/](firmware_esp32c6/).
Das Pi-Skript [raspi/tasten.py](raspi/tasten.py) bleibt unverändert.

> **Status:** Der Schaltplan wurde mit dem KiCad-ERC geprüft (0 Fehler, 1 Warnung `lib_symbol_mismatch` beim AP2112K, behebbar mit *Symbole aus Bibliothek aktualisieren*).
> Die Leiterplatte ist geroutet (siehe unten). Die Firmware ist nicht kompiliert und **nicht auf Hardware getestet**.

### Verdrahtung

| Signal | ESP32-C6 | Raspberry Pi |
|---|---|---|
| Tasten 0–7 | IO0, IO1, IO2, IO3, IO6, IO7, IO18, IO19 gegen GND | – |
| SDA | IO20 | GPIO2 (Pin 3) |
| SCL | IO21 | GPIO3 (Pin 5) |
| INT | IO22 | GPIO24 (Pin 18) |
| BOOT-Taste (SW10) | IO9 | – |
| USB D− / D+ (USB-C, J2) | IO12 / IO13 | – |
| UART-Debug (J3, optional) | TXD0 / RXD0 | – |

Die Strapping-Pins IO4, IO5, IO8 und IO15 bleiben frei. Alle Pegel sind 3,3 V. Der Anschluss J1 zum Pi ist wie bei der Pico-Variante belegt.

### Unterschiede zur Pico-Variante

- **Spannungsversorgung:** Die 5 V vom Pi (J1) und VBUS vom USB-C (J2) gehen je über eine Schottky-Diode (D1, D2) auf VSYS. Ein LDO AP2112K-3.3 (U2) erzeugt daraus 3,3 V für das Modul.
- **Reset und Boot:** EN hat einen 10-kΩ-Pull-up und 1 µF nach GND, dazu die Reset-Taste SW9. SW10 zieht IO9 beim Reset auf GND und startet so den Download-Modus.
- **USB-C:** Der C6 hat ein natives USB-Serial/JTAG. Ein USB-UART-Baustein ist nicht nötig. CC1 und CC2 haben je 5,1 kΩ nach GND.
- **Tasten:** Wie beim Pico gibt es optional 100 nF parallel zu jedem Taster.

### Leiterplatte (KiCad)

- Projekt: [hardware-esp32c6/TastenTest_ESP32C6.kicad_pro](hardware-esp32c6/TastenTest_ESP32C6.kicad_pro), Schaltplan `TastenTest_ESP32C6.kicad_sch`, Leiterplatte `TastenTest_ESP32C6.kicad_pcb`, Stückliste `BOM.csv`.
- Format 166 × 70 mm, zweilagig, mit GND-Fläche auf beiden Seiten und vier M3-Befestigungslöchern.
- Oben sitzen die 8 Tasten im Raster von 18 mm mit ihren Entprell-Kondensatoren darunter. Unten links liegen J1 und die Spannungsversorgung, an der unteren Kante die USB-C-Buchse J2.
- Das Modul U1 sitzt rechts. Die **Antenne ragt über die Platinenkante**, die Keep-out-Zone des Moduls liegt außerhalb der Platine. In der Randzone von 5,4 mm entlang der rechten Kante darf kein Kupfer liegen.
- Die Footprints sind über die Netzliste mit dem Schaltplan verknüpft. Änderungen am Schaltplan lassen sich mit *Aktualisieren von Leiterplatte aus Schaltplan* (F8) übernehmen.

**Stand:** Die Leiterplatte ist geroutet. Der KiCad-DRC meldet keine unverbundenen Elemente und keine Fehler, nur 2 × `silk_edge_clearance` am Modul (der Silkscreen des Moduls reicht an die Platinenkante). Die Leiterplatte ist noch nicht gefertigt und **nicht auf Hardware getestet**.

### Firmware

1. In der Arduino IDE den Core **esp32** von Espressif (Version 3.0 oder neuer) installieren.
2. Board *ESP32C6 Dev Module* wählen. Für `Serial` über USB-C *USB CDC On Boot: Enabled* setzen.
3. BOOT (SW10) gedrückt halten, kurz RESET (SW9) drücken, loslassen, dann [firmware_esp32c6/firmware_esp32c6.ino](firmware_esp32c6/firmware_esp32c6.ino) hochladen.
4. Am Pi wie oben prüfen: `i2cdetect -y 1` muss `0x42` zeigen.

Gegenüber der Pico-Firmware sind nur die Pins, der I2C-Start (`Wire.begin(Adresse, SDA, SCL, Takt)`) und der FIFO-Schutz (Spinlock statt `noInterrupts()`) geändert.

> **Zu prüfen:** Beim ESP32-Core kann das Byte aus `onRequest` je nach Version erst bei der folgenden Lesung gesendet werden. Dann kommen die Ereignisse am Pi um eine Lesung verzögert an, oder das erste gelesene Byte ist `0x00`.

### Variante mit WLAN und MQTT

[firmware_esp32c6_mqtt/](firmware_esp32c6_mqtt/) sendet jedes Ereignis zusätzlich per **MQTT**. I2C und INT laufen unverändert weiter, das Pi-Skript bleibt nutzbar. Auf der Hardware ändert sich nichts.

- **WLAN-Einrichtung:** Mit der Bibliothek [AutoConnect](https://github.com/Hieromon/AutoConnect) (Hieromon). Hat der ESP32 keine Zugangsdaten oder keine Verbindung, öffnet er den Access Point `TastenTest-Setup` (Passwort `tastentest`) mit Captive Portal. Dort wählst du das WLAN. Im Menü **MQTT** trägst du Broker, Port, Benutzer, Passwort und Topic-Präfix ein. Alles liegt im Flash. Später ist die Seite unter `http://<IP>/_ac` erreichbar.
- **MQTT:** Mit [PubSubClient](https://github.com/knolleary/pubsubclient), ohne TLS.

| Topic | Payload |
|---|---|
| `<Präfix>/key/<ID 0–7>` | `PRESS_START`, `SHORT_PRESS`, `LONG_PRESS`, `RELEASE` oder `DOUBLE_CLICK` |
| `<Präfix>/status` | `online` (retained), Last Will `offline` |

- **Entkopplung:** WLAN und MQTT laufen in einem eigenen Task. Tasten und I2C arbeiten auch ohne WLAN weiter. Ereignisse ohne MQTT-Verbindung werden verworfen und nicht nachgeliefert.
- **Bibliotheken** im Library Manager der Arduino IDE: `AutoConnect` und `PubSubClient`.

> **Nicht geprüft:** Die Firmware ist nicht kompiliert und nicht getestet. AutoConnect (letzte Version 1.4.2) ist nach meiner Recherche nirgends als kompatibel mit dem ESP32-C6 und dem Arduino-Core 3.x bestätigt. Der C6 braucht Core 3.x. Falls das Kompilieren oder der WLAN-Start scheitert, liegt es wahrscheinlich daran.

## Fehlersuche

| Symptom | Mögliche Ursache |
|---|---|
| `i2cdetect` zeigt `0x42` nicht | I2C am Pi nicht aktiviert; SDA/SCL vertauscht; GND nicht verbunden; Firmware nicht geflasht |
| Tasten reagieren nicht | Taster nicht gegen GND verdrahtet; falsche GPIO-Zuordnung in `BTN_PINS` |
| Ereignisse kommen nur verzögert (ca. 1 s) | INT-Leitung nicht angeschlossen oder falscher GPIO. Das Skript liest sonst nur per Sicherheits-Timeout |
| Doppelte oder fehlende Ereignisse | Prellen: `DEBOUNCE_MS` erhöhen, Kondensator parallel zur Taste |
| Bus hängt gelegentlich | Clock-Stretching/Timing: Bus-Takt am Pi senken, z. B. `dtparam=i2c_arm_baudrate=100000` in `/boot/firmware/config.txt` |

## Erweiterungsideen

- Weitere Ereignisse (Dreifachklick) als zusätzliche Typ-Codes ergänzen.
- Long-Press-Wiederholung (Auto-Repeat) in der Firmware.
- Pi-Skript als systemd-Dienst starten oder Ereignisse per MQTT weitergeben.

## Lizenz

Das Projekt steht unter zwei Lizenzen:

| Bereich | Lizenz |
|---|---|
| Firmware (`firmware/`), Pi-Skript (`raspi/`), Dokumentation | MIT, siehe [LICENSE](LICENSE) |
| Hardware (`hardware/`: Schaltplan, Leiterplatte, Symbol, Stückliste) | CERN Open Hardware Licence Version 2 – Permissive (CERN-OHL-P-2.0), siehe [hardware/LICENSE](hardware/LICENSE) |

Copyright (c) 2026 die.internauten.ch GmbH
