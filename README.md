# DFRobot ESP32-S3 AI Cam (DFR1154) – MJPEG2SD

Modified fork of [s60sc/ESP32-CAM_MJPEG2SD](https://github.com/s60sc/ESP32-CAM_MJPEG2SD) (based on version 10.10.4) for the **DFRobot ESP32-S3 AI Cam DFR1154** camera board with a GC2145 sensor.

This readme only describes the changes compared to the original. Features, configuration, web page, usage and all other settings are described in the [original documentation](https://github.com/s60sc/ESP32-CAM_MJPEG2SD#readme) and apply unchanged.

The sketch is in the `ESP32-CAM_MJPEG2SD/` folder. The license of the original (`LICENSE`, AGPL-3.0) still applies.

## Disclaimer

**Use at your own risk.** This is an unofficial community adaptation for the DFRobot ESP32-S3 AI Cam (DFR1154). It is provided as is, without warranty of any kind. The author is not responsible for damage to hardware, SD cards, data loss or any other consequences of using it.

- Not affiliated with DFRobot or with the author of the original project. Your DFRobot warranty may not cover problems caused by custom firmware.
- Tested only on the DFR1154 board. On other boards the pin settings may not fit and could damage the hardware.
- The software encoder keeps one CPU core busy and the IR LED is on at night, so the board can get warm. Keep an eye on the temperature, especially in a closed housing or in the sun.
- The camera writes to the SD card all the time, which wears the card, and a crash during a write can damage the file system. Back up important recordings.
- Unlike the original, this version never formats the SD card automatically if it cannot be mounted (`formatIfMountFailed` is off by default since 1.1.25). Format the card as FAT32 yourself and keep a backup.
- A wrong file during an OTA update can make the board unusable until it is flashed again over USB.

## Arduino IDE settings

Arduino-ESP32 core 4.0.0. In `ESP32-CAM_MJPEG2SD.h` the define `CAMERA_MODEL_DFRobot_ESP32_S3_AI_CAM` is enabled.

**Additional library:** the camera image is encoded with the Arduino library **`esp_new_jpeg`** (Espressif JPEG encoder, e.g. the packaging by SunFounder, `arduino-esp-new-jpeg`). Install it before compiling. If you do not want to install it, set `USE_NEW_JPG_CAM` to `false` in `src/appGlobals.h`; the firmware then uses the slower `fmt2jpg` of the camera driver as before (not tested again in this release).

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

## Hardware notes (information from DFRobot support, 24 Dec 2026)

Reply of DFRobot support to a question about the night vision of the DFR1154 (GC2145):

* Documented sensor sensitivity: **visible light and 940 nm infrared**.
* The onboard IR illumination is switched via **GPIO47**. Maximum power is 75 mW per LED, minimum radiant intensity 5 mW/sr, typical 7 mW/sr.
* **Not yet confirmed** by DFRobot (escalated, answer pending): emission wavelength and part number of the onboard IR LED, whether an IR filter sits in front of the sensor (position and pass band), the response to 850 nm sources, and whether the filter can be removed or replaced.
* DFRobot has not tested the effective range of the onboard IR illumination and cannot give an estimate, as it depends on environment, distance and target reflectivity.

Sources named by DFRobot: [product page](https://www.dfrobot.com/product-2899.html), [wiki](https://wiki.dfrobot.com/DFR1154/), [wiki docs](https://wiki.dfrobot.com/dfr1154/docs/21367).

## Changes compared to the original

### Camera and board
* Pin assignment of the DFR1154 (camera, SD card, microphone, amplifier) in `camera_pins.h`.
* The GC2145 sensor does not deliver JPEG. The image arrives as RGB565 and is converted to JPEG in software (larger stack for the capture task so the watchdog does not trigger). Hardware JPEG is therefore not available on this board (confirmed by DFRobot support).
* **Resolutions: QVGA, HVGA, VGA and SVGA** (SVGA is the maximum, XGA was removed). The resolution is fixed at camera start, so changing it requires a restart. Default is VGA. From VGA upwards two frame buffers are used.
* **FPS:** the FPS slider goes up to 15 (original: 30) and the default is **5**, also after a change of the resolution.
* **JPEG quality** (new slider, 10 to 95, default 55): quality of the software encoder. The night image uses 10 less. The original *Quality* slider has no effect with this sensor and is hidden.
* **New JPEG encoder** (`esp_new_jpeg`, see above) instead of `fmt2jpg`: much faster. One encoder is used for day and night; the quality is switched without reopening it, which keeps the internal heap from fragmenting. If the encoder cannot be opened, the firmware falls back to `fmt2jpg`.
* The IR LED is only switched on when night is detected.
* **Daylight probe at night** (`dayProbe`, default every 5 minutes, 0 = off; since 1.1.26): at night the IR LED is switched off briefly (about 7 s) so the real daylight can be measured, because the IR light makes the image look bright. If the brightness without IR is above the day threshold, the camera switches back to day. The night state has to be stable for 2 minutes before it changes, which avoids flipping back and forth at dusk. The log lines `Tageslicht-Probe` and `Helligkeit` show the measured values. Tested over a night (16.5 h, probe every 5 min): the camera stayed in night mode until the morning light was bright enough.
* **Pre-roll** (`preRoll`, seconds before the trigger, 0 = off, max 10; since 1.1.20): frames from before the motion are recorded as well. The audio before the trigger is filled with silence so picture and sound stay in sync. The ring buffer (24 KB) is in PSRAM.
* **Encoder memory** (`encMem`): *Internal RAM (default)* is the behaviour of the library. *Large buffers in PSRAM* puts the encoder buffers of 4 KB and more into PSRAM (`src/jpegMem.cpp`). Measured at SVGA: internal RAM about 190 ms per frame and about 31 KB internal heap free; PSRAM about 310 ms per frame and about 110 KB free. Applies when the encoder is reopened (change resolution or restart).
* **Web files from flash:** if `common.js` or `MJPEG2SD.htm` are missing on the SD card, they are served from the firmware (since 1.1.23).
* **Camera Tilt/Pan** sliders moved from Camera Control to the top of Picture Settings (1.1.27).
* **Black/white at night:** new setting `bwMode` (Off / Always / Night only, default Night only). When active, the frame is reduced to luma (as grey RGB565 data) and encoded as a neutral grey JPEG. This removes colour noise and false colours under IR light. It is deliberately a normal 3-component JPEG, because the decoder used by motion detection cannot read single-component (grayscale) JPEGs. Uses the existing night detection (Night Switch).
* **Night enhancement** (`nightEnh`): applies to the black/white image. *Auto levels* stretches the used brightness range and lifts mid tones, *Levels + denoise* additionally averages static image areas over several frames (motion adaptive, moving objects are not smeared). Black/white, Night enhancement and Night FPS limit are set in the Camera Control panel next to Resolution.
* **Night motion detection** (`nightMotion`, default Off): switch next to Night FPS limit. Off = no motion detection at night as in the original, On = motion is also detected at night.
* **Night FPS limit** (`nightFPS`, default 4, 0 = off): while night is detected the frame rate is limited to this value (only if it is lower than the configured FPS) and restored by day. Gives the capture task more time per frame and makes recordings smaller. AVI playback speed uses the actual recorded rate, as before.
* **Controls the camera driver rejects are hidden.** The GC2145 driver does not support brightness, contrast, saturation, sharpness, special effect, white balance, AEC/AGC and similar settings. At start the firmware notes which settings the driver rejects and the web page hides exactly these controls, so the error message "Value x for setting ... not supported for camera type GC2145" no longer appears when moving them.

### CPU load and memory
The JPEG encoding is done in software on core 1 (capture task), so core 1 is the bottleneck, especially with black/white (night view). Measured on this board (JPEG time per frame from the serial log, `CPU-Messung`, 10 s averages):

| Resolution | Day (colour) | Night (black/white) |
|---|---|---|
| VGA | about 120 ms with the new encoder (about 270 ms with `fmt2jpg`) | not measured with the new encoder |
| SVGA | about 200 ms (3 to 3.5 fps, core 1 at 90 to 97 %) | about 280 to 340 ms, of which about 90 to 150 ms is the grey conversion; with Night FPS limit 2 core 1 is at about 55 to 78 % |

Notes:
* The grey conversion at night is done serially before encoding and is now the largest single part at night. Core 0 stays mostly idle (about 10 to 20 %). Encoding on both cores was tried: only about 13 % faster, so it was removed again in 1.1.27.
* **Internal heap is scarce.** The encoder takes about **85 KB** of internal RAM when it is opened at SVGA. With Wi-Fi, web server, audio and SD card running, about **25 to 31 KB** of internal heap are free in idle (with *Encoder memory* set to PSRAM about **110 KB**, at the price of slower encoding). Short peaks: starting the audio takes about 9 KB, an open browser stream about 8 KB, starting a recording with audio about 9 KB. Recording, audio and FTP upload at the same time have brought the free heap down to a few KB. For more headroom use VGA.
* To save internal RAM the following moved to PSRAM: stack of the CPU statistics task, two audio buffers, the talk-back playback buffer, the websocket buffer and the web server chunk buffer (4 KB, since 1.1.18). How much each of these saves was not measured separately.
* The own IR LED of the board (setting *IR LED*, GPIO 47) lights only a short distance. Measured with the log line `IR LED adds x % light`: about 31 % at close range, about 1 % at larger distance. The sensor reacts to visible light and 940 nm; a 850 nm IR illuminator does not help noticeably.

### Version
* This adaptation has its own version number `FORK_VER` (in `src/appGlobals.h`), independent of the original `APP_VER`. It is shown in the footer of the web page as `DFR x.y.z (s60 10.10.4)` and in the boot log. Increase it with every release.
* **1.1.27**: dual-core encoding removed, *Encoder memory* only has the two modes (internal / large buffers in PSRAM), Tilt/Pan sliders moved, log line whether logging to SD is on. Ran 16.5 h overnight without a restart.
* **1.1.26**: daylight probe at night, night state must be stable for 2 minutes, measured values in the log. Ran 15 h without a restart.
* **1.1.25**: SD card is never formatted automatically.
* **1.1.19 to 1.1.24**: pre-roll, flash fallback for web files, encoder memory option, CPU load of core 1 calculated from the encoding time.
* **1.1.18**: web server chunk buffer in PSRAM (saves 4 KB internal heap).
* **1.1.17**: fixes a problem of 1.1.16 (repeated crashes, no live stream, no SD log). Probable cause: the config table was limited to 230 entries (`MAX_CONFIGS`), the new JPEG quality setting made it 231, so one entry was dropped. After the change the camera ran stable. The limit is now 260. Check this value whenever a setting is added.
* **1.1.16**: JPEG quality slider (see above).
* **1.1.6 to 1.1.15**: new JPEG encoder, faster grey conversion (lookup table), grey RGB565 night image, resolutions QVGA to SVGA, FPS maximum 15 and default 5, heap diagnostics and memory moved to PSRAM, heap measurement lines in the log.

### Audio
* Microphone (PDM): DC blocker and diagnostic output.
* The audio task runs on core 0 with a higher priority so the camera task on core 1 cannot starve it.
* **Talk-back (browser → speaker):** incoming audio packets go through a ring buffer (about 0.75 s) with a dedicated playback task. The result is smooth sound without dropouts, and the remainder is still played after the transmission has ended.

### Web files
* `MJPEG2SD.htm`, `common.js` (and `Auxil.htm`) are embedded in the firmware (`src/embeddedData.h`) and written to `/data` on the SD card at startup if they are missing or different. Downloading from GitHub and copying by hand are no longer needed.
* After changing files in the `data/` folder, regenerate the header: `python tools/genEmbedded.py`

### Network and stability
* The WiFi setup page on first start (camera access point, choose network and password) is shown as long as no router is configured.
* No restart loop any more when the web files cannot be downloaded.
* Corrected status after a WiFi connection attempt, so the access point no longer always starts.
* Safe mode (web server only) after several crashes in a row.
* **WiFi modem sleep is switched off** (`NO_WIFI_SLEEP` in `src/appGlobals.h`), as the original does since 10.10.5, so the board answers network requests without the delays of power saving.
* **SD monitor** (`sdMonitor.cpp`): every 30 s a test file is written, synced and read back. After 3 failures in a row, or a hanging access (about 2 min), the board restarts. After such a restart the card is never formatted and `/data` is not deleted. At most 3 restarts in a row, then only a warning.

### Diagnostics
* **CPU measurement in the log** (`cpuStats.cpp`): every 10 s a line `CPU-Messung` shows JPEG frames per second, mean and maximum JPEG time, the load of both cores (relative to the quietest 10 s since start), night state, free heap and PSRAM and the WiFi signal strength. It only reads counters and changes no behaviour. The line `RAM intern` also shows the largest free block, the minimum since start and the lowest value in the last interval. Further lines: `RAM extern` (PSRAM), `HEAP-Punkt ...` (internal heap at selected places such as audio start, recording start/end and FTP connection), and a task list with stack reserves after 30 s and 3 min. The encoder logs its internal heap use when it is opened.

### Web interface
* Modern dark web interface (CSS only, no functional change): top bar with tabs and action buttons, card style settings panels, phone layout (stream first, horizontal icon bar, full width panels), one line status bar at the bottom.
