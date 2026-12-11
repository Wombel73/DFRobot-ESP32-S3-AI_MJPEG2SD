# DFRobot ESP32-S3 AI Cam (DFR1154) – MJPEG2SD

Angepasster Fork von [s60sc/ESP32-CAM_MJPEG2SD](https://github.com/s60sc/ESP32-CAM_MJPEG2SD) (Basis: Version 10.10.4) für das Kameraboard **DFRobot ESP32-S3 AI Cam DFR1154** mit GC2145-Kamera.

Diese Readme beschreibt nur die Änderungen gegenüber dem Original. Funktionen, Konfiguration, Webseite, Bedienung und alle übrigen Einstellungen sind in der [Original-Dokumentation](https://github.com/s60sc/ESP32-CAM_MJPEG2SD#readme) beschrieben und gelten unverändert.

Der Sketch liegt im Ordner `ESP32-CAM_MJPEG2SD/`. Die Lizenz des Originals (`LICENSE`) gilt weiter.

## Arduino-IDE-Einstellungen

Arduino-ESP32 Core 4.0.0, in `ESP32-CAM_MJPEG2SD.h` ist `CAMERA_MODEL_DFRobot_ESP32_S3_AI_CAM` aktiviert.

| Einstellung | Wert |
|---|---|
| Board | ESP32S3 Dev Module |
| USB CDC On Boot | Enabled |
| CPU Frequency | 240 MHz (WiFi) |
| Core Debug Level | None |
| USB DFU On Boot | Disabled |
| Erase All Flash Before Sketch Upload | Disabled |
| Events Run On / Arduino Runs On | Core 1 |
| Flash Mode | QIO 80 MHz |
| Flash Size | 16 MB (128 Mb) |
| JTAG Adapter | Disabled |
| USB Firmware MSC On Boot | Disabled |
| Partition Scheme | 16M Flash (3MB APP/9.9MB FATFS) |
| PSRAM | OPI PSRAM |
| Upload Mode | UART0 / Hardware CDC |
| Upload Speed | 921600 |
| USB Mode | Hardware CDC and JTAG |
| Zigbee Mode | Disabled |

## Änderungen gegenüber dem Original

### Kamera und Board
* Pinbelegung des DFR1154 (Kamera, SD-Karte, Mikrofon, Verstärker) in `camera_pins.h`.
* Der GC2145-Sensor liefert kein JPEG. Das Bild kommt als RGB565 und wird per Software in JPEG umgewandelt (Qualität 55, größerer Stack für den Capture-Task, damit der Watchdog nicht auslöst).
* Auflösung **VGA oder XGA wählbar**. Sie wird beim Kamerastart festgelegt, ein Wechsel braucht einen Neustart. Fällt XGA aus, wird auf VGA zurückgegriffen.
* IR-LED wird nur bei erkannter Nacht eingeschaltet.

### Audio
* Mikrofon (PDM): DC-Blocker und Diagnoseausgabe.
* Audio-Task läuft auf Core 0 mit höherer Priorität, damit er vom Kamera-Task auf Core 1 nicht ausgebremst wird.
* **Gegensprechen (Browser → Lautsprecher):** eingehende Audiopakete laufen über einen Ringpuffer (ca. 0,75 s) mit einem eigenen Wiedergabe-Task. Das Ergebnis ist ein gleichmäßiger Ton ohne Aussetzer, und der Rest wird auch nach Ende der Übertragung noch abgespielt.

### Webdateien
* `MJPEG2SD.htm`, `common.js` (und `Auxil.htm`) sind in die Firmware eingebettet (`src/embeddedData.h`) und werden beim Start nach `/data` auf die SD-Karte geschrieben, wenn sie fehlen oder abweichen. Der Download von GitHub und das Kopieren von Hand entfallen.
* Nach Änderungen im Ordner `data/` die Datei neu erzeugen: `python tools/genEmbedded.py`

### Netzwerk und Stabilität
* Die WLAN-Einrichtungsseite beim ersten Start (Kamera-WLAN, Netzwerk und Passwort wählen) erscheint, solange kein Router eingetragen ist.
* Keine Neustart-Schleife mehr, wenn die Webdateien nicht heruntergeladen werden können.
* Korrigierter Status nach WLAN-Verbindungsversuch, damit der Access Point nicht immer startet.
* Beim Einstecken eines Netzwerkkabels nach einem WLAN-Fallback startet das Gerät neu und läuft über Ethernet.
* Abgesicherter Modus (nur Webserver) nach mehrfachen Abstürzen in Folge.
