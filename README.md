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
* **Night motion detection** (`nightMotion`, default Off): switch next to Night FPS limit. Off = no motion detection at night as in the original, On = motion is also detected at night.
* **Night FPS limit** (`nightFPS`, default 4, 0 = off): while night is detected the frame rate is limited to this value (only if it is lower than the configured FPS) and restored by day. Gives the capture task more time per frame and makes recordings smaller. AVI playback speed uses the actual recorded rate, as before.
* **Controls the camera driver rejects are hidden.** The GC2145 driver does not support brightness, contrast, saturation, sharpness, special effect, white balance, AEC/AGC and similar settings. At start the firmware notes which settings the driver rejects and the web page hides exactly these controls, so the error message "Value x for setting ... not supported for camera type GC2145" no longer appears when moving them.

### CPU load with black/white (night view)
The JPEG encoding is done in software, so the camera task on core 1 is the bottleneck. **With black/white (night view) core 1 is almost fully loaded (98 to 100 %).** Then the web server, stream and motion detection get little time, so the web page and the connection time shown by external tools can be slow. Measured on this board (JPEG time per frame, 10 s averages from the serial log, `CPU-Messung`):

| Resolution | Colour | Black/white (1.1.4) | Black/white (1.1.5) |
|---|---|---|---|
| VGA | about 270 ms (3.2 fps) | about 343 ms (2.6 fps, core 1 at 98 %) | not measured |
| SVGA | about 425 ms (2.2 fps, core 1 at 99 %) | about 545 to 565 ms (1.4 to 1.7 fps) | about 390 ms (2.3 fps, core 1 at 99 %) |
| XGA | not measured | about 970 ms (1.0 to 1.1 fps, core 1 at 100 %) | not measured |

Notes:
* The 1.1.5 values for SVGA were taken with black/white set to Always in daylight, not during a real night. Night images are noisier and may take a bit longer.
* **Recommendation:** use VGA, and set the Night FPS limit below what the CPU can deliver. VGA black/white with a limit of 2 fps leaves core 1 at about 73 %, so the web server stays responsive. XGA at night gives only about 1 fps.
* Under this full load the camera temperature in the status bar showed about 54 °C (about 36 °C in an earlier reading).
* Core 0 stays mostly idle (about 10 to 20 %). Using both cores for encoding is not part of this release.

### Version
* This adaptation has its own version number `FORK_VER` (in `src/appGlobals.h`), independent of the original `APP_VER`. It is shown in the footer of the web page as `DFR x.y.z (s60 10.10.4)` and in the boot log. Increase it with every release.
* **1.1.5**: faster black/white path: leaner grey conversion (lookup table for the denoise weight, histogram from every 4th pixel, 32 bit writes), night JPEG quality 45 instead of 55 (day stays 55). About 30 % less encoding time in black/white at SVGA. `CPU-Messung` also shows the share of the grey conversion.
* **1.1.4**: controls the camera driver rejects are hidden; WiFi modem sleep off; CPU measurement in the log.
* **1.1.3**: new setting **Night motion detection** (`nightMotion`, default Off): with Off the behaviour is as in the original (no motion detection at night). With On, motion is also detected at night; the overall brightness change between frames is subtracted at night, and detection pauses for 4 s after the IR LED switches.
* **1.1.2**: fixes `errno 23` (too many open files): the SD log file was opened again on every call without closing the old handle. It is now opened only once, and the SD card allows 10 open files instead of 5.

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
* **CPU measurement in the log** (`cpuStats.cpp`): every 10 s a line `CPU-Messung` shows JPEG frames per second, mean and maximum JPEG time, the load of both cores (relative to the quietest 10 s since start), night state, free heap and PSRAM and the WiFi signal strength. It only reads counters and changes no behaviour.

### Web interface
* Modern dark web interface (CSS only, no functional change): top bar with tabs and action buttons, card style settings panels, phone layout (stream first, horizontal icon bar, full width panels), one line status bar at the bottom.
