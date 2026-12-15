# DFRobot ESP32-S3 AI Cam (DFR1154) – MJPEG2SD

Modified fork of [s60sc/ESP32-CAM_MJPEG2SD](https://github.com/s60sc/ESP32-CAM_MJPEG2SD) (based on version 10.10.4) for the **DFRobot ESP32-S3 AI Cam DFR1154** camera board with a GC2145 sensor.

This readme only describes the changes compared to the original. Features, configuration, web page, usage and all other settings are described in the [original documentation](https://github.com/s60sc/ESP32-CAM_MJPEG2SD#readme) and apply unchanged.

The sketch is in the `ESP32-CAM_MJPEG2SD/` folder. The license of the original (`LICENSE`, AGPL-3.0) still applies.

## Arduino IDE settings

Arduino-ESP32 core 4.0.0. In `ESP32-CAM_MJPEG2SD.h` the define `CAMERA_MODEL_DFRobot_ESP32_S3_AI_CAM` is enabled.

| Setting | Value |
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

## Changes compared to the original

### Camera and board
* Pin assignment of the DFR1154 (camera, SD card, microphone, amplifier) in `camera_pins.h`.
* The GC2145 sensor does not deliver JPEG. The image arrives as RGB565 and is converted to JPEG in software (quality 55, larger stack for the capture task so the watchdog does not trigger). Hardware JPEG is therefore not available on this board (confirmed by DFRobot support).
* **VGA, SVGA or XGA selectable.** The resolution is fixed at camera start, so changing it requires a restart. If SVGA or XGA fails, the camera falls back to VGA.
* The IR LED is only switched on when night is detected.
* **Black/white at night:** new setting `bwMode` (Off / Always / Night only, default Night only). When active, the frame is reduced to luma and encoded as a neutral grey JPEG. This removes colour noise and false colours under IR light. It is deliberately a normal 3-component JPEG, because the decoder used by motion detection cannot read single-component (grayscale) JPEGs. Uses the existing night detection (Night Switch).
* **Night enhancement** (`nightEnh`): applies to the black/white image. *Auto levels* stretches the used brightness range and lifts mid tones, *Levels + denoise* additionally averages static image areas over several frames (motion adaptive, moving objects are not smeared). Black/white, Night enhancement and Night FPS limit are set in the Camera Control panel next to Resolution.
* **Night FPS limit** (`nightFPS`, default 4, 0 = off): while night is detected the frame rate is limited to this value (only if it is lower than the configured FPS) and restored by day. Gives the capture task more time per frame and makes recordings smaller. AVI playback speed uses the actual recorded rate, as before.

### Version
* This adaptation has its own version number `FORK_VER` (in `src/appGlobals.h`), independent of the original `APP_VER`. It is shown in the footer of the web page as `DFR x.y.z (s60 10.10.4)` and in the boot log. Increase it with every release.
* **1.1.2**: fixes `errno 23` (too many open files): the SD log file was opened again on every call without closing the old handle. It is now opened only once, and the SD card allows 10 open files instead of 5.
* **1.1.1**: merge of the web interface 1.1.0 with the SD monitor 1.0.8.
* **1.0.8**: SD monitor (`sdMonitor.cpp`): every 30 s a test file is written, synced and read back. After 3 failures in a row, or a hanging access (about 2 min), the board restarts. After such a restart the card is never formatted and `/data` is not deleted. At most 3 restarts in a row, then only a warning.
* **1.0.5**: the reason of the last reset (`Last reset reason: Power on / BROWNOUT / Task watchdog / Exception/panic ...`) is written to the SD log file right after `Opened SD file for logging`.
* **1.1.0**: modern dark web interface (CSS only, no functional change): new top bar with tabs and action buttons, card style settings panels with section headings, phone layout (stream first, horizontal icon bar, full width panels, 2x2 action buttons), one line status bar at the bottom.
* **1.0.4**: WiFi code (`wifiEth.cpp`) is back to the unmodified original of s60sc 10.10.4. This removes the WiFi retry/self-healing (1.0.3), the WiFi diagnostics (1.0.2) and the modem sleep change. Everything else stays.
* **1.0.3**: WiFi self healing. If the connection cannot be established (observed: `ASSOC_EXPIRE` towards a repeater, after which all simple retries also failed while a fresh boot connects), the retry task escalates: 2 x `reconnect`, then 2 x full WiFi restart (station only, as at boot), then a reboot after about 75 s (during a recording only after about 10 min). Not active while a client is connected to the setup access point.
* **1.0.2**: WiFi diagnostics in the log: all access points with the configured SSID (BSSID, signal, channel), a list of all visible networks, the disconnect reason (e.g. `AUTH_FAIL`, `4WAY_HANDSHAKE_TIMEOUT`, `NO_AP_FOUND`) and the BSSID actually connected to.
* **1.0.1**: fixes day/night flapping (the IR LED made the image brighter, which was detected as day, so IR, FPS and black/white switched every ~8 s): the brightness added by the IR LED is measured and subtracted, plus 3 % hysteresis and a 30 s minimum dwell time. SD card clock lowered from 40 to 20 MHz (sporadic `Failed to save to configs file` / unreadable files).
* **1.0.0**: first numbered release. Night mode (black/white, night enhancement, night FPS limit), embedded web files, voice output buffering, WiFi retry task, WiFi modem sleep off. The experimental night sensor boost was removed again (no visible effect).

### Audio
* Microphone (PDM): DC blocker and diagnostic output.
* The audio task runs on core 0 with a higher priority so the camera task on core 1 cannot starve it.
* **Talk-back (browser → speaker):** incoming audio packets go through a ring buffer (about 0.75 s) with a dedicated playback task. The result is smooth sound without dropouts, and the remainder is still played after the transmission has ended.

### Web files
* `MJPEG2SD.htm`, `common.js` (and `Auxil.htm`) are embedded in the firmware (`src/embeddedData.h`) and written to `/data` on the SD card at startup if they are missing or different. Downloading from GitHub and copying by hand are no longer needed.
* After changing files in the `data/` folder, regenerate the header: `python tools/genEmbedded.py`

### Network and stability
* The WiFi setup page on first start (camera access point, choose network and password) is shown as long as no router is configured.
* WiFi modem sleep is always off (the stock default was on). Modem sleep caused ping times of 600-1400 ms and dropouts while streaming.
* If the first WiFi connection after boot fails (e.g. camera moved to a repeater with the same SSID that needs longer to join), the camera now keeps retrying every 15 s instead of staying in access point mode until restart. Initial connect timeout raised from 5 s to 10 s.
* No restart loop any more when the web files cannot be downloaded.
* Corrected status after a WiFi connection attempt, so the access point no longer always starts.
* If a network cable is plugged in after a WiFi fallback, the device restarts and runs over Ethernet.
* Safe mode (web server only) after several crashes in a row.
