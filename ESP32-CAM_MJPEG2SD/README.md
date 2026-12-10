# ESP32-CAM_MJPEG2SD – DFRobot ESP32-S3 AI CAM (DFR1154, GC2145)

Fork von [s60sc/ESP32-CAM_MJPEG2SD](https://github.com/s60sc/ESP32-CAM_MJPEG2SD), angepasst **nur** für das Board
[DFRobot ESP32-S3 AI CAM (SKU DFR1154)](https://wiki.dfrobot.com/SKU_DFR1154_ESP32_S3_AI_CAM) mit dem Kamerasensor **GC2145**.

*English short version: Fork of s60sc/ESP32-CAM_MJPEG2SD adapted only for the DFRobot ESP32-S3 AI CAM (DFR1154) with the GC2145 sensor. The sensor delivers RGB565, so JPEG encoding is done in software. Licensed under AGPL-3.0 like the original.*

Basisversion des Originals: **10.10.4** (`APP_VER` in `src/appGlobals.h`).
Alle Funktionen, Bedienung und Konfiguration entsprechen ansonsten dem Original. Dessen ausführliche Dokumentation steht im Upstream-Repository.

## Teststatus

- Läuft nach den Stabilitätsänderungen (siehe unten) auf dem Entwickler-Board stabil, bisher aber nur kurz getestet.
- Langzeittest: *noch ausstehend – bitte hier Ergebnis eintragen*

## Hardware

| | |
|---|---|
| Board | DFRobot ESP32-S3 AI CAM (DFR1154) |
| Sensor | GC2145 (liefert RGB565, **kein** Hardware-JPEG) |
| Pins | siehe `src/camera_pins.h`, Abschnitt `CAMERA_MODEL_DFRobot_ESP32_S3_AI_CAM` |
| SD-Karte | per SD_MMC (CLK 12, CMD 11, D0 13), **Karte muss eingesteckt sein** |
| IR-LED | GPIO 47, Modus einstellbar (aus / dauerhaft / nur bei Nachterkennung) |

## Anpassungen gegenüber dem Original (Auswahl, kein vollständiger Diff)

- Kamera-Modell fest auf `CAMERA_MODEL_DFRobot_ESP32_S3_AI_CAM` gesetzt (`ESP32-CAM_MJPEG2SD.h`).
- GC2145 liefert RGB565: Umwandlung per Software (`fmt2jpg`) in `camGet()` (`src/mjpeg2sd.cpp`), JPEG-Qualität über `GC_JPEG_QUALITY`.
- Auflösung nur VGA, SVGA oder XGA wählbar; ein Wechsel startet die Kamera neu.
- IR-LED-Steuerung (`irMode`, `irApply()`).
- Stabilität: größerer Stack für `captureTask` (8 KB) und `statusCheckTask` (8 KB); `captureTask` erzwingt eine Pause von mindestens 10 ms, wenn ein Frame länger als das FPS-Intervall dauert (verhindert Task-Watchdog-Resets durch die rechenintensive Software-JPEG-Umwandlung).
- `aec2` wird beim GC2145 übersprungen (vom Sensor nicht unterstützt, vermeidet Warnmeldungen).

Den genauen Unterschied zum Original zeigt die Git-Historie bzw. der Vergleich mit dem Upstream-Repository.

## Bekannte Einschränkungen

- Software-JPEG ist langsamer als ein Hardware-JPEG-Sensor, die erreichbare Bildrate ist deutlich geringer als bei OV2640 & Co.
- Maximal XGA (1024×768).
- Nur für dieses Board getestet.

## Installation (Arduino IDE)

1. Repository herunterladen oder klonen. **Der Ordnername muss `ESP32-CAM_MJPEG2SD` lauten** (gleich wie die `.ino`-Datei), sonst verlangt die Arduino IDE eine Umbenennung.
2. **Wichtig, einmalig:** In `src/appGlobals.h` den Platzhalter in `GITHUB_PATH` auf dieses Repository ändern, z. B. `"/DEIN_GITHUB_NAME/ESP32-CAM_MJPEG2SD/master"`. Die Firmware lädt fehlende Web-Oberflächen-Dateien (Ordner `data/`) beim Start von dort herunter. Ohne korrekten Pfad fehlt die Weboberfläche.
3. Arduino-ESP32-Core in aktueller Version 3.x installieren (das Original verlangt mindestens 3.1.1).
4. Board **ESP32S3 Dev Module** wählen, **PSRAM aktivieren** und ein Partitionsschema mit SPIFFS wählen. Das Original nennt `8M with spiffs (...)` oder `16MB(3MB APP...)`.
   *Hinweis: Die genaue Flash-Größe und weitere Einstellungen bitte hier ergänzen: …*
5. Kompilieren und flashen.
6. Beim ersten Start braucht das Board eine WLAN-/Internetverbindung, um die Dateien aus `data/` zu laden. Danach über das Konfigurationsmenü im Browser einrichten (WLAN, FTP, usw.).

Zugangsdaten (WLAN, FTP, usw.) sind im Code **nicht** hinterlegt, sie werden zur Laufzeit über die Weboberfläche gesetzt.

## Lizenz und Herkunft

Dieses Projekt steht wie das Original unter der **GNU Affero General Public License v3.0** (siehe `LICENSE`).
Ursprüngliche Software: © s60sc 2020–2026, <https://github.com/s60sc/ESP32-CAM_MJPEG2SD>.
Dieser Fork ist ein privates Hobby-Projekt und steht in keiner Verbindung zu s60sc oder DFRobot.
