/*
  Capture ESP32 Cam JPEG images into a AVI file and store on SD
  matches file writes to the SD card sector size.
  AVI files stored on the SD card can also be selected and streamed to a browser.

  s60sc 2020 - 2026
*/

#include "appGlobals.h"

#ifndef AUXILIARY

// ---- GC2145: Sensor liefert kein JPEG, daher Umwandlung per Software ----
#include "img_converters.h"
#define GC_JPEG_QUALITY_NIGHT 45 // Nachtbild (rauschende IR-Aufnahme): etwas niedrigere Qualitaet, schnellere Kodierung
#define GC_JPEG_QUALITY 55   // 1-100, optimiert fuer GC2145 (schnellere SW-JPEG-Codierung ohne WDT-Stall)
#define DFR_IR_PIN 47

// ---- v1.1.7: Kamerabild optional mit der Bibliothek esp_new_jpeg kodieren (S3-optimiert) statt mit fmt2jpg ----
// USE_NEW_JPG_CAM in appGlobals.h; bei Fehler oder nicht passender Aufloesung faellt der Code auf fmt2jpg zurueck
#if USE_NEW_JPG_CAM
#include "esp_jpeg_enc.h"
#include "esp_heap_caps.h"
static bool newJpgEncode(const uint8_t* in, size_t inLen, int w, int h, pixformat_t fmt, int q, uint8_t** jpg, size_t* jpgLen) {
  static jpeg_enc_handle_t enc = NULL;
  static int lw = 0, lh = 0, lq = 0, lfmt = -1, lMem = -1; // lMem: Speichermodus beim letzten Open
  static int badW = 0, badH = 0, badFmt = -1; // Kombination, mit der der Encoder nicht arbeitet
  static uint8_t* alignedIn = NULL;
  static size_t alignedInSize = 0;
  static uint8_t* workOut = NULL;
  static size_t workOutSize = 0;
  static bool heapMeasure = false;      // v1.1.10: Heap-Verbrauch des Encoders messen
  static uint32_t heapMeasureBefore = 0;
  jpeg_pixel_format_t jf;
  if (fmt == PIXFORMAT_RGB565) jf = JPEG_PIXEL_FORMAT_RGB565_BE; // Hochbyte zuerst, wie bei fmt2jpg
  else if (fmt == PIXFORMAT_RGB888) jf = JPEG_PIXEL_FORMAT_RGB888;
  else return false;
  if (w == badW && h == badH && (int)fmt == badFmt) return false;
  if (enc != NULL && w == lw && h == lh && (int)fmt == lfmt && q != lq && jpgEncMem == lMem) {
    // v1.1.11: nur die Qualitaet aendert sich (Tag/Nacht): ohne Schliessen und Neuoeffnen umstellen, das vermeidet Zersplitterung des Heaps
    if (jpeg_enc_set_quality(enc, q) == JPEG_ERR_OK) {
      lq = q;
      LOG_INF("esp_new_jpeg: Qualitaet auf %d umgestellt", q);
    } else {
      jpeg_enc_close(enc);
      enc = NULL;
    }
  }
  if (enc == NULL || w != lw || h != lh || q != lq || (int)fmt != lfmt || jpgEncMem != lMem) {
    if (enc != NULL) { jpeg_enc_close(enc); enc = NULL; }
    jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
    cfg.width = w;
    cfg.height = h;
    cfg.src_type = jf;
    cfg.subsampling = JPEG_SUBSAMPLE_420;
    cfg.quality = q;
    cfg.rotate = JPEG_ROTATE_0D;
    cfg.task_enable = false;
    const uint32_t heapBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    // v1.1.27: Zwei-Kern-Kodierung entfernt (brachte nur ca. 13 % Tempo), Kodierung immer auf einem Kern
    jpegMemRecStart();
    lMem = jpgEncMem;
    jpeg_error_t r = jpeg_enc_open(&cfg, &enc);
    jpegMemReport("Open");
    const uint32_t heapAfterOpen = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heapMeasure = true; // nach dem ersten kodierten Bild wird noch einmal gemessen
    heapMeasureBefore = heapBefore;
    LOG_INF("esp_new_jpeg: interner Heap vor Open %u, nach Open %u (Verbrauch %d Bytes)", (unsigned)heapBefore, (unsigned)heapAfterOpen, (int)heapBefore - (int)heapAfterOpen);
    if (r != JPEG_ERR_OK) {
      enc = NULL;
      badW = w; badH = h; badFmt = (int)fmt;
      LOG_WRN("esp_new_jpeg: Encoder fuer %dx%d nicht nutzbar (Fehler %d), verwende fmt2jpg", w, h, (int)r);
      return false;
    }
    lw = w; lh = h; lq = q; lfmt = (int)fmt;
    LOG_INF("esp_new_jpeg: Encoder geoeffnet %dx%d, Qualitaet %d, %s", w, h, q, fmt == PIXFORMAT_RGB565 ? "RGB565" : "RGB888");
  }
  const uint8_t* src = in;
  if (((uintptr_t)in & 15) != 0) { // Encoder verlangt 16 Byte ausgerichteten Eingang
    if (alignedIn == NULL || alignedInSize < inLen) {
      heap_caps_free(alignedIn);
      alignedIn = (uint8_t*)heap_caps_aligned_alloc(16, inLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      alignedInSize = alignedIn ? inLen : 0;
      LOG_INF("esp_new_jpeg: Eingangspuffer nicht ausgerichtet, Kopie noetig (kostet Zeit)");
    }
    if (alignedIn == NULL) return false;
    memcpy(alignedIn, in, inLen);
    src = alignedIn;
  }
  size_t need = (size_t)w * h; // Platz fuer das JPEG, ein Byte pro Pixel reicht deutlich
  if (workOut == NULL || workOutSize < need) {
    heap_caps_free(workOut);
    workOut = (uint8_t*)heap_caps_aligned_alloc(16, need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    workOutSize = workOut ? need : 0;
  }
  if (workOut == NULL) return false;
  int outLen = 0;
  const int64_t encT0 = esp_timer_get_time();
  jpeg_error_t r = jpeg_enc_process(enc, src, (int)inLen, workOut, (int)workOutSize, &outLen);
  static int64_t encSum = 0;
  static int encCnt = 0;
  encSum += esp_timer_get_time() - encT0;
  if (++encCnt >= 100) { // Messwert zum Vergleichen von 1 und 2 Kernen
    LOG_INF("esp_new_jpeg: mittlere Kodierzeit %d ms", (int)(encSum / encCnt / 1000));
    encSum = 0; encCnt = 0;
  }
  if (heapMeasure && r == JPEG_ERR_OK) {
    heapMeasure = false;
    jpegMemReport("1. Bild");
    const uint32_t heapNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    LOG_INF("esp_new_jpeg: nach dem 1. Bild interner Heap %u (Gesamtverbrauch seit vor Open %d Bytes), groesster Block %u",
      (unsigned)heapNow, (int)heapMeasureBefore - (int)heapNow, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  if (r != JPEG_ERR_OK || outLen <= 0) {
    badW = w; badH = h; badFmt = (int)fmt;
    LOG_WRN("esp_new_jpeg: Kodierung fehlgeschlagen (Fehler %d), verwende fmt2jpg", (int)r);
    return false;
  }
  uint8_t* res = (uint8_t*)ps_malloc(outLen); // passend grosser Puffer, wird spaeter mit free() freigegeben
  if (res == NULL) return false;
  memcpy(res, workOut, outLen);
  *jpg = res;
  *jpgLen = outLen;
  return true;
}
#endif

static bool camEncode(const uint8_t* in, size_t inLen, int w, int h, pixformat_t fmt, int q, uint8_t** jpg, size_t* jpgLen) {
#if USE_NEW_JPG_CAM
  if (newJpgEncode(in, inLen, w, h, fmt, q, jpg, jpgLen)) return true;
#endif
  return fmt2jpg((uint8_t*)in, inLen, w, h, fmt, q, jpg, jpgLen);
}

framesize_t camInitFS = FRAMESIZE_VGA; // GC2145 (RGB565): Aufloesung wird beim Kamerastart fest gewaehlt (QVGA bis SVGA)
uint8_t irMode = 2;      // IR-LED: 0 = aus, 1 = dauerhaft an, 2 = nur bei Nachterkennung (Night Switch)
static bool irReady = false;
bool irLedOn = false;
uint8_t irLightDelta = 0;
uint8_t lightBeforeIR = 0;
uint32_t irOnMillis = 0;
bool irDeltaPending = false;
uint8_t bwMode = 2;      // Black/white: 0 = off (colour), 1 = always, 2 = only at night (night detection)

uint8_t nightEnh = 1;    // Night enhancement for black/white images: 0 = off, 1 = auto levels, 2 = auto levels + denoise

// state for night enhancement, only used under bwLock in camGet()
static uint8_t* prevGrey = NULL;   // temporally filtered luma of previous frame
static size_t prevGreySize = 0;
static bool prevGreyValid = false;
static uint8_t greyLut[256];       // brightness curve derived from the previous frame
static bool greyLutValid = false;
static float lutLo = 0, lutHi = 255;
static uint32_t greyHist[256];

static void updateGreyLut() {
  // auto levels: stretch the used brightness range (0.5% .. 99.5% of pixels) and lift mid tones (gamma 0.8)
  uint32_t total = 0;
  for (int i = 0; i < 256; i++) total += greyHist[i];
  if (total == 0) return;
  uint32_t lowCnt = total / 200, highCnt = total - total / 200, cum = 0;
  int lo = 0, hi = 255;
  bool gotLo = false;
  for (int i = 0; i < 256; i++) {
    cum += greyHist[i];
    if (!gotLo && cum >= lowCnt) { lo = i; gotLo = true; }
    if (cum >= highCnt) { hi = i; break; }
  }
  if (hi - lo < 64) hi = lo + 64; // do not amplify a nearly flat (noisy) image too much
  // smooth over frames to avoid flicker
  if (!greyLutValid) { lutLo = lo; lutHi = hi; }
  else { lutLo += 0.1f * (lo - lutLo); lutHi += 0.1f * (hi - lutHi); }
  float range = lutHi - lutLo;
  if (range < 1.0f) range = 1.0f;
  for (int i = 0; i < 256; i++) {
    float v = (i - lutLo) / range;
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    greyLut[i] = (uint8_t)(255.0f * powf(v, 0.8f) + 0.5f);
  }
  greyLutValid = true;
}

// Convert an RGB565 frame to a neutral grey RGB565 frame (R = G = B = luma), same byte order handling as fmt2jpg
// (high byte first). A grey RGB frame is encoded as a normal 3 component JPEG with flat chroma, because the
// JPEG decoder used by motion detection cannot read single component (grayscale) JPEGs.
// enh: 0 = plain luma, 1 = auto levels, 2 = auto levels + motion adaptive temporal denoise
// Gewicht des zeitlichen Entrauschens (x256) je Helligkeitsunterschied 0..255:
// statische Bereiche 0.25 .. bewegte Bereiche 1.0 (als Tabelle statt Rechnung pro Pixel)
static uint16_t denoiseAlpha[256];
static bool denoiseAlphaInit = false;

// v1.1.6: Luma ueber drei kleine Tabellen im internen RAM (Ergebnis identisch zu 77R+150G+29B >> 8), je Modus
// eine eigene Schleife ohne Verzweigungen pro Pixel, Quelle und Vorbild werden wortweise (32 Bit) gelesen/geschrieben,
// weil der PSRAM-Zugriff der Engpass ist (Ergebnis bitgleich zu 1.1.5)
static uint16_t lumaTabR[32], lumaTabG[64], lumaTabB[32];
static bool lumaTabInit = false;

static inline __attribute__((always_inline)) uint32_t lumaOfWord(uint32_t w, int sh) {
  uint32_t hi = (w >> sh) & 0xFF, lo = (w >> (sh + 8)) & 0xFF; // Hochbyte zuerst wie bei fmt2jpg
  return ((uint32_t)lumaTabR[hi >> 3] + lumaTabG[((hi & 7) << 3) | (lo >> 5)] + lumaTabB[lo & 0x1F]) >> 8;
}

// Grauwert (0..255) als RGB565 mit R = G = B, Bytefolge Hochbyte zuerst (im Speicher: hi, lo), als 16-Bit-Wert little endian
static uint16_t grey565[256];
static bool grey565Init = false;

template <bool DN, bool TP, bool LUT, bool HI>
static void greyLoop(const uint8_t* src, uint32_t* d32, uint8_t* pg, size_t n4, const uint8_t* lut) {
  const uint32_t* s32 = (const uint32_t*)src;
  uint32_t* p32 = (uint32_t*)pg;
  for (size_t k = 0; k < n4; k++) {
    uint32_t w0 = s32[2 * k], w1 = s32[2 * k + 1];
    uint32_t y[4] = { lumaOfWord(w0, 0), lumaOfWord(w0, 16), lumaOfWord(w1, 0), lumaOfWord(w1, 16) };
    if (DN) {
      uint32_t pv4 = TP ? p32[k] : 0, out4 = 0;
      for (int j = 0; j < 4; j++) {
        int yy = (int)y[j];
        if (TP) {
          int pv = (pv4 >> (8 * j)) & 0xFF;
          int d = yy > pv ? yy - pv : pv - yy;
          yy = pv + (((yy - pv) * (int)denoiseAlpha[d]) >> 8);
        }
        y[j] = (uint32_t)yy;
        out4 |= (uint32_t)yy << (8 * j);
      }
      p32[k] = out4;
    }
    if (HI) greyHist[y[0]]++; // Stichprobe: jedes 4. Pixel genuegt fuer die Auto-Levels
    uint32_t t0, t1, t2, t3;
    if (LUT) { t0 = grey565[lut[y[0]]]; t1 = grey565[lut[y[1]]]; t2 = grey565[lut[y[2]]]; t3 = grey565[lut[y[3]]]; }
    else { t0 = grey565[y[0]]; t1 = grey565[y[1]]; t2 = grey565[y[2]]; t3 = grey565[y[3]]; }
    *d32++ = t0 | (t1 << 16);
    *d32++ = t2 | (t3 << 16);
  }
}

// Ausgabe ist ein RGB565-Bild (2 Byte je Pixel) mit Grauwerten, so kann derselbe Encoder wie am Tag benutzt werden
static void rgb565ToGrey565(const uint8_t* src, uint8_t* dst, size_t pixels, uint8_t enh) {
  if (!denoiseAlphaInit) {
    for (int d = 0; d < 256; d++) denoiseAlpha[d] = d < 16 ? 64 : (d >= 40 ? 256 : 64 + (d - 16) * 8);
    denoiseAlphaInit = true;
  }
  if (!lumaTabInit) {
    for (int i = 0; i < 32; i++) { lumaTabR[i] = 77 * (i << 3); lumaTabB[i] = 29 * (i << 3); }
    for (int i = 0; i < 64; i++) lumaTabG[i] = 150 * (i << 2);
    lumaTabInit = true;
  }
  if (!grey565Init) {
    for (int y = 0; y < 256; y++) {
      uint8_t hi = (uint8_t)((y & 0xF8) | (y >> 5));                    // R5 | oberste 3 Bit von G6
      uint8_t lo = (uint8_t)((((y >> 2) & 7) << 5) | (y >> 3));          // untere 3 Bit von G6 | B5
      grey565[y] = (uint16_t)(hi | (lo << 8));                           // im Speicher: hi, lo
    }
    grey565Init = true;
  }
  const bool denoise = (enh >= 2) && prevGrey != NULL;
  const bool tempo = denoise && prevGreyValid; // Vergleich mit dem Vorbild moeglich
  const bool useLut = (enh >= 1) && greyLutValid;
  const bool hist = enh >= 1;
  if (hist) memset(greyHist, 0, sizeof(greyHist));
  size_t n4 = pixels / 4;
  uint32_t* d32 = (uint32_t*)dst;
  if (!denoise) {
    if (hist) { if (useLut) greyLoop<false, false, true, true>(src, d32, prevGrey, n4, greyLut); else greyLoop<false, false, false, true>(src, d32, prevGrey, n4, greyLut); }
    else greyLoop<false, false, false, false>(src, d32, prevGrey, n4, greyLut);
  } else if (!tempo) {
    if (useLut) greyLoop<true, false, true, true>(src, d32, prevGrey, n4, greyLut); else greyLoop<true, false, false, true>(src, d32, prevGrey, n4, greyLut);
  } else {
    if (useLut) greyLoop<true, true, true, true>(src, d32, prevGrey, n4, greyLut); else greyLoop<true, true, false, true>(src, d32, prevGrey, n4, greyLut);
  }
  // Rest (bei den ueblichen Aufloesungen leer)
  size_t i = n4 * 4;
  uint16_t* d16 = (uint16_t*)(dst + i * 2);
  for (; i < pixels; i++) {
    const uint8_t* p = src + (i << 1);
    int y = (int)lumaOfWord((uint32_t)p[0] | ((uint32_t)p[1] << 8), 0);
    if (denoise) {
      if (tempo) { int pv = prevGrey[i]; int d = y > pv ? y - pv : pv - y; y = pv + (((y - pv) * (int)denoiseAlpha[d]) >> 8); }
      prevGrey[i] = (uint8_t)y;
    }
    if (hist) greyHist[y]++;
    uint8_t o = useLut ? greyLut[y] : (uint8_t)y;
    *d16++ = grey565[o];
  }
  if (denoise) prevGreyValid = true;
  if (hist) updateGreyLut();
}

// IR-LED entsprechend irMode und Nachterkennung schalten
void irApply() {
  if (!irReady) return;
  static int lastState = -1;
  int on = (irMode == 1 || (irMode == 2 && nightTime && !irProbeOff)) ? 1 : 0; // irProbeOff: Tageslicht-Probe
  if (on != lastState) {
    digitalWrite(DFR_IR_PIN, on);
    lastState = on;
    irLedOn = on;
    if (on) { // Helligkeit vor dem Einschalten merken, Zuwachs wird spaeter in isNight() gemessen
      lightBeforeIR = lightLevel;
      irOnMillis = millis();
      irDeltaPending = true;
    } else irDeltaPending = false;
    LOG_INF("IR LED %s", on ? "on" : "off");
  }
}

static camera_fb_t* camGet() {
  camera_fb_t* raw = esp_camera_fb_get();
  if (raw == NULL || raw->format == PIXFORMAT_JPEG) return raw;
  int64_t convStart = esp_timer_get_time(); // CPU-Messung
  camera_fb_t* out = (camera_fb_t*)calloc(1, sizeof(camera_fb_t));
  uint8_t* jpg = NULL;
  size_t len = 0;
  bool ok = false;
  if (out != NULL) {
    static SemaphoreHandle_t bwLock = xSemaphoreCreateMutex();
    static uint8_t* bwBuf = NULL;   // grey RGB565 work frame, reused
    static size_t bwBufSize = 0;
    bool useBw = raw->format == PIXFORMAT_RGB565 && (bwMode == 1 || (bwMode == 2 && nightTime));
    if (useBw) {
      // black/white: neutral grey frame, so no colour noise or false colours under IR light
      xSemaphoreTake(bwLock, portMAX_DELAY);
      size_t pixels = (size_t)raw->width * raw->height;
      if (bwBuf == NULL || bwBufSize != pixels * 2) {
        free(bwBuf);
        bwBufSize = pixels * 2; // RGB565-Graubild
        #if USE_NEW_JPG_CAM
        bwBuf = (uint8_t*)heap_caps_aligned_alloc(16, bwBufSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); // 16 Byte ausgerichtet fuer esp_new_jpeg
#else
        bwBuf = (uint8_t*)ps_malloc(bwBufSize);
#endif
      }
      if (bwBuf != NULL) {
        uint8_t enh = nightEnh;
        if (enh >= 2 && (prevGrey == NULL || prevGreySize != pixels)) {
          // (re)allocate temporal filter buffer, e.g. after resolution change
          free(prevGrey);
          prevGreySize = pixels;
          prevGrey = (uint8_t*)ps_malloc(pixels);
          prevGreyValid = false;
        }
        if (enh < 2) prevGreyValid = false; // restart temporal filter when switched on again
        int64_t convT = esp_timer_get_time(); // CPU-Messung: Umrechnung getrennt von der Kodierung
        rgb565ToGrey565(raw->buf, bwBuf, pixels, enh);
        cpuConvSample(esp_timer_get_time() - convT);
        ok = camEncode(bwBuf, bwBufSize, raw->width, raw->height, PIXFORMAT_RGB565, (jpgQualDay > 20 ? jpgQualDay - 10 : 10), &jpg, &len);
      } else useBw = false; // no memory: encode in colour
      xSemaphoreGive(bwLock);
    }
    if (!useBw) ok = camEncode(raw->buf, raw->len, raw->width, raw->height, raw->format, jpgQualDay, &jpg, &len);
  }
  if (ok) {
    *out = *raw;
    out->buf = jpg;
    out->len = len;
    out->format = PIXFORMAT_JPEG;
  }
  esp_camera_fb_return(raw);
  cpuJpegSample(esp_timer_get_time() - convStart);
  taskYIELD(); // CPU kurz freigeben nach SW-JPEG-Konvertierung (verhindert Task-Watchdog auf Core 1)
  if (!ok) {
    free(jpg);
    free(out);
    return NULL;
  }
  return out;
}

static void camReturn(camera_fb_t* fb) {
  if (fb == NULL) return;
  sensor_t* s = esp_camera_sensor_get();
  if (s != NULL && s->id.PID == GC2145_PID) {  // eigene Kopie freigeben
    free(fb->buf);
    free(fb);
  } else esp_camera_fb_return(fb);
}

#include <charconv> // Required for std::from_chars (better atoi)
#if INCLUDE_AF
#if __has_include("../libraries/OV5640_Auto_Focus_for_ESP32_Camera/src/ESP32_OV5640_AF.h")
#include <ESP32_OV5640_AF.h>
OV5640 ov5640AF = OV5640();
#else
#error "Need to install OV5640_Auto_Focus_for_ESP32_Camera library"
#endif
#endif // INCLUDE_AF

// user parameters set from web
bool useMotion = true; // whether to use camera for motion detection (with motionDetect.cpp)
bool forceRecord = false; // Recording enabled by rec button or dashcam

// motion detection parameters
int moveStartChecks = 5; // checks per second for start motion
int moveStopSecs = 2; // secs between each check for stop, also determines post motion time
int maxFrames = 20000; // maximum number of frames in video before auto close

// record timelapse avi independently of motion capture, file name has same format as avi except ends with T
int tlSecsBetweenFrames; // too short interval will interfere with other activities
int tlDurationMins; // a new file starts when previous ends
int tlPlaybackFPS;  // rate to playback the timelapse, min 1

// status & control fields
uint8_t FPS = 0;
static uint16_t FPSinterval; // cycle time per frame
bool nightTime = false;
uint8_t fsizePtr; // index to frameData[]
uint8_t minSeconds = 5; // default min video length (includes POST_MOTION_TIME)
bool doRecording = true; // whether to capture to SD or not
uint8_t xclkMhz = 20; // camera clock rate MHz
bool doKeepFrame = false;
static bool haveSrt = false;
char camModel[11];
int preRollSecs = 0; // Vorlauf in Sekunden, 0 = aus (Standard)
int jpgQualDay = GC_JPEG_QUALITY; // per Regler "JPEG quality" aenderbar
char camUnsup[200] = ""; // Einstellungen, die der Kameratreiber ablehnt (Komma-getrennt, fuer die Oberflaeche)
static int siodGpio = SIOD_GPIO_NUM;
static int siocGpio = SIOC_GPIO_NUM;
size_t maxFrameBuffSize;
static int frameLimit;
char saveFailure[SF_LEN] = {0};

// header and reporting info
static uint32_t vidSize; // total video size
static uint16_t frameCnt;
static uint32_t startTime; // total overall time
static uint32_t dTimeTot; // total frame decode/monitor time
static uint32_t fTimeTot; // total frame buffering time
static uint32_t wTimeTot; // total SD write time
static uint32_t oTime; // file opening time
static uint32_t cTime; // file closing time
static uint32_t sTime; // file streaming time

// SD card storage
uint8_t iSDbuffer[(RAMSIZE + CHUNK_HDR) * 2];
static size_t highPoint;
static File aviFile;
static char aviFileName[FILE_NAME_LEN];

// SD playback
static File playbackFile;
static char partName[FILE_NAME_LEN];
static size_t readLen;
static uint8_t recFPS;
static uint16_t recFPSinterval;
static uint32_t recDuration;
bool doPlayback = false; // controls playback

// task control
TaskHandle_t captureHandle = NULL;
TaskHandle_t playbackHandle = NULL;
static SemaphoreHandle_t readSemaphore;
SemaphoreHandle_t frameSemaphore[MAX_STREAMS] = {NULL};
SemaphoreHandle_t motionSemaphore = NULL;
SemaphoreHandle_t aviMutex = NULL;
static SemaphoreHandle_t frameReadySemaphore = NULL; // Event-driven wait for kept frame
static std::atomic<bool> isPlaying = false; // controls playback on app
std::atomic<bool> isCapturing = false;
std::atomic<bool> stopPlayback = false; // controls if playback allowed
bool timeLapseOn = false;
int dashCamOn = 0; // whether to use / duration of dashcam style continuous recording

framesize_t maxFS = FRAMESIZE_SVGA; // default

struct CapturedFrameRef {
  camera_fb_t* frame = nullptr;
  uint8_t references = 0;
};

DRAM_ATTR static StreamFrame streamFrame[MAX_STREAMS] = {};
DRAM_ATTR static CapturedFrameRef capturedFrameRefs[CAMERA_FB_COUNT];
DRAM_ATTR static bool streamFrameActive[MAX_STREAMS] = {};
DRAM_ATTR static portMUX_TYPE capturedFrameMux = portMUX_INITIALIZER_UNLOCKED;

static CapturedFrameRef* findCapturedFrameRef(camera_fb_t* frame) {
  for (auto& frameRef : capturedFrameRefs) {
    if (frameRef.frame == frame) return &frameRef;
  }
  return nullptr;
}

static camera_fb_t* releaseCapturedFrameRefLocked(camera_fb_t* frame) {
  CapturedFrameRef* frameRef = findCapturedFrameRef(frame);
  if (frameRef == nullptr || frameRef->references == 0) return nullptr;
  if (--frameRef->references == 0) {
    frameRef->frame = nullptr;
    return frame;
  }
  return nullptr;
}

bool retainCapturedFrame(camera_fb_t* frame) {
  if (frame == nullptr) return false;

  bool retained = false;
  portENTER_CRITICAL(&capturedFrameMux);
  for (auto& frameRef : capturedFrameRefs) {
    if (frameRef.frame == nullptr) {
      frameRef.frame = frame;
      frameRef.references = 1;
      retained = true;
      break;
    }
  }
  portEXIT_CRITICAL(&capturedFrameMux);
  return retained;
}

void publishStreamFrame(uint8_t taskNum, camera_fb_t* frame) {
  if (taskNum >= vidStreams || taskNum >= MAX_STREAMS || frameSemaphore[taskNum] == nullptr) return;

  bool published = false;
  portENTER_CRITICAL(&capturedFrameMux);
  if (streamFrameActive[taskNum] && streamFrame[taskNum].owner == nullptr) {
    CapturedFrameRef* frameRef = findCapturedFrameRef(frame);
    if (frameRef != nullptr && frameRef->references > 0) {
      ++frameRef->references;
      streamFrame[taskNum] = {frame, frame->buf, frame->len};
      published = true;
    }
  }
  portEXIT_CRITICAL(&capturedFrameMux);

  if (published) xSemaphoreGive(frameSemaphore[taskNum]);
}

StreamFrame getStreamFrame(uint8_t taskNum) {
  if (taskNum >= MAX_STREAMS) return {};

  StreamFrame frame = {};
  // Keep the slot occupied until release so a slow consumer cannot queue more frames.
  portENTER_CRITICAL(&capturedFrameMux);
  frame = streamFrame[taskNum];
  portEXIT_CRITICAL(&capturedFrameMux);
  return frame;
}

void releaseStreamFrame(uint8_t taskNum, StreamFrame frame) {
  if (taskNum >= MAX_STREAMS || frame.owner == nullptr) return;

  camera_fb_t* frameToReturn = nullptr;
  portENTER_CRITICAL(&capturedFrameMux);
  if (streamFrame[taskNum].owner == frame.owner) {
    streamFrame[taskNum] = {};
    frameToReturn = releaseCapturedFrameRefLocked(frame.owner);
  }
  portEXIT_CRITICAL(&capturedFrameMux);

  if (frameToReturn != nullptr) camReturn(frameToReturn);
}

void setStreamFrameActive(uint8_t taskNum, bool active) {
  if (taskNum >= MAX_STREAMS) return;

  camera_fb_t* frameToReturn = nullptr;
  portENTER_CRITICAL(&capturedFrameMux);
  streamFrameActive[taskNum] = active;
  if (streamFrame[taskNum].owner != nullptr) {
    camera_fb_t* frame = streamFrame[taskNum].owner;
    streamFrame[taskNum] = {};
    frameToReturn = releaseCapturedFrameRefLocked(frame);
  }
  portEXIT_CRITICAL(&capturedFrameMux);

  if (frameToReturn != nullptr) camReturn(frameToReturn);
}

void releaseCapturedFrame(camera_fb_t* frame) {
  if (frame == nullptr) return;

  camera_fb_t* frameToReturn = nullptr;
  portENTER_CRITICAL(&capturedFrameMux);
  frameToReturn = releaseCapturedFrameRefLocked(frame);
  portEXIT_CRITICAL(&capturedFrameMux);

  if (frameToReturn != nullptr) camReturn(frameToReturn);
}

/**************** capture AVI  ************************/

/************************ Vorlauf (v1.1.20) ************************/
// Letzte Bilder werden als JPEG-Kopie im PSRAM gehalten (Ringpuffer, nach Alter begrenzt).
// Beim Start einer Aufnahme werden sie vor dem Ausloeserbild in die AVI geschrieben.
#define PREROLL_MAX_FRAMES 160
#define PREROLL_MAX_BYTES (2 * 1024 * 1024)
struct PreFrame { uint8_t* buf; uint32_t len; uint32_t ts; };
static PreFrame* preRing = NULL;
static uint16_t preHead = 0, preCount = 0;
static size_t preBytes = 0;
static uint32_t aviPreMs = 0; // Dauer des Vorlaufs der laufenden Aufnahme

static void prePop() {
  PreFrame& p = preRing[preHead];
  free(p.buf);
  p.buf = NULL;
  preBytes -= p.len;
  preHead = (preHead + 1) % PREROLL_MAX_FRAMES;
  preCount--;
}

static void preClear() {
  while (preCount) prePop();
  preHead = 0;
  preBytes = 0;
}

static void prePush(camera_fb_t* fb) {
  if (preRollSecs <= 0 || !psramFound() || fb == NULL || fb->len == 0) {
    if (preCount) preClear();
    return;
  }
  if (preRing == NULL) {
    preRing = (PreFrame*)ps_calloc(PREROLL_MAX_FRAMES, sizeof(PreFrame));
    if (preRing == NULL) return;
  }
  const uint32_t now = millis();
  // zu alte Bilder verwerfen, ausserdem Obergrenzen fuer Anzahl und Speicher einhalten
  while (preCount && (now - preRing[preHead].ts > (uint32_t)preRollSecs * 1000UL
                      || preCount >= PREROLL_MAX_FRAMES || preBytes + fb->len > PREROLL_MAX_BYTES)) prePop();
  uint8_t* copy = (uint8_t*)ps_malloc(fb->len);
  if (copy == NULL) return;
  memcpy(copy, fb->buf, fb->len);
  PreFrame& p = preRing[(preHead + preCount) % PREROLL_MAX_FRAMES];
  p.buf = copy;
  p.len = fb->len;
  p.ts = now;
  preCount++;
  preBytes += fb->len;
}

static uint32_t preSpanMs() {
  // Alter des aeltesten Bildes
  return preCount ? millis() - preRing[preHead].ts : 0;
}

static void openAvi() {
  heapPoint("openAvi Anfang");
  // derive filename from date & time, store in date folder
  // time to open a new file on SD increases with the number of files already present
  oTime = millis();
  LOG_CMD("#SR"); // notify browser of recording start
  dateFormat(partName, sizeof(partName), true);
  STORAGE.mkdir(partName); // make date folder if not present
  dateFormat(partName, sizeof(partName), false);
  // open avi file with temporary name
  aviFile = STORAGE.open(AVITEMP, FILE_WRITE);
  oTime = millis() - oTime;
  LOG_VRB("File opening time: %lums", oTime);
#if INCLUDE_AUDIO
  startAudioRecord(aviPreMs);
#endif
  heapPoint("openAvi nach Audio-Start");
#if INCLUDE_TELEM
  haveSrt = startTelemetry();
#endif
  // initialisation of counters
  startTime = millis() - aviPreMs; // Vorlauf zaehlt zur Videodauer, sonst stimmt die FPS im AVI-Kopf nicht
  frameCnt = fTimeTot = wTimeTot = dTimeTot = vidSize = 0;
  highPoint = AVI_HEADER_LEN; // allot space for AVI header
  prepAviIndex();
}

static inline bool doMonitor(bool capturing) {
  // monitor incoming frames for motion
  static uint16_t motionCnt = 0;
  // ratio for monitoring stop during capture / movement prior to capture
  uint16_t checkRate = (capturing) ? FPS * moveStopSecs : FPS / moveStartChecks;
  if (!checkRate) checkRate = 1;
  if (++motionCnt / checkRate) motionCnt = 0; // time to check for motion
  return !(bool)motionCnt;
}

static void timeLapse(camera_fb_t* fb, bool tlStop = false) {
  // record a time lapse avi
  // Note that if FPS changed during time lapse recording,
  //  the time lapse counters wont be modified
  static int frameCntTL, requiredFrames, intervalCnt = 0;
  static int intervalMark = tlSecsBetweenFrames * FPS;
  static File tlFile;
  static char TLname[FILE_NAME_LEN];
  if (tlStop) {
    // force save of file on controlled shutdown
    intervalCnt = 0;
    requiredFrames = frameCntTL - 1;
  }
  if (timeLapseOn) {
    if (timeSynchronized) {
      if (!frameCntTL) {
        // initialise time lapse avi
        requiredFrames = tlDurationMins * 60 / tlSecsBetweenFrames;
        if (requiredFrames > maxFrames) {
          LOG_WRN("Frames required for timelapse %u reduced to max frame limit %u", requiredFrames, maxFrames);
          requiredFrames = maxFrames;
        }
        dateFormat(partName, sizeof(partName), true);
        STORAGE.mkdir(partName); // make date folder if not present
        dateFormat(partName, sizeof(partName), false);
        int tlen = snprintf(TLname, FILE_NAME_LEN - 1, "%s_%s_%u_%u_T.%s",
                            partName, frameData[fsizePtr].frameSizeStr, tlPlaybackFPS, tlDurationMins, AVI_EXT);
        if (tlen > FILE_NAME_LEN - 1) LOG_WRN("file name truncated");
        if (STORAGE.exists(TLTEMP)) STORAGE.remove(TLTEMP);
        tlFile = STORAGE.open(TLTEMP, FILE_WRITE);
        tlFile.write(aviHeader, AVI_HEADER_LEN); // space for header
        prepAviIndex(true);
        LOG_INF("Started time lapse file %s, duration %u mins, for %u frames",  TLname, tlDurationMins, requiredFrames);
        frameCntTL++; // to stop re-entering
      }
      // switch on light before capture frame if nightTime
#if INCLUDE_PERIPH
      if (nightTime && intervalCnt == intervalMark - (FPS / 2)) setLamp(lampLevel);
#endif
      if (intervalCnt > intervalMark) {
        // save this frame to time lapse avi
#if INCLUDE_PERIPH
        if (!lampNight) setLamp(0);
#endif
        uint8_t hdrBuff[CHUNK_HDR];
        memcpy(hdrBuff, dcBuf, 4);
        // align end of jpeg on 4 byte boundary for AVI
        uint16_t filler = (4 - (fb->len & 0x00000003)) & 0x00000003;
        uint32_t jpegSize = fb->len + filler;
        memcpy(hdrBuff + 4, &jpegSize, 4);
        tlFile.write(hdrBuff, CHUNK_HDR); // jpeg frame details
        tlFile.write(fb->buf, jpegSize);
        buildAviIdx(jpegSize, true, true); // save avi index for frame
        frameCntTL++;
        intervalCnt = 0;
        intervalMark = tlSecsBetweenFrames * FPS;  // recalc in case FPS changed
      }
      intervalCnt++;
      if (frameCntTL > requiredFrames) {
        // finish timelapse recording
        xSemaphoreTake(aviMutex, portMAX_DELAY);
        buildAviHdr(tlPlaybackFPS, fsizePtr, --frameCntTL, true);
        xSemaphoreGive(aviMutex);
        // add index
        finalizeAviIndex(frameCntTL, true);
        size_t idxLen = 0;
        do {
          idxLen = writeAviIndex(iSDbuffer, RAMSIZE, true);
          tlFile.write(iSDbuffer, idxLen);
        } while (idxLen > 0);
        // add header
        tlFile.seek(0, SeekSet); // start of file
        tlFile.write(aviHeader, AVI_HEADER_LEN);
        tlFile.close();
        STORAGE.rename(TLTEMP, TLname);
        frameCntTL = intervalCnt = 0;
        LOG_INF("Finished time lapse: %s", TLname);
#if INCLUDE_FTP_HFS
        if (autoUpload) fsStartTransfer(TLname); // Transfer it to remote ftp server if requested
#endif
      }
    }
  } else frameCntTL = intervalCnt = 0;
}

void keepFrame(camera_fb_t* fb) {
  // keep required frame for external server alert
  if (fb->len < maxAlertBuffSize && alertBuffer != NULL) {
    memcpy(alertBuffer, fb->buf, fb->len);
    alertBufferSize = fb->len;
  }
}

static void saveFrame(camera_fb_t* fb) {
  // save frame on SD card
  uint32_t fTime = millis();
  // align end of jpeg on 4 byte boundary for AVI
  uint16_t filler = (4 - (fb->len & 0x00000003)) & 0x00000003;
  size_t jpegSize = fb->len + filler;
  // add avi frame header
  memcpy(iSDbuffer + highPoint, dcBuf, 4);
  memcpy(iSDbuffer + highPoint + 4, &jpegSize, 4);
  highPoint += CHUNK_HDR;
  if (highPoint >= RAMSIZE) {
    // marker overflows buffer
    highPoint -= RAMSIZE;
    aviFile.write(iSDbuffer, RAMSIZE);
    // push overflow to buffer start
    memcpy(iSDbuffer, iSDbuffer + RAMSIZE, highPoint);
  }
  // add frame content
  size_t jpegRemain = jpegSize;
  uint32_t wTime = millis();
  while (jpegRemain >= RAMSIZE - highPoint) {
    // write to SD when RAMSIZE is filled in buffer
    memcpy(iSDbuffer + highPoint, fb->buf + jpegSize - jpegRemain, RAMSIZE - highPoint);
    aviFile.write(iSDbuffer, RAMSIZE);
    jpegRemain -= RAMSIZE - highPoint;
    highPoint = 0;
  }
  wTime = millis() - wTime;
  wTimeTot += wTime;
  LOG_VRB("SD storage time %lu ms", wTime);
  // whats left or small frame
  memcpy(iSDbuffer + highPoint, fb->buf + jpegSize - jpegRemain, jpegRemain);
  highPoint += jpegRemain;

  buildAviIdx(jpegSize); // save avi index for frame
  vidSize += jpegSize + CHUNK_HDR;
  frameCnt++;
  fTime = millis() - fTime - wTime;
  fTimeTot += fTime;
  LOG_VRB("Frame processing time %lu ms", fTime);
  LOG_VRB("============================");
}

static void preFlush() {
  // Vorlauf-Bilder in die gerade geoeffnete AVI schreiben (aelteste zuerst)
  while (preCount) {
    if (frameCnt < frameLimit) {
      camera_fb_t tmp = {};
      tmp.buf = preRing[preHead].buf;
      tmp.len = preRing[preHead].len;
      saveFrame(&tmp);
    }
    prePop();
  }
  preHead = 0;
}

static bool closeAvi() {
  // closes the recorded file
  heapPoint("closeAvi Anfang");
  uint32_t vidDuration = millis() - startTime;
  uint32_t vidDurationSecs = lround(vidDuration / 1000.0f);
  uint32_t liveSecs = lround((vidDuration > aviPreMs ? vidDuration - aviPreMs : 0) / 1000.0f); // Dauer ohne Vorlauf, fuer die Mindestlaenge
  logLine();
  LOG_VRB("Capture time %lu, min seconds: %u ", vidDurationSecs, minSeconds);

  cTime = millis();
  // write remaining frame content to SD
  aviFile.write(iSDbuffer, highPoint);
  size_t readLen = 0;
  bool haveWav = false;
#if INCLUDE_AUDIO
  // add wav file if exists
  finishAudioRecord(true);
  haveWav = haveWavFile();
  if (haveWav) {
    do {
      readLen = writeWavFile(iSDbuffer, RAMSIZE);
      aviFile.write(iSDbuffer, readLen);
    } while (readLen > 0);
  }
#endif
  // save avi index
  finalizeAviIndex(frameCnt);
  do {
    readLen = writeAviIndex(iSDbuffer, RAMSIZE);
    if (readLen) aviFile.write(iSDbuffer, readLen);
  } while (readLen > 0);
  // save avi header at start of file
  float actualFPS = (1000.0f * (float)frameCnt) / ((float)vidDuration);
  uint8_t actualFPSint = (uint8_t)(lround(actualFPS));
  xSemaphoreTake(aviMutex, portMAX_DELAY);
  buildAviHdr(actualFPSint, fsizePtr, frameCnt);
  xSemaphoreGive(aviMutex);
  aviFile.seek(0, SeekSet); // start of file
  aviFile.write(aviHeader, AVI_HEADER_LEN);
  aviFile.close();
  LOG_VRB("Final SD storage time %lu ms", millis() - cTime);
  uint32_t hTime = millis();
#if INCLUDE_MQTT
  if (mqtt_active) {
    sprintf(jsonBuff, "{\"RECORD\":\"OFF\", \"TIME\":\"%s\"}", esp_log_system_timestamp());
    mqttPublish(jsonBuff);
    mqttPublishPath("record", "off");
  }
#endif
  if (liveSecs >= minSeconds) {
    // name file to include actual dateTime, FPS, duration, and frame count
    int alen = snprintf(aviFileName, FILE_NAME_LEN - 1, "%s_%s_%u_%lu%s%s%s.%s",
                        partName, frameData[fsizePtr].frameSizeStr, actualFPSint, vidDurationSecs,
                        haveWav ? "_S" : "", haveSrt ? "_M" : "", dashCamOn ? "_C" : "", AVI_EXT);
    if (alen > FILE_NAME_LEN - 1) LOG_WRN("file name truncated");
    STORAGE.rename(AVITEMP, aviFileName);
    LOG_VRB("AVI close time %lu ms", millis() - hTime);
    cTime = millis() - cTime;
#if INCLUDE_TELEM
    stopTelemetry(aviFileName);
#endif
    if (dashCamOn) forceRecord = true; // restart continuous recording
    else {
      // AVI stats
      LOG_INF("******** AVI recording stats ********");
      LOG_ALT("Recorded %s", aviFileName);
      LOG_INF("AVI duration: %lu secs", vidDurationSecs);
      LOG_INF("Number of frames: %u", frameCnt);
      vTaskDelay(pdMS_TO_TICKS(10)); // allow lower priority logging task to catch up
      LOG_INF("Required FPS: %u", FPS);
      LOG_INF("Actual FPS: %0.1f", actualFPS);
      LOG_INF("File size: %s", fmtSize(vidSize));
      vTaskDelay(pdMS_TO_TICKS(10));
      if (frameCnt) {
        LOG_INF("Average frame length: %lu bytes", vidSize / frameCnt);
        LOG_INF("Average frame monitoring time: %lu ms", dTimeTot / frameCnt);
        LOG_INF("Average frame buffering time: %lu ms", fTimeTot / frameCnt);
        LOG_INF("Average frame storage time: %lu ms", wTimeTot / frameCnt);
        vTaskDelay(pdMS_TO_TICKS(10));
      }
      LOG_INF("Average SD write speed: %lu kB/s", ((vidSize / wTimeTot) * 1000) / 1024);
      LOG_INF("File open / completion times: %lu ms / %lu ms", oTime, cTime);
      LOG_INF("Busy: %lu%%", std::min(100 * (wTimeTot + fTimeTot + dTimeTot + oTime + cTime) / vidDuration, (uint32_t)100));
      checkMemory();
      LOG_INF("*************************************");
      // send out notification of motion if requested
#if INCLUDE_SMTP
      if (smtpUse) {
        // send email with movement image
        char subjectMsg[100];
        snprintf(subjectMsg, sizeof(subjectMsg) - 1, "from %s, in file %s", hostName, aviFileName);
        emailAlert("Motion Alert", subjectMsg);
      } 
#endif
#if INCLUDE_TGRAM
      tgramAlert(aviFileName, "");
#endif
#if INCLUDE_FTP_HFS
      if (autoUpload) {
        if (deleteAfter) {
          // issue #380 - in case other files failed to transfer, do whole parent folder
          dateFormat(partName, sizeof(partName), true);
          fsStartTransfer(partName);
        } else fsStartTransfer(aviFileName); // transfer this file to remote ftp server
      }
#endif
    }
    if (!checkFreeStorage()) doRecording = forceRecord = false;
  } else {
    // delete too small files if exist
    STORAGE.remove(AVITEMP);
    LOG_INF("Insufficient capture duration: %lu secs", vidDurationSecs);
  }
  vTaskDelay(pdMS_TO_TICKS(50));
  LOG_CMD("#ER"); // notify browser of recording end
  heapPoint("closeAvi Ende");
  return (liveSecs >= minSeconds) ? true : false;
}

static bool processFrame() {
  // get camera frame
  static bool haveMotion = false;
  bool res = true;
  uint32_t dTime = millis();

  // Use time-based recovery to prevent Task Watchdog Timer (TWDT) resets.
  static uint32_t lastRecoveryTime = 0;
  static uint32_t recoveryAttempts = 0;
  constexpr uint32_t RECOVERY_INTERVAL_MS = 2000; // Wait 2000 milliseconds between recovery attempts.
  constexpr uint32_t MAX_RECOVERY_ATTEMPTS = 10;  // Stop recovery after 10 consecutive attempts.

  // Configurable rate limiting parameters for stall warnings.
  // Adjust STALL_LOG_INTERVAL_MS to change the minimum time between warnings.
  constexpr uint32_t STALL_LOG_INTERVAL_MS = 5000; 
  static uint32_t lastStallLogTime = 0;
  static int lastStalledStream = -1;

  camera_fb_t* fb = camGet();
  if (fb == NULL) {
    uint32_t currentTime = millis();

    // Limit recovery attempts to a specific time interval to prevent processor starvation.
    if (currentTime - lastRecoveryTime >= RECOVERY_INTERVAL_MS) {
      lastRecoveryTime = currentTime;
      recoveryAttempts++;

      if (recoveryAttempts <= MAX_RECOVERY_ATTEMPTS) {
        LOG_WRN("Camera fb_get returned NULL - attempting sensor recovery (attempt %u/%u)", 
                (unsigned int)recoveryAttempts, (unsigned int)MAX_RECOVERY_ATTEMPTS);
        
        sensor_t* s = esp_camera_sensor_get();
        if (s != NULL && s->reset != NULL) {
          s->reset(s);
          
          s->set_framesize(s, camInitFS); // GC2145: Aufloesung wie beim Start
        }
      } else {
        // Display an error log after maximum consecutive attempts.
        LOG_ERR("Camera fb_get failed %u times. Recovery limit reached. System requires hard reset.", 
                (unsigned int)recoveryAttempts);
      }
    }

    // Yield to the FreeRTOS Idle task to prevent TWDT reset during rapid NULL returns.
    vTaskDelay(pdMS_TO_TICKS(10));
    return false;
  }
  
  // Reset recovery counters when a valid frame is received.
  recoveryAttempts = 0;
  lastRecoveryTime = 0;

  if (fb->len == 0 || fb->len > maxFrameBuffSize) { // Replaced implicit boolean conversion with explicit zero check.
    LOG_WRN("Invalid camera frame length: %u (max: %u)", (unsigned int)fb->len, (unsigned int)maxFrameBuffSize);
    camReturn(fb);
    return false;
  }

  static uint32_t lastFrameRefWarning = 0;
  const bool frameRetained = retainCapturedFrame(fb);
  if (!frameRetained && millis() - lastFrameRefWarning >= 5000) {
    lastFrameRefWarning = millis();
    LOG_WRN("No shared-frame reference available; skipping live stream publication");
  }
  
  timeLapse(fb);

  for (int i = 0; i < vidStreams; i++) {
    if (i == 0 && dbgMotion) {
      // The motion debug stream uses motionJpeg rather than the camera JPEG.
      if (frameSemaphore[i] != NULL && xSemaphoreGive(frameSemaphore[i]) != pdPASS) {
        uint32_t currentTime = millis();
        if ((currentTime - lastStallLogTime >= STALL_LOG_INTERVAL_MS) || (lastStalledStream != i)) {
          lastStallLogTime = currentTime;
          lastStalledStream = i;
          LOG_VRB("Stream %d consumer stalled (semaphore full)", i);
        }
      }
    } else if (frameRetained) publishStreamFrame(i, fb);
  }
  
  if (doKeepFrame) {
    keepFrame(fb);
    doKeepFrame = false;
    if (frameReadySemaphore != NULL) {
      xSemaphoreGive(frameReadySemaphore); // Notify waiting task
    }
  }

  // determine if time to check for motion change
  uint8_t reasonMask = 0; // bitmask to capture multiple trigger sources.
  bool prevMotion = haveMotion;
  
  // determine if time to check for motion change
  bool shouldMonitor = doRecording ? isCapturing.load(std::memory_order_relaxed) : !dbgMotion;
  
  if (doMonitor(shouldMonitor)) {
    if (useMotion && checkMotion(fb, isCapturing.load(std::memory_order_relaxed))) {
      reasonMask |= 1; // Use bitwise OR to accumulate camera motion trigger.
    }
    if (!useMotion) {
      checkMotion(fb, false, true); // calculate light level only
    }
    irApply(); // IR-LED nach aktuellem Nachtstatus schalten
    nightFpsApply(); // FPS-Limit bei Nacht
#if INCLUDE_PERIPH
    if (pirUse && getPIRval()) {
      reasonMask |= 2; // Use bitwise OR to accumulate PIR motion trigger.
    }
#endif
#if INCLUDE_I2C && USE_MPU
    if (accelUse && checkAccelMove()) {
      reasonMask |= 4; // Use bitwise OR to accumulate accelerometer motion trigger.
    }
#endif
    haveMotion = (reasonMask != 0); // Simplified boolean assignment using explicit non-zero comparison.
  }

  // process motion status
  if (haveMotion && !prevMotion) {
    // start of movement detection
#if INCLUDE_PERIPH
    buzzerAlert(true); // sound buzzer if enabled
    if (lampAuto && nightTime) {
      setLamp(lampLevel);  // turn on lamp if requested
    }
#endif
  }
  
  if (!haveMotion) {
#if INCLUDE_PERIPH
    if (lampAuto) {
      setLamp(0); // turn off lamp
    }
    buzzerAlert(false); // turn off buzzer if still on
#endif
  }

  // recording status
  bool prevCapture = isCapturing.load(std::memory_order_relaxed);
  bool isCapturingNow = haveMotion || forceRecord;
  isCapturing.store(isCapturingNow, std::memory_order_relaxed);
  
  if (isCapturingNow && !prevCapture) {
    // new movement has occurred or record button pressed, start recording
    stopPlaying("New recording started"); // terminate any playback
    stopPlayback.store(true, std::memory_order_relaxed); // stop any subsequent playback
    
    if (!dashCamOn) {
      // Updated logging to evaluate bitmask flags and display all active trigger sources.
      LOG_ALT("Capture started by %s%s%s%s", 
              (reasonMask == 0) ? "Button " : "", 
              (reasonMask & 1) ? "Camera " : "", 
              (reasonMask & 2) ? "PIR " : "", 
              (reasonMask & 4) ? "Accelerometer " : "");
    }
    
#if INCLUDE_MQTT
    if (mqtt_active) {
      snprintf(jsonBuff, JSON_BUFF_LEN, "{\"RECORD\":\"ON\", \"TIME\":\"%s\"}", esp_log_system_timestamp());
      mqttPublish(jsonBuff);
      mqttPublishPath("record", "on");
    }
#endif
    wsAsyncSendJson("ustatus", "\"showRecord\":1");
    if (preCount && preSpanMs() > (uint32_t)preRollSecs * 1000UL + 1000UL) preClear(); // veraltete Bilder nicht verwenden
    aviPreMs = preSpanMs(); // Alter des aeltesten Vorlauf-Bildes, 0 = kein Vorlauf
    openAvi();
    if (preCount) {
      LOG_INF("Vorlauf: %u Bilder, %lu ms", (unsigned)preCount, (unsigned long)aviPreMs);
      preFlush();
    }
  }
  if (!isCapturingNow && !prevCapture && doRecording) prePush(fb); // ausserhalb einer Aufnahme Vorlauf mitfuehren

  if (isCapturingNow) {
    // capture is ongoing
    if (!dashCamOn) showProgress();
    if (frameCnt < frameLimit) {
      dTimeTot += (millis() - dTime);
      saveFrame(fb);
      if (frameCnt >= frameLimit) {
        // stop saving frames for this avi as limit reached
        isCapturing.store(false, std::memory_order_relaxed);
        isCapturingNow = false;
        if (!dashCamOn) {
          logLine();
          LOG_WRN("Auto closed recording after %u frames", (unsigned int)frameLimit);
        }
      }
    }
#if INCLUDE_PERIPH
    if (buzzerUse && FPS > 0 && frameCnt >= (static_cast<uint32_t>(buzzerDuration) * static_cast<uint32_t>(FPS))) {
      buzzerAlert(false); // turn off after given period
    }
#endif
  }

  if (frameRetained) releaseCapturedFrame(fb);
  else camReturn(fb);
  if (!isCapturingNow && prevCapture) {
    // finish recording (normal or forced)
    closeAvi();
    wsAsyncSendJson("ustatus", "\"showRecord\":0");
    stopPlayback.store(false, std::memory_order_relaxed); // allow for playbacks
  }
  return res;
}

static void captureTask(void* parameter) {
  // GC2145 nutzt SW-JPEG (fmt2jpg), was laenger als FPSinterval dauern kann.
  // vTaskDelayUntil wuerde ohne Reset sofort ohne Pause weiterlaufen und den Idle-Task/Watchdog aushungern!
  TickType_t lastWake = xTaskGetTickCount(); 
  while (true) {
    if (!isPlaying.load(std::memory_order_relaxed)) processFrame();
    const TickType_t period = pdMS_TO_TICKS(FPSinterval > 0 ? FPSinterval : 100);
    const TickType_t now = xTaskGetTickCount();
    if ((now - lastWake) >= period) {
      // Intervall wurde ueberschritten -> mind. 10ms Pause erzwingen, damit Idle-Task & Watchdog laufen koennen
      vTaskDelay(pdMS_TO_TICKS(10));
      lastWake = xTaskGetTickCount();
    } else {
      vTaskDelayUntil(&lastWake, period);
    }
  }
  vTaskDelete(NULL);
}

uint8_t nightFPS = 4;   // FPS limit while night is detected, 0 = no limit

static uint8_t reqFPS = 0; // FPS requested by user / frame size, FPS is the effective value

void nightFpsApply() {
  // limit FPS at night (more time per frame for processing, smaller recordings), restore by day
  if (reqFPS == 0) return;
  uint8_t want = (nightFPS > 0 && nightTime && nightFPS < reqFPS) ? nightFPS : reqFPS;
  if (want != FPS) {
    FPS = want;
    FPSinterval = 1000 / FPS;
    LOG_INF("FPS %u (%s)", FPS, nightTime ? "night limit" : "day");
  }
}

uint8_t setFPS(uint8_t val) {
  // change or retrieve FPS value
  if (val > MAX_FPS) val = MAX_FPS; // v1.1.6: Obergrenze 15 fps (Software-JPEG schafft ohnehin nicht mehr)
  if (val) {
    reqFPS = val;
    FPS = val;
    FPSinterval = 1000 / FPS;
    nightFpsApply();
  }
  return FPS;
}

uint8_t setFPSlookup(uint8_t val) {
  // set FPS from framesize lookup
  fsizePtr = val;
  return setFPS(DEFAULT_FPS); // v1.1.15: immer Standard 5 fps, unabhaengig von der Aufloesung
}

/********************** plackback AVI as MJPEG ***********************/

static fnameStruct extractMeta(const char* fname) {
  // extract FPS, duration, and frame count from avi filename
  fnameStruct fnameMeta = {0, 0, 0};
  char fnameStr[FILE_NAME_LEN];
  strcpy(fnameStr, fname);
  // replace all '_' with space for sscanf
  replaceChar(fnameStr, '_', ' ');
  int items = sscanf(fnameStr, "%*s %*s %*s %hhu %lu", &fnameMeta.recFPS, &fnameMeta.recDuration);
  if (items != 2) LOG_ERR("failed to parse %s, items %u", fname, items);
  return fnameMeta;
}

static void playbackFPS(const char* fname) {
  // extract meta data from filename to commence playback
  fnameStruct fnameMeta = extractMeta(fname);
  recFPS = fnameMeta.recFPS;
  if (recFPS < 1) recFPS = 1;
  recDuration = fnameMeta.recDuration;
  recFPSinterval = 1000 / recFPS;
}

static void readSD() {
  // read next cluster from SD for playback
  uint32_t rTime = millis();
  // read to interim dram before copying to psram
  readLen = 0;
  if (!stopPlayback.load(std::memory_order_relaxed)) {
    readLen = playbackFile.read(iSDbuffer + RAMSIZE + CHUNK_HDR, RAMSIZE);
    LOG_VRB("SD read time %lu ms", millis() - rTime);
  }
  wTimeTot += millis() - rTime;
  xSemaphoreGive(readSemaphore); // signal that ready
}


void openSDfile(const char* streamFile) {
  // open selected file on SD for streaming
  if (stopPlayback.load(std::memory_order_relaxed)) LOG_WRN("Playback refused - capture in progress");
  else {
    stopPlaying("Already playing");
    strcpy(aviFileName, streamFile);
    LOG_INF("Playing %s", aviFileName);
    playbackFile = STORAGE.open(aviFileName, FILE_READ);
    playbackFile.seek(AVI_HEADER_LEN, SeekSet); // skip over header
    playbackFPS(aviFileName);
    isPlaying.store(true, std::memory_order_relaxed); //playback status
    doPlayback = true; // control playback
    readSD(); // prime playback task
  }
}

mjpegStruct getNextFrame(bool firstCall) {
  // get next cluster on demand when ready for opened avi
  mjpegStruct mjpegData = {0, 0, 0};
  static bool remainingBuff;
  static bool completedPlayback; // indicates that playback completed 
  static size_t buffOffset;
  static uint32_t hTimeTot;
  static uint32_t tTimeTot;
  static uint32_t hTime;
  static size_t remainingFrame;
  static size_t buffLen;
  static TickType_t lastWake;
  static TickType_t period;
  const uint32_t dcVal = 0x63643030; // value of 00dc marker
  if (firstCall) {
    sTime = millis();
    hTime = millis();
    remainingBuff = completedPlayback = false;
    frameCnt = remainingFrame = vidSize = buffOffset = 0;
    wTimeTot = fTimeTot = hTimeTot = tTimeTot = 1; // avoid divide by 0
    period = pdMS_TO_TICKS(recFPSinterval);
    lastWake = xTaskGetTickCount();
  }
  LOG_VRB("http send time %lu ms", millis() - hTime);
  hTimeTot += millis() - hTime;
  uint32_t mTime = millis();
  if (!stopPlayback.load(std::memory_order_relaxed)) {
    // continue sending out frames
    if (!remainingBuff) {
      // load more data from SD
      mTime = millis();
      // move final bytes to buffer start in case jpeg marker at end of buffer
      memcpy(iSDbuffer, iSDbuffer + RAMSIZE, CHUNK_HDR);
      xSemaphoreTake(readSemaphore, portMAX_DELAY); // wait for read from SD card completed
      buffLen = readLen;
      LOG_VRB("SD wait time %lu ms", millis() - mTime);
      wTimeTot += millis() - mTime;
      mTime = millis();
      // overlap buffer by CHUNK_HDR to prevent jpeg marker being split between buffers
      memcpy(iSDbuffer + CHUNK_HDR, iSDbuffer + RAMSIZE + CHUNK_HDR, buffLen); // load new cluster from double buffer
      LOG_VRB("memcpy took %lu ms for %u bytes", millis() - mTime, buffLen);
      fTimeTot += millis() - mTime;
      remainingBuff = true;
      if (buffOffset > RAMSIZE) buffOffset = 4; // special case, marker overlaps end of buffer
      else buffOffset = frameCnt ? 0 : CHUNK_HDR; // only before 1st frame
      xTaskNotifyGive(playbackHandle); // wake up task to get next cluster - sets readLen
    }
    mTime = millis();
    if (!remainingFrame) {
      // at start of jpeg frame marker
      uint32_t inVal;
      memcpy(&inVal, iSDbuffer + buffOffset, 4);
      if (inVal != dcVal) {
        // reached end of frames to stream
        mjpegData.buffLen = buffOffset; // remainder of final jpeg
        mjpegData.buffOffset = 0; // from start of buff
        mjpegData.jpegSize = 0;
        stopPlayback.store(true, std::memory_order_relaxed);
        completedPlayback = true;
        LOG_CMD("#SP"); // notify browser
        return mjpegData;
      } else {
        // get jpeg frame size
        uint32_t jpegSize;
        memcpy(&jpegSize, iSDbuffer + buffOffset + 4, 4);
        remainingFrame = jpegSize;
        vidSize += jpegSize;
        buffOffset += CHUNK_HDR; // skip over marker
        mjpegData.jpegSize = jpegSize; // signal start of jpeg to webServer
        mTime = millis();
        // wait for adjusted frame rate interval to continue
        vTaskDelayUntil(&lastWake, period);
        LOG_VRB("frame timer wait %lu ms", millis() - mTime);
        tTimeTot += millis() - mTime;
        frameCnt++;
        showProgress();
      }
    } else mjpegData.jpegSize = 0; // within frame,
    // determine amount of data to send to webServer
    if (buffOffset > RAMSIZE) mjpegData.buffLen = 0; // special case
    else mjpegData.buffLen = (remainingFrame > buffLen - buffOffset) ? buffLen - buffOffset : remainingFrame;
    mjpegData.buffOffset = buffOffset; // from here
    remainingFrame -= mjpegData.buffLen;
    buffOffset += mjpegData.buffLen;
    if (buffOffset >= buffLen) remainingBuff = false;
  } else {
    // finished, close SD file used for streaming
    playbackFile.close();
    logLine();
    if (!completedPlayback) LOG_INF("Force close playback");
    uint32_t playDuration = (millis() - sTime) / 1000;
    uint32_t totBusy = wTimeTot + fTimeTot + hTimeTot;
    LOG_INF("******** AVI playback stats ********");
    LOG_INF("Playback %s", aviFileName);
    LOG_INF("Recorded FPS %u, duration %lu secs", recFPS, recDuration);
    LOG_INF("Playback FPS %0.1f, duration %lu secs", (float)frameCnt / playDuration, playDuration);
    LOG_INF("Number of frames: %u", frameCnt);
    vTaskDelay(pdMS_TO_TICKS(10)); // allow time for lower priority logging task to catch up
    if (frameCnt) {
      LOG_INF("Average SD read speed: %lu kB/s", ((vidSize / wTimeTot) * 1000) / 1024);
      LOG_INF("Average frame SD read time: %lu ms", wTimeTot / frameCnt);
      LOG_INF("Average frame processing time: %lu ms", fTimeTot / frameCnt);
      LOG_INF("Average frame delay time: %lu ms", tTimeTot / frameCnt);
      LOG_INF("Average http send time: %lu ms", hTimeTot / frameCnt);
      LOG_INF("Busy: %lu%%", min(100 * totBusy / (totBusy + tTimeTot), (uint32_t)100));
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    checkMemory();
    LOG_INF("*************************************\n");
    stopPlayback.store(false, std::memory_order_relaxed);
    isPlaying.store(false, std::memory_order_relaxed);
    mjpegData.buffLen = mjpegData.buffOffset = 0; // signal end of jpeg
  }
  hTime = millis();
  return mjpegData;
}

void stopPlaying(const char* reason) {
  if (isPlaying.load(std::memory_order_relaxed)) {
    // force stop any currently running playback
    stopPlayback.store(true, std::memory_order_relaxed);
    // wait till stopped cleanly, but prevent infinite loop
    uint32_t timeOut = millis();
    while (doPlayback && (millis() - timeOut < MAX_FRAME_WAIT)) {
      vTaskDelay(pdMS_TO_TICKS(10)); // Yield to prevent WDT reset
    }
    if (doPlayback) {
      // not yet closed, so force close
      doPlayback = false; // stop webserver playback
      xSemaphoreGive(readSemaphore); // Unblock any waiting read task
      vTaskDelay(pdMS_TO_TICKS(10)); // Reduced from 200ms to minimize jitter, sufficient for task switch
    }
    logLine();
    LOG_INF("Playback stopped: %s", reason);
    stopPlayback.store(false, std::memory_order_relaxed);
    isPlaying.store(false, std::memory_order_relaxed);
  }
}

static void playbackTask(void* parameter) {
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    readSD();
  }
  vTaskDelete(NULL);
}

/******************* Startup ********************/

static bool startSDtasks() {
  // tasks to manage SD card operation
  // set initial camera framesize and FPS from configs
  sensor_t * s = esp_camera_sensor_get();
  fsizePtr = camInitFS; // GC2145: Aufloesung ist beim Kamerastart festgelegt
  s->set_framesize(s, camInitFS);
  setFPS(FPS);
  xTaskCreateWithCaps(&playbackTask, "playbackTask", PLAYBACK_STACK_SIZE, NULL, PLAY_PRI, &playbackHandle, STACK_MEM);
  xTaskCreatePinnedToCore(&captureTask, "captureTask", CAPTURE_STACK_SIZE, NULL, CAPTURE_PRI, &captureHandle, 1); // v1.1.21: fest auf Kern 1
  if (captureHandle == NULL) {
    // Usually insufficient memory
    snprintf(startupFailure, SF_LEN, STARTUP_FAIL "Insufficient memory, remove optional features");
    LOG_WRN("%s", startupFailure);
    OTAprereq();
    return false;
  }
  debugMemory("startSDtasks");
  return true;
}

bool prepRecording() {
  // initialisation & prep for AVI capture
  readSemaphore = xSemaphoreCreateBinary();
  aviMutex = xSemaphoreCreateMutex();
  motionSemaphore = xSemaphoreCreateBinary();
  frameReadySemaphore = xSemaphoreCreateBinary(); // Initialize event-driven wait semaphore
  for (int i = 0; i < vidStreams; i++) frameSemaphore[i] = xSemaphoreCreateBinary();
  reloadConfigs(); // apply camera config
  if (!startSDtasks()) return false;
  LOG_INF("Log auf SD-Karte: %s", sdLog ? "an" : "aus"); // v1.1.27: Hilfe bei der Fehlersuche, wenn kein SD-Log vorhanden ist
#if INCLUDE_TINYML
  LOG_INF("%sUsing TinyML", mlUse ? "" : "Not ");
#endif

  if ((fs::LittleFSFS*)&STORAGE == &LittleFS) {
    // prevent recording
    sdFreeSpaceMode = 0;
    sdMinCardFreeSpace = 0;
    doRecording = false;
    sdLog = false;
    useMotion = false;
    LOG_WRN("Recording disabled as no SD card");
  } else {
    LOG_INF("To record new AVI, do one of:");
    LOG_INF("- press Start Recording on web page");
#if INCLUDE_PERIPH
    if (pirUse) {
      LOG_INF("- attach PIR to pin %u", pirPin);
      LOG_INF("- raise pin %u to 3.3V", pirPin);
    }
#endif
#if INCLUDE_I2C
    if (accelUse) LOG_INF("- accelerometer movement");
#endif
    if (useMotion) LOG_INF("- move in front of camera");
  }
  logLine();
  debugMemory("prepRecording");
  return true;
}

bool waitForFrame() {
  // wait for kept frame to be available
  uint32_t startTime = millis();
  doKeepFrame = true;
  // Prefer event-driven wait with timeout to reduce jitter and CPU load
  if (frameReadySemaphore != NULL) {
    TickType_t timeoutTicks = pdMS_TO_TICKS(MAX_FRAME_WAIT);
    if (xSemaphoreTake(frameReadySemaphore, timeoutTicks) == pdTRUE) {
      if (alertBufferSize > 0) return true;
    }
  } else {
    // Safe fallback to polling delay if semaphore is unavailable
    while (doKeepFrame && (millis() - startTime < MAX_FRAME_WAIT)) {
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
  
  if (!doKeepFrame && alertBufferSize > 0) return true;
  LOG_WRN("Unable to fetch image");
  return false;
}

void appShutdown() {
  timeLapse(NULL, true);
}

static void deleteTask(TaskHandle_t& thisTaskHandle) {
  // hangs if try deleting null thisTaskHandle
  if (thisTaskHandle != NULL) vTaskDelete(thisTaskHandle);
  thisTaskHandle = NULL;
}

void endTasks() {
  for (int i = 0; i < numStreams; i++) deleteTask(sustainHandle[i]);
  deleteTask(captureHandle);
  deleteTask(playbackHandle);
#if INCLUDE_TELEM
  deleteTask(telemetryHandle);
#endif
#if INCLUDE_PERIPH
  deleteTask(servoHandle);
  deleteTask(stickHandle);
#if INCLUDE_DS18B20
  deleteTask(DS18B20handle);
#endif
#endif
#if INCLUDE_SMTP
  deleteTask(emailHandle);
#endif
#if INCLUDE_FTP_HFS
  deleteTask(fsHandle);
#endif
#if INCLUDE_TGRAM
  deleteTask(telegramHandle);
#endif
#if INCLUDE_AUDIO
  deleteTask(audioHandle);
#endif
  deleteTask(statusCheckHandle);
    
  // Clean up semaphores to prevent resource leaks
  if (frameReadySemaphore != NULL) {
    vSemaphoreDelete(frameReadySemaphore);
    frameReadySemaphore = NULL;
  }
}

void OTAprereq() {
  // free up heap space, or crashes esp32
  doPlayback = forceRecord = false;
#if INCLUDE_PERIPH
  setStickTimer(false);
#endif
  stopPing();
  endTasks();
  esp_camera_deinit();
  vTaskDelay(pdMS_TO_TICKS(100));
}

#ifdef CAMERA_MODEL_DFRobot_FireBeetle2_ESP32S3
// This board has a configurable power supply
// Need to instal following library
#include "DFRobot_AXP313A.h" // https://github.com/cdjq/DFRobot_AXP313A
DFRobot_AXP313A axp;

static bool camPower() {
  int pwrRetry = 5;
  while (pwrRetry--) {
    if (axp.begin() == 0) {
      axp.enableCameraPower(axp.eOV2640);
      return true;
    } else vTaskDelay(pdMS_TO_TICKS(1000));
  }
  LOG_ERR("Failed to power up camera");
  return false;
}

#else

static bool camPower() {
  // dummy
  return true;
}
#endif

static esp_err_t changeXCLK(camera_config_t config) {
  //since the original setup doesnt create over 20MHz clock, we do it forcefully
  if (config.xclk_freq_hz <= 20 * OneMHz) return ESP_OK;
  esp_err_t res = ESP_OK;
  // Deinitialize the existing LEDC configuration
  ledc_stop(LEDC_LOW_SPEED_MODE, config.ledc_channel, 0);
  vTaskDelay(pdMS_TO_TICKS(5));
  // Configure the LEDC timer
  ledc_timer_config_t ledc_timer = {
    .speed_mode = LEDC_LOW_SPEED_MODE,
    .duty_resolution = LEDC_TIMER_1_BIT,
    .timer_num = config.ledc_timer,
    .freq_hz = (uint32_t)config.xclk_freq_hz,
    .clk_cfg = LEDC_AUTO_CLK
  };
  res = ledc_timer_config(&ledc_timer);
  if (res != ESP_OK) {
    LOG_ERR("Failed to configure timer %s", espErrMsg(res));
    return res;
  }
  // Configure the LEDC channel
  ledc_channel_config_t ledc_channel = {
    .gpio_num = XCLK_GPIO_NUM,
    .speed_mode = LEDC_LOW_SPEED_MODE,
    .channel = config.ledc_channel,
    .intr_type = LEDC_INTR_DISABLE,
    .timer_sel = config.ledc_timer,
    .duty = 1,  // 50% duty cycle for 1-bit resolution
    .hpoint = 0
  };
  res = ledc_channel_config(&ledc_channel);
  if (res != ESP_OK) {
    LOG_ERR("Failed to configure channel %s", espErrMsg(res));
    return res;
  }
  vTaskDelay(pdMS_TO_TICKS(200)); // base on datasheet, it needs < 300 ms for configuration to settle in. we just put 200ms. it doesnt hurt.
  return res;
}

bool initCam() {
  // initialise camera depending on model and board
  if (FRAMESIZE_INVALID != sizeof(frameData) / sizeof(frameData[0]))
    LOG_ERR("framesize_t entries %d != frameData entries %d", FRAMESIZE_INVALID, sizeof(frameData) / sizeof(frameData[0]));
  if (!camPower()) return false;
#if INCLUDE_I2C
  if (shareI2C(SIOD_GPIO_NUM, SIOC_GPIO_NUM)) {
    // if shared, set camera to use shared
    siodGpio = -1;
    siocGpio = -1;
  }
#endif


  // Cache PSRAM size to avoid multiple hardware/register reads
  const size_t psramSize = ESP.getPsramSize();

  // buffer sizing depends on psram size (2M, 4M or 8M)
  // FRAMESIZE_QSXGA = 1MB, FRAMESIZE_UXGA = 375KB (as JPEG)
  // Omnivision camera models
  maxFS = FRAMESIZE_SVGA; // 2M
  if (psramSize > 5 * ONEMEG) maxFS = FRAMESIZE_QSXGA; // 8M
  else if (psramSize > 3 * ONEMEG) maxFS = FRAMESIZE_UXGA; // 4M
#ifdef USE_PY260
  // PY260 camera has different frame sizes
  maxFS = (psramSize > 5 * ONEMEG) ? FRAMESIZE_5MP : FRAMESIZE_HD;
#endif
  
  maxFS = FRAMESIZE_SVGA; // GC2145: Software-JPEG, hoechste Aufloesung SVGA (800x600), darunter QVGA, HVGA, VGA
  
  // Cache frame data reference to avoid repeated array indexing
  const auto& frameInfo = frameData[maxFS];
  
  // define buffer size depending on maximum frame size available, esp32-camera/driver/cam_hal.c: cam_obj->recv_size
  // Use size_t to prevent integer overflow during multiplication
  size_t requiredBuffSize = static_cast<size_t>(frameInfo.frameWidth) * frameInfo.frameHeight / 2;
  maxFrameBuffSize = maxAlertBuffSize = requiredBuffSize;
  
  if (alertBuffer == NULL) {
    alertBuffer = psramFound() ? static_cast<uint8_t*>(ps_malloc(maxAlertBuffSize)) : static_cast<uint8_t*>(malloc(maxAlertBuffSize));
    if (alertBuffer == NULL) {
      LOG_ERR("Failed to allocate alertBuffer (%u bytes)", static_cast<unsigned int>(maxAlertBuffSize));
      snprintf(startupFailure, SF_LEN, STARTUP_FAIL "Memory allocation failed for alert buffer");
      return false;
    }
  }
  
  LOG_INF("Max frame size for %s PSRAM is %s ", fmtSize(psramSize), frameInfo.frameSizeStr);

  // configure camera
  // Zero-initialize to prevent undefined behavior from garbage values in unassigned fields
  camera_config_t config = {0};
  config.ledc_channel = LEDC_CHANNEL_1;
  config.ledc_timer = LEDC_TIMER_1;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = siodGpio;
  config.pin_sccb_scl = siocGpio;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = xclkMhz * OneMHz;
  config.pixel_format = PIXFORMAT_RGB565; // GC2145
  config.grab_mode = CAMERA_GRAB_LATEST;
  // init with high specs to pre-allocate larger buffers
  config.fb_location = CAMERA_FB_IN_PSRAM;
  // gespeicherte Aufloesung lesen: QVGA, HVGA, VGA oder SVGA, Wechsel erfordert Neustart
  camInitFS = FRAMESIZE_VGA;
  {
    char fsStr[8] = {0};
    int savedFS = retrieveConfigVal("framesize", fsStr) ? atoi(fsStr) : (int)FRAMESIZE_VGA;
    if (GC_FS_ALLOWED(savedFS) && savedFS <= (int)maxFS) camInitFS = (framesize_t)savedFS;
  }
  config.frame_size = camInitFS;
  config.jpeg_quality = 12;
  config.fb_count = (camInitFS > FRAMESIZE_VGA) ? 2 : CAMERA_FB_COUNT; // SVGA/XGA RGB565 = 0.96/1.5MB pro Frame
  config.sccb_i2c_port = 0;// using I2C 0. to be sure what port we are using.

#if defined(CAMERA_MODEL_ESP_EYE)
  pinMode(13, INPUT_PULLUP);
  pinMode(14, INPUT_PULLUP);
#endif

  // camera init
  esp_err_t err = ESP_FAIL;
  uint8_t retries = 2;
  while (retries && err != ESP_OK) {
    err = esp_camera_init(&config);
    if (err == ESP_OK) err = changeXCLK(config);
    if (err != ESP_OK) {
      // power cycle the camera, provided pin is connected
#if (defined(PWDN_GPIO_NUM)) && (PWDN_GPIO_NUM > -1) // both checks are needed. if send -1 to digitalWrite, it can cause crash.
      digitalWrite(PWDN_GPIO_NUM, 1);
      vTaskDelay(pdMS_TO_TICKS(100));
      digitalWrite(PWDN_GPIO_NUM, 0);
      vTaskDelay(pdMS_TO_TICKS(100));
#else
      vTaskDelay(pdMS_TO_TICKS(200));
#endif
      retries--;
    }
  }
  // GC2145: pruefen, ob mit XGA-Puffern ein Bild geliefert wird, sonst Rueckfall auf VGA (wie bisher)
  if (camInitFS > FRAMESIZE_VGA) {
    bool frameOk = false;
    if (err == ESP_OK) {
      camera_fb_t* testFb = esp_camera_fb_get();
      if (testFb != NULL) {
        esp_camera_fb_return(testFb);
        frameOk = true;
      }
    }
    if (!frameOk) {
      LOG_WRN("Camera init with %s failed (err 0x%X), falling back to VGA", frameInfo.frameSizeStr, err);
      if (err == ESP_OK) esp_camera_deinit();
      maxFS = camInitFS = FRAMESIZE_VGA;
      config.frame_size = FRAMESIZE_VGA;
      config.fb_count = CAMERA_FB_COUNT;
      err = ESP_FAIL;
      retries = 2;
      while (retries && err != ESP_OK) {
        err = esp_camera_init(&config);
        if (err == ESP_OK) err = changeXCLK(config);
        if (err != ESP_OK) {
          vTaskDelay(pdMS_TO_TICKS(200));
          retries--;
        }
      }
    }
  }
  setLamp(DevStatus::STARTING, lampLevel);
  if (err != ESP_OK) sprintf(saveFailure, "Camera init error 0x%X:%s on %s", err, espErrMsg(err), CAM_BOARD);
  return err == ESP_OK ? true : false;
}

bool prepCam() {
#if INCLUDE_DRONE
  // in drone mode, continuous dashcam rcording is enabled
  // set dashcam recording option on
  timeLapseOn = useMotion = false;
  if (!dashCamOn) dashCamOn = 2; // apply default 2 minute recordings if not specified
  colorDepth = GRAYSCALE_BYTES;
#endif

  bool res = true;
  uint16_t PID = 0;
  sensor_t* s = esp_camera_sensor_get();
  if (s == NULL) snprintf(startupFailure, SF_LEN, STARTUP_FAIL "Failed to access camera data on %s", CAM_BOARD);
  else {
    PID = s->id.PID;
    switch (PID) {
      case (OV2640_PID):
        strcpy(camModel, "OV2640");
        break;
      case (OV3660_PID):
        strcpy(camModel, "OV3660");
        break;
      case (OV5640_PID): {
        strcpy(camModel, "OV5640");
#if INCLUDE_AF
        // enable autofocus for OV5640 if equipped - see https://github.com/0015/ESP32-OV5640-AF
        ov5640AF.start(s);
        uint8_t res = ov5640AF.focusInit();
        if (res == 0) res = ov5640AF.autoFocusMode();
        if (res == 0) LOG_INF("OV5640 Auto Focus available");
        else LOG_WRN("OV5640 Auto Focus fail: %u", res);
#endif
        break;
      }
      case (GC2145_PID):
        strcpy(camModel, "GC2145");
        pinMode(DFR_IR_PIN, OUTPUT);
        irReady = true;
        irApply();
        break;
      case (MEGA_CCM_PID):
        strcpy(camModel, "PY260");
        break;
      default:
        // not recognised
        // 16 bytes is sufficient for "PID=0xXXXX\0", preventing buffer overflow
        snprintf(startupFailure, SF_LEN, STARTUP_FAIL "Camera PID=0x%X not recognised", PID);
        res = false;
        break;
    }
    
    if (res) {
      // set frame size to configured value
      s->set_framesize(s, camInitFS); // GC2145: gleiche Aufloesung wie beim Kamerastart
      fsizePtr = camInitFS;

      // model specific corrections
      if (PID == OV3660_PID) {
        // initial sensors are flipped vertically and colors are a bit saturated
        s->set_vflip(s, 1);//flip it back
        s->set_brightness(s, 1);//up the brightness just a bit
        s->set_saturation(s, -2);//lower the saturation
      }

  #if defined(CAMERA_MODEL_M5STACK_WIDE) || defined(CAMERA_MODEL_M5STACK_ESP32CAM)
      s->set_vflip(s, 1);
      s->set_hmirror(s, 1);
  #endif

  #if defined(CAMERA_MODEL_ESP32S3_EYE)
      s->set_vflip(s, 1);
  #endif
      res = true;
    }
    
    // check that camera data is accessible and allow sensor AEC/AWB to settle
    if (res) {
      // Discard first few frames to allow automatic exposure and white balance to settle.
      // OV2640 and similar sensors need ~1-2 seconds; 3 frames with small delays is effective.
      const uint8_t warmupFrames = 3;
      camera_fb_t* fb = NULL;
      
      for (uint8_t i = 0; i < warmupFrames; ++i) {
        fb = camGet();
        if (fb != NULL) {
          camReturn(fb);
          fb = NULL;
          // Small delay to allow sensor ISP to adjust AEC/AWB
          vTaskDelay(pdMS_TO_TICKS(150));
        } else {
          LOG_WRN("Camera warmup frame %d failed to grab", i + 1);
          break; // If it fails, the final check will catch it
        }
      }

      // Final validation frame
      fb = camGet();
      if (fb == NULL) {
        // usually a camera hardware / ribbon cable fault
        snprintf(startupFailure, SF_LEN, STARTUP_FAIL "Camera model %s failed to get camera frame - check camera hardware", camModel);
        res = false;
      } else {
        camReturn(fb);
        fb = NULL;
        res = true;
        LOG_INF("Camera model %s ready @ %uMHz (AEC/AWB settled)", camModel, xclkMhz);
        if (timeLapseOn) dashCamOn = 0;
        if (dashCamOn) {
          timeLapseOn = useMotion = false; // disable timeLapse and motion recording
          // Cast to uint32_t to prevent potential integer overflow
          frameLimit = static_cast<uint32_t>(FPS) * dashCamOn * 60; // frameLimit is not changed if FPS later changed without restart
          if (frameLimit > maxFrames) {
            frameLimit = maxFrames;
            LOG_WRN("Max continuous recording time interval is %d mins", frameLimit / FPS / 60);
          } else {
            LOG_INF("Do continuous recording at %d min intervals", dashCamOn);
          }
          forceRecord = true;
        } else {
          frameLimit = maxFrames;
        }
      }
    }
  }
  debugMemory("prepCam");
  return res;
}

#else

// dummies
void appShutdown() {}
void OTAprereq() {}
uint8_t setFPSlookup(uint8_t val) {return 0;}

#endif // AUXILIARY
