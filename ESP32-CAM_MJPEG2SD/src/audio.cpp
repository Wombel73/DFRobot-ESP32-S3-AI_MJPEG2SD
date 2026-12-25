//
// Handle microphone input, and speaker output via amp.
// The microphone input, and the output to amplifier, each make use of a
// separate I2S peripheral in the ESP32 or ESP32S3.
// I2S and PDM microphones are supported.
// I2S amplifiers are supported.
//
// If using I2S mic and I2S amp, then the following pins should be set to same shared values:
// - micSckPin = mampBckIo
// - micSWsPin = mampSwsIo
// PDM mic must use separate pins to I2S amp
//
// A browser microphone and on a PC or phone can be used:
// - for VoiceChanger app, this is used instead of local mic
//   - need to press PC Mic button before selecting an action
// - for MJPEG2SD app, this is passed thru to speaker, independent of local mic
//   - need to enable use amp and pins in Config / Peripherals for Start Mic button to be available on web page
//   - browser mic should only be activated when need to speak
// Windows needs to allow microphone use in Microphone Privacy Settings
// In Microphone Properties / Advanced, check bit depth and sample rate (normally 16 bit 48kHz)
// Chrome needs to allow access to mic from insecure (http) site:
// Go to : chrome://flags/#unsafely-treat-insecure-origin-as-secure
// Enter app URL in box: http://<app_ip_address>
//
// s60sc 2024

#include "appGlobals.h"

#if INCLUDE_AUDIO 

#include <ESP_I2S.h>
I2SClass I2Spdm;
I2SClass I2Sstd;

// On ESP32, only I2S1 available with camera
i2s_port_t MIC_CHAN = I2S_NUM_1;
i2s_port_t AMP_CHAN = I2S_NUM_0;

static bool micUse = false; // esp mic available
bool micRem = false; // use browser mic (depends on app)
static bool ampUse = false; // whether esp amp / speaker available
bool spkrRem = false; // use browser speaker
std::atomic<bool> stopAudio = false;
static bool micRecording = false;

// I2S devices
bool I2Smic; // true if I2S, false if PDM
// I2S SCK and I2S BCLK can share same pin
// I2S WS and I2S LRCLK can share same pin

// I2S external Microphone pins
// INMP441 I2S microphone pinout, connect L/R to GND for left channel
// MP34DT01 PDM microphone pinout, connect SEL to GND for left channel
int micSckPin = -1; // I2S SCK
int micSWsPin = -1; // I2S WS, PDM CLK
int micSdPin = -1;  // I2S SD, PDM DAT

// I2S Amplifier pins
// MAX98357A 
// SD leave as mono (unconnected)
// Gain: 100k to GND works, not direct to GND. Unconnected is 9 dB 
int mampBckIo = -1; // I2S BCLK or SCK
int mampSwsIo = -1;  // I2S LRCLK or WS
int mampSdIo = -1;   // I2S DIN

int ampTimeout = 1000; // ms for amp write abandoned if no output
uint32_t SAMPLE_RATE = 16000;  // audio rate in Hz
int micGain = 0;  // microphone gain 0 is off 
int8_t ampVol = 0; // amplifier volume factor 0 is off

TaskHandle_t audioHandle = NULL;

static int totalSamples = 0;
static const uint8_t sampleWidth = sizeof(int16_t);
const size_t sampleBytes = DMA_BUFF_LEN * sampleWidth;
int16_t* sampleBuffer = NULL;
static uint8_t* wsBuffer = NULL;
static size_t wsBufferLen = 0;

// Shared semaphore to signal audioStream (in streamServer.cpp) that audio data is ready.
// IMPORTANT: Ensure this is declared as 'extern SemaphoreHandle_t audioReadySemaphore;' in appGlobals.h
// and the 'static' declaration in streamServer.cpp is removed to avoid multiple definition errors.
extern SemaphoreHandle_t audioReadySemaphore;

// Event-driven wait semaphore to replace fixed delay polling for browser mic input
static SemaphoreHandle_t wsAudioReadySemaphore = NULL;

uint8_t* audioBuffer = NULL; // mic input streamed to NVR or RTSP
size_t audioBytes = 0; 

static const char* micLabels[2] = {"PDM", "I2S"};

#ifdef CONFIG_IDF_TARGET_ESP32S3
#define psramMax (ONEMEG * 6)
#else
#define psramMax (ONEMEG * 2)
#endif
#ifdef ISCAM
bool AudActive = false; // whether to show audio features
static File wavFile;
#endif
#ifdef ISVC
uint8_t* recAudioBuffer = NULL;
size_t recAudioBytes = 0; 
#endif
static uint8_t wavHeader[WAV_HDR_LEN] = { // WAV header template
  0x52, 0x49, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x57, 0x41, 0x56, 0x45, 0x66, 0x6D, 0x74, 0x20,
  0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x11, 0x2B, 0x00, 0x00, 0x11, 0x2B, 0x00, 0x00,
  0x02, 0x00, 0x10, 0x00, 0x64, 0x61, 0x74, 0x61, 0x00, 0x00, 0x00, 0x00,
};

void applyVolume() {
  // determine required volume setting
  int8_t adjVol = ampVol * 2; // use web page setting
#ifdef ISVC
  adjVol = checkPotVol(adjVol);  // use potentiometer setting if available
#endif
  if (adjVol) {
    // increase or reduce volume, 6 is unity eg midpoint of pot / web slider
    adjVol = adjVol > 5 ? adjVol - 5 : adjVol - 7; 
    // apply volume control to samples
    for (int i = 0; i < DMA_BUFF_LEN; i++) {   
      // apply volume control 
      sampleBuffer[i] = adjVol < 0 ? sampleBuffer[i] / abs(adjVol) : constrain((int32_t)sampleBuffer[i] * adjVol, SHRT_MIN, SHRT_MAX);
    }
  } // else turn off volume
}

static bool setupMic() {
  bool res;
  if (micSckPin < 0 && I2Smic) {
    LOG_WRN("Switching to PDM mic setup as I2S SCK pin not defined");
    I2Smic = false;
    updateConfigVect("mtype", "0");
  }
  if (I2Smic) {
    // I2S mic and I2S amp can share same I2S channel
    I2Sstd.setPins(micSckPin, micSWsPin, mampSdIo, micSdPin, -1); // BCLK/SCK, LRCLK/WS, SDOUT, SDIN, MCLK
    res = I2Sstd.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
  } else {
    // PDM mic needs separate channel to I2S
    I2Spdm.setPinsPdmRx(micSWsPin, micSdPin);
    res = I2Spdm.begin(I2S_MODE_PDM_RX, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
  }
  return res;
}

static bool setupAmp() {
  bool res = true;
  if (!micUse || !I2Smic) {
    // if not already started by setupMic()
    I2Sstd.setPins(mampBckIo, mampSwsIo, mampSdIo, -1, -1); // BCLK/SCK, LRCLK/WS, SDOUT, SDIN, MCLK
    res = I2Sstd.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
  } // already started by setupMic()
  return res;
}

void closeI2S() {
  I2Sstd.end();
  I2Spdm.end();
}

static void applyMicGain(size_t bytesRead) {
  // change esp mic gain by required factor using integer math
  int samples = bytesRead / sampleWidth;
  int gainSteps = micGain - MIC_GAIN_CENTER;
  if (gainSteps == 0 || samples <= 0) return;

  if (gainSteps > 0) {
    // Cap shift at 4 (16x) instead of 8 (256x) to prevent severe clipping/crackling at high gain settings
    int shift = gainSteps;
    if (shift > 4) shift = 4;

    // Fine-grained +15% linear boost per step above 4
    int extraPct = 100;
    if (gainSteps > 4) {
      int extraSteps = gainSteps - 4;
      if (extraSteps > 6) extraSteps = 6;
      extraPct += extraSteps * 15;
    }

    int32_t mult = (1 << shift);
    for (int i = 0; i < samples; i++) {
      int32_t v = (int32_t)sampleBuffer[i] * mult;
      if (extraPct != 100) {
        v = (v * extraPct) / 100;
      }
      sampleBuffer[i] = (int16_t)constrain(v, SHRT_MIN, SHRT_MAX);
    }
  } else {
    // negative steps -> divide
    int rshift = -gainSteps;
    if (rshift > 8) rshift = 8;
    for (int i = 0; i < samples; i++) {
      sampleBuffer[i] = (int16_t)((int32_t)sampleBuffer[i] >> rshift);
    }
  }
}

// ---- DFR1154 patch: DC blocker + mic diagnostics -------------------------
// PDM mics deliver a DC offset. Multiplying it by the mic gain drives the
// signal into hard clipping, which sounds like constant crackling.
// So remove DC first, then apply gain.
static int32_t dcPrevIn = 0, dcPrevOut = 0;

#ifdef ISCAM
// raw level statistics, logged every MIC_DIAG_MS to the serial log / web log
#define MIC_DIAG_MS 5000
static int32_t dgMin = 32767, dgMax = -32768;
static int64_t dgSum = 0, dgSumSq = 0;
static uint32_t dgSamples = 0, dgReads = 0, dgShort = 0, dgLastLog = 0;
#endif

static void micDiagAndDcBlock(size_t bytesRead) {
  int samples = bytesRead / sampleWidth;
  if (samples <= 0) return;
#ifdef ISCAM
  // statistics on RAW data (before any filtering / gain)
  for (int i = 0; i < samples; i++) {
    int32_t v = sampleBuffer[i];
    if (v < dgMin) dgMin = v;
    if (v > dgMax) dgMax = v;
    dgSum += v;
  }
  dgSamples += samples;
  dgReads++;
  if (bytesRead < sampleBytes) dgShort++;
#endif
  // 1st order high pass, ~20 Hz at 16 kHz: y[n] = x[n] - x[n-1] + 0.995 * y[n-1]
  for (int i = 0; i < samples; i++) {
    int32_t x = sampleBuffer[i];
    int32_t y = x - dcPrevIn + (dcPrevOut * 995) / 1000;
    dcPrevIn = x;
    dcPrevOut = y;
    sampleBuffer[i] = (int16_t)constrain(y, (int32_t)SHRT_MIN, (int32_t)SHRT_MAX);
#ifdef ISCAM
    dgSumSq += (int64_t)sampleBuffer[i] * sampleBuffer[i];
#endif
  }
#ifdef ISCAM
  uint32_t now = millis();
  if (dgLastLog == 0) dgLastLog = now;
  if (now - dgLastLog >= MIC_DIAG_MS && dgSamples) {
    int mean = (int)(dgSum / (int64_t)dgSamples);
    int rms = (int)sqrt((double)dgSumSq / (double)dgSamples);
    LOG_INF("Mic raw: min %d max %d mean(DC) %d | rms after DC removal %d | reads %u, short reads %u | gain step %d",
            (int)dgMin, (int)dgMax, mean, rms, (unsigned)dgReads, (unsigned)dgShort, micGain - MIC_GAIN_CENTER);
    dgMin = 32767; dgMax = -32768; dgSum = 0; dgSumSq = 0;
    dgSamples = 0; dgReads = 0; dgShort = 0;
    dgLastLog = now;
  }
#endif
}

static size_t espMicInput() {
  // read esp mic
  size_t bytesRead = 0;
  if (micUse) {
    bytesRead = I2Smic ? I2Sstd.readBytes((char*)sampleBuffer, sampleBytes) : I2Spdm.readBytes((char*)sampleBuffer, sampleBytes);
    if (bytesRead) {
      micDiagAndDcBlock(bytesRead);
      applyMicGain(bytesRead);
    }
  }
  return bytesRead;
}

size_t updateWavHeader() {
  // update wav header
  uint32_t dataBytes = (uint32_t)totalSamples * (uint32_t)sampleWidth;
  uint32_t wavFileSize = dataBytes ? dataBytes + WAV_HDR_LEN - 8 : 0; // wav file size excluding chunk header
  memcpy(wavHeader+4, &wavFileSize, 4);
  memcpy(wavHeader+24, &SAMPLE_RATE, 4); // sample rate
  uint32_t byteRate = SAMPLE_RATE * sampleWidth; // byte rate (SampleRate * NumChannels * BitsPerSample/8)
  memcpy(wavHeader+28, &byteRate, 4); 
  memcpy(wavHeader+WAV_HDR_LEN-4, &dataBytes, 4); // wav data size
  if (audioBuffer) memcpy(audioBuffer, wavHeader, WAV_HDR_LEN);
  return dataBytes;
}

/*********************************************************************/

#ifdef ISVC

#if !INCLUDE_RTSP
bool rtspAudio = false;
#endif

static size_t micInput() {
  // get input from browser mic or else esp mic
  size_t bytesRead = (micRem) ? wsBufferLen : espMicInput();
  if (bytesRead && micRem) {
    // double buffer browser mic input
    size_t copyLen = bytesRead;
    if (copyLen > MAX_PAYLOAD_LEN) copyLen = MAX_PAYLOAD_LEN;
    memcpy(sampleBuffer, wsBuffer, copyLen);
    wsBufferLen = 0;
    applyMicGain(copyLen);
  } else if (micRem) {
    // Event-driven wait for browser mic data, replacing fixed delay
    if (wsAudioReadySemaphore != NULL) {
      xSemaphoreTake(wsAudioReadySemaphore, pdMS_TO_TICKS(20));
    } else {
      delay(20); // Safe fallback
    }
    // Re-evaluate after wait
    bytesRead = wsBufferLen;
    if (bytesRead) {
      size_t copyLen = bytesRead > MAX_PAYLOAD_LEN ? MAX_PAYLOAD_LEN : bytesRead;
      memcpy(sampleBuffer, wsBuffer, copyLen);
      wsBufferLen = 0;
      applyMicGain(copyLen);
    }
  }
  return bytesRead;
}

void browserMicInput(uint8_t* wsMsg, size_t wsMsgLen) {
  // input from browser mic via websocket
  if (!micRem || wsMsgLen == 0 || wsMsgLen > MAX_PAYLOAD_LEN) return;
  if (wsBufferLen == 0) {
    // copy browser mic input into sampleBuffer for amp
    memcpy(wsBuffer, wsMsg, wsMsgLen);
    wsBufferLen = wsMsgLen;
    // Wake up the audio task waiting for browser mic data
    if (wsAudioReadySemaphore != NULL) {
      // Note: If this function is ever called from an ISR, use xSemaphoreGiveFromISR instead
      xSemaphoreGive(wsAudioReadySemaphore);
    }
  }
}

static void ampOutput(size_t bytesRead = sampleBytes) {
  // output to amplifier, apply required filtering and volume
  applyFilters();
  if (spkrRem) wsAsyncSendBinary((uint8_t*)sampleBuffer, bytesRead); // browser speaker
  else if (ampUse) I2Sstd.write((uint8_t*)sampleBuffer, bytesRead); // esp amp speaker
  if (!audioBytes && audioBuffer) {
    // fill audio buffer to send to RTSP
    memcpy(audioBuffer, sampleBuffer, bytesRead);
    audioBytes = bytesRead;
  }
  displayAudioLed(sampleBuffer[0]);
}

static void passThru() {
  // play buffer from mic direct to amp
  size_t bytesRead = micInput();
  if (bytesRead) ampOutput(bytesRead);
}

static void makeRecording() {
  if (psramFound()) {
    LOG_INF("Recording ...");
    recAudioBytes = WAV_HDR_LEN; // leave space for wave header
    wsBufferLen = 0;
    while (recAudioBytes < psramMax) {
      size_t bytesRead = micInput();
      if (bytesRead) {
        // prevent overflow recAudioBuffer
        size_t remaining = psramMax - recAudioBytes;
        size_t toCopy = bytesRead <= remaining ? bytesRead : remaining;
        memcpy(recAudioBuffer + recAudioBytes, sampleBuffer, toCopy);
        recAudioBytes += toCopy;
        if (toCopy < bytesRead) {
          LOG_WRN("PSRAM full while recording, truncating");
          break;
        }
      }
      if (stopAudio.load(std::memory_order_relaxed)) break;
    } // psram full
    bool stopped = stopAudio.load(std::memory_order_relaxed);
    if (!stopped) wsJsonSend("stopRec", "1");
    totalSamples = (recAudioBytes  - WAV_HDR_LEN) / sampleWidth;
    LOG_INF("%s recording of %d samples", stopped ? "Stopped" : "Finished",  totalSamples);
    stopAudio.store(true, std::memory_order_relaxed);
  } else LOG_WRN("PSRAM needed to record and play");
}

static void playRecording() {
  if (psramFound() && recAudioBuffer) {
    LOG_INF("Playing %d samples, initial volume: %d", totalSamples, ampVol); 
    for (int i = WAV_HDR_LEN; i < totalSamples * sampleWidth; i += sampleBytes) { 
      memcpy(sampleBuffer, recAudioBuffer+i, sampleBytes);
      ampOutput();
      if (stopAudio.load(std::memory_order_relaxed)) break;
    }
    bool stopped = stopAudio.load(std::memory_order_relaxed);
    if (!stopped) wsJsonSend("stopPlay", "1");
    LOG_INF("%s playing of %d samples", stopped ? "Stopped" : "Finished", totalSamples);
    stopAudio.store(true, std::memory_order_relaxed);
  } else LOG_WRN("PSRAM needed to record and play");
}

static void VCactions() {
  // action user request
  stopAudio.store(false, std::memory_order_relaxed);
  closeI2S();
  prepAudio();
  setupFilters();

  // enum audioAction defined in appGlobals.h
  switch (THIS_ACTION.load(std::memory_order_relaxed)) {
    case RECORD_ACTION:
      if (micRem) wsAsyncSendText("#M1");
      if (micUse || micRem) makeRecording();
    break;
    case PLAY_ACTION:
      // continues till stopped
      if (ampUse || spkrRem || rtspAudio) playRecording(); // play previous recording
    break;
    case PASS_ACTION:
      if (ampUse || spkrRem || rtspAudio) {
        if (micRem) wsAsyncSendText("#M1");
        LOG_INF("Passthru started");
        wsBufferLen = 0;
        while (!stopAudio.load(std::memory_order_relaxed)) passThru();
        LOG_INF("Passthru stopped"); 
      }
    break;
    default: 
    break;
  }
  displayAudioLed(0);
  xSemaphoreGive(audioSemaphore);
}

#endif

/*****************************************************************/

#ifdef ISCAM

static void applyVolumeSamples(int16_t* buf, size_t sampleCount) {
  if (!buf || sampleCount == 0) return;
  int8_t adjVol = ampVol * 2; // use web page setting
  if (adjVol) {
    // 6 is unity (midpoint of web slider)
    adjVol = adjVol > 5 ? adjVol - 5 : adjVol - 7;
    for (size_t i = 0; i < sampleCount; i++) {
      buf[i] = adjVol < 0
                 ? (int16_t)(buf[i] / abs(adjVol))
                 : (int16_t)constrain((int32_t)buf[i] * adjVol, SHRT_MIN, SHRT_MAX);
    }
  }
}

// ---- Browser mic (push-to-talk) -> ESP amp: jitter buffer ----
// The websocket frames arrive unevenly over WiFi (camera streaming, SD writes), while the I2S DMA only holds
// ~90 ms. Without a buffer every late frame gives a gap. So frames are queued in a ring buffer and a separate
// task starts playing once a small pre-buffer has been collected. The queue is always played to the end,
// even if the browser mic is switched off straight after the last frame.
#include "freertos/ringbuf.h"
#define PTT_RING_BYTES (24 * 1024)      // ~750 ms at 16 kHz, mono, 16 bit
#define PTT_PREBUFFER_BYTES (6 * 1024)  // ~190 ms collected before playback starts
#define PTT_CHUNK_BYTES 1024            // written to I2S at a time (even number)
static RingbufHandle_t pttRing = NULL;
static TaskHandle_t pttPlayHandle = NULL;
static std::atomic<size_t> pttQueued{0};
static std::atomic<uint32_t> pttLastRx{0};
static int16_t* pttPlayBuf = NULL;

static void pttOutput(int16_t* buf, size_t byteLen) {
  // buf is private to the play task, so volume can be applied in place
  applyVolumeSamples(buf, byteLen / sizeof(int16_t));
  if (ampUse) I2Sstd.write((uint8_t*)buf, byteLen);
  if (spkrRem) wsAsyncSendBinary((uint8_t*)buf, byteLen);
  displayAudioLed(buf[0]);
}

static void pttPlayTask(void* parameter) {
  bool playing = false;
  while (true) {
    if (!playing) {
      size_t queued = pttQueued.load();
      // short clip or end of clip: nothing more arriving, so play what is there
      bool tailOnly = queued > 0 && (uint32_t)(millis() - pttLastRx.load()) > 120;
      if (queued >= PTT_PREBUFFER_BYTES || tailOnly) playing = true;
      else {
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }
    }
    size_t itemSize = 0;
    uint8_t* item = (uint8_t*)xRingbufferReceiveUpTo(pttRing, &itemSize, pdMS_TO_TICKS(100), PTT_CHUNK_BYTES);
    if (item == NULL) {
      playing = false; // buffer ran dry, collect again before resuming
      continue;
    }
    itemSize &= ~(size_t)1; // whole 16 bit samples only
    memcpy(pttPlayBuf, item, itemSize);
    vRingbufferReturnItem(pttRing, item);
    pttQueued.fetch_sub(itemSize);
    if (itemSize) pttOutput(pttPlayBuf, itemSize);
  }
  vTaskDelete(NULL);
}

void browserMicInput(uint8_t* wsMsg, size_t wsMsgLen) {
  // input from browser mic via websocket, queue for esp amp
  if (!micRem || wsMsgLen < sizeof(int16_t) || wsMsgLen > MAX_PAYLOAD_LEN) return;
  if (!ampUse && !spkrRem) return;
  if (pttRing == NULL) {
    heapPoint("PTT-Puffer vor Anlegen");
    // v1.1.22: Ringpuffer (24 KB) zuerst im PSRAM, internes RAM nur als Rueckfall
    if (psramFound()) pttRing = xRingbufferCreateWithCaps(PTT_RING_BYTES, RINGBUF_TYPE_BYTEBUF, MALLOC_CAP_SPIRAM);
    if (pttRing == NULL) pttRing = xRingbufferCreate(PTT_RING_BYTES, RINGBUF_TYPE_BYTEBUF);
    // Playback staging buffer is CPU-copied and is not an I2S DMA buffer.
    // Prefer PSRAM so talk-back does not consume scarce internal DRAM.
    pttPlayBuf = psramFound() ? (int16_t*)ps_malloc(PTT_CHUNK_BYTES) : NULL;
    if (pttPlayBuf == NULL) pttPlayBuf = (int16_t*)malloc(PTT_CHUNK_BYTES);
    heapPoint("PTT-Puffer nach Anlegen");
  }
  if (pttRing == NULL || pttPlayBuf == NULL) return;
  if (pttPlayHandle == NULL) {
    xTaskCreatePinnedToCoreWithCaps(pttPlayTask, "pttPlayTask", AUDIO_STACK_SIZE, NULL, AUDIO_PRI + 1, &pttPlayHandle, 0, STACK_MEM);
  }
  wsMsgLen &= ~(size_t)1;
  pttQueued.fetch_add(wsMsgLen); // count before sending so the player never sees more than was counted
  if (xRingbufferSend(pttRing, wsMsg, wsMsgLen, pdMS_TO_TICKS(50)) == pdTRUE) pttLastRx.store(millis());
  else {
    pttQueued.fetch_sub(wsMsgLen);
    LOG_WRN("Talk buffer full, audio frame dropped");
  }
}

void startAudioRecord(uint32_t silenceMs) {
  // called from openAvi() in mjpeg2sd.cpp
  // start audio recording and write recorded audio to SD card as WAV file 
  // combined into AVI file as PCM channel on FTP upload or browser download
  // so can be read by media players
  if (micUse && micGain) {
      wavFile = STORAGE.open(WAVTEMP, FILE_WRITE);
      wavFile.write(wavHeader, WAV_HDR_LEN); 
      totalSamples = 0;
      if (silenceMs) {
        // v1.1.20: Vorlauf im Video, Ton davor als Stille, damit Bild und Ton zueinander passen
        // geschrieben bevor micRecording gesetzt wird, damit camActions() nicht gleichzeitig in die Datei schreibt
        uint8_t zeros[256] = {0};
        uint32_t samples = (uint32_t)(((uint64_t)SAMPLE_RATE * silenceMs) / 1000);
        uint32_t left = samples * sampleWidth;
        while (left) {
          size_t n = left > sizeof(zeros) ? sizeof(zeros) : left;
          wavFile.write(zeros, n);
          left -= n;
        }
        totalSamples = samples;
      }
      micRecording = true;
  } else {
    micRecording = false;
    LOG_WRN("No ESP mic defined or mic is off");
  }
}

void finishAudioRecord(bool isValid) {
  // called from closeAvi() in mjpeg2sd.cpp
  if (micRecording) {
    // finish a recording and save if valid
    micRecording = false; 
    if (isValid) {
      size_t dataBytes = updateWavHeader();
      wavFile.seek(0, SeekSet); // start of file
      wavFile.write(wavHeader, WAV_HDR_LEN); // overwrite default header
      wavFile.close();  
      LOG_INF("Captured %d audio samples with gain factor %i", totalSamples, micGain - MIC_GAIN_CENTER);
      LOG_INF("Saved %s to SD for %s", fmtSize(dataBytes + WAV_HDR_LEN), WAVTEMP);
    }
  }
}

static void camActions() {
  // apply esp mic input to required outputs
  while (true) {
    size_t bytesRead = 0;
    if (micRecording || !audioBytes || spkrRem) {
      bytesRead = espMicInput(); // load sampleBuffer
    }
    
    if (bytesRead) {
      if (micRecording) {
        // record mic input to SD
        wavFile.write((uint8_t*)sampleBuffer, bytesRead);
        totalSamples += bytesRead / sampleWidth; 
      }
      if (!audioBytes && audioBuffer) {
        // fill audioBuffer to send to NVR
        memcpy(audioBuffer, sampleBuffer, bytesRead);
        audioBytes = bytesRead;
        // Signal audioStream (in streamServer.cpp) that data is ready
        if (audioReadySemaphore != NULL) {
          xSemaphoreGive(audioReadySemaphore);
        }
      }
      // intercom esp mic to browser speaker
      if (spkrRem) wsAsyncSendBinary((uint8_t*)sampleBuffer, bytesRead);
    } else {
      // Minimal yield to prevent WDT reset and CPU starvation if I2S returns 0
      // Preferred over arbitrary delay(20) to reduce jitter
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }
}

#endif

/************************************************************************/

void setI2Schan(int whichChan) {
  // set I2S port for microphone, amp is opposite
  if (whichChan) {
    MIC_CHAN = I2S_NUM_1;
    AMP_CHAN = I2S_NUM_0;
  } else {
    MIC_CHAN = I2S_NUM_0;
    AMP_CHAN = I2S_NUM_1;
  }
}

static void predefPins() {
char audPin[3];
#if defined(I2S_SD)
  sprintf(audPin, "%d", I2S_SD);
  updateStatus("micSdPin", audPin);
  sprintf(audPin, "%d", I2S_WS);
  updateStatus("micSWsPin", audPin);
  sprintf(audPin, "%d", I2S_SCK);
  updateStatus("micSckPin", audPin);
#endif
#if defined(I2S_BCLK)
  sprintf(audPin, "%d", I2S_BCLK);
  updateStatus("mampBckIo", audPin);
  sprintf(audPin, "%d", I2S_LRCLK);
  updateStatus("mampSwsIo", audPin);
  sprintf(audPin, "%d", I2S_DIN);
  updateStatus("mampSdIo", audPin);
#endif

  I2Smic = micSckPin == -1 ? false : true;

#ifdef CONFIG_IDF_TARGET_ESP32S3
  MIC_CHAN = I2S_NUM_0;
#endif
}

static void audioTask(void* parameter) {
  // loops to service each requirement for audio processing
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#ifdef ISCAM
    camActions(); // runs constantly
#endif
#ifdef ISVC
    VCactions(); // runs once
#endif
  }
  vTaskDelete(NULL);
}

void prepAudio() {
  heapPoint("prepAudio Anfang");
  // VC uses audio task for all activities
  // Cam uses audio task for microphone and intercom task for amplifier
#ifdef ISCAM
  predefPins();
#endif
  if (MIC_CHAN == I2S_NUM_1 && !I2Smic) LOG_WRN("Only I2S devices supported on I2S_NUM_1");
  else {
    if (micSdPin <= 0) LOG_WRN("Microphone pins not defined");
    else {
      micUse = setupMic(); 
      if (micUse) LOG_INF("Sound capture is available using %s mic on I2S%i with gain %d", micLabels[I2Smic], MIC_CHAN, micGain);
      else LOG_WRN("Unable to start ESP mic");
    }
    if (mampSdIo <= 0) LOG_WRN("Amplifier pins not defined");
    else {
      ampUse = setupAmp();
      if (ampUse) LOG_INF("Speaker output is available using I2S amp on I2S%i with vol %d", AMP_CHAN, ampVol);
      else LOG_WRN("Unable to start ESP amp");
    }
  }

  if (sampleBuffer == NULL) sampleBuffer = (int16_t*)malloc(sampleBytes);
  // Browser audio is copied into sampleBuffer before I2S playback; this
  // staging buffer does not need to occupy internal DRAM.
  if (wsBuffer == NULL) wsBuffer = psramFound() ? (uint8_t*)ps_malloc(MAX_PAYLOAD_LEN) : NULL;
  if (wsBuffer == NULL) wsBuffer = (uint8_t*)malloc(MAX_PAYLOAD_LEN);
  if (audioBuffer == NULL && psramFound()) audioBuffer = (uint8_t*)ps_malloc(sampleBytes);
#ifdef ISVC
  if (recAudioBuffer == NULL && psramFound()) recAudioBuffer = (uint8_t*)ps_malloc(psramMax + (sizeof(int16_t) * DMA_BUFF_LEN));
  // VC can still use audio task without esp mic or amp
  if (!micUse && !ampUse) LOG_WRN("Only browser mic and speaker can be used");
#endif
#ifdef ISCAM
  wsBufferLen = 0;
  // Audio task only needed for esp microphone
  if (!micUse) return;
#endif

  // Initialize event-driven wait semaphores
  if (wsAudioReadySemaphore == NULL) {
    wsAudioReadySemaphore = xSemaphoreCreateBinary();
  }
  // Note: audioReadySemaphore is defined globally above to share with streamServer.cpp
  
#ifdef ISCAM
  // DFR1154 patch: the camera build converts RGB565 to JPEG in software on core 1 (captureTask, prio 6).
  // The I2S DMA buffer only holds ~90 ms, so the audio task is pinned to core 0 with a higher priority
  // to stop it being starved (starvation = lost DMA data = crackling).
  if (audioHandle == NULL) xTaskCreatePinnedToCoreWithCaps(audioTask, "audioTask", AUDIO_STACK_SIZE, NULL, AUDIO_PRI + 2, &audioHandle, 0, STACK_MEM);
#else
  if (audioHandle == NULL) xTaskCreateWithCaps(audioTask, "audioTask", AUDIO_STACK_SIZE, NULL, AUDIO_PRI, &audioHandle, STACK_MEM);
#endif
#ifdef ISCAM
  xTaskNotifyGive(audioHandle);
#endif
  heapPoint("prepAudio Ende");
  debugMemory("prepAudio");
}

#endif
