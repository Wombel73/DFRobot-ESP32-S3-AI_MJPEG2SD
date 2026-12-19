// CPU-Messung (Testbuild): schreibt alle 10 s eine Zeile ins Log mit
// - Software-JPEG: Bilder pro Sekunde, mittlere und maximale Dauer in ms
// - Auslastung beider Kerne (ueber Idle-Zaehler, relativ zur ruhigsten Messung seit dem Start)
// - freier Heap/PSRAM und WLAN-Signal (RSSI)
// Dient nur zur Diagnose und aendert nichts am Verhalten.

#include "appGlobals.h"
#include "esp_timer.h"
#include "esp_freertos_hooks.h"

#define CPU_STATS_MS 10000

static volatile uint32_t idleCnt[2] = {0, 0};
static volatile uint32_t jpgCount = 0;
static volatile uint32_t jpgSumUs = 0;
static volatile uint32_t jpgMaxUs = 0;
static volatile uint32_t convCount = 0;
static volatile uint32_t convSumUs = 0;

static bool idleHook0() { idleCnt[0]++; return true; }
static bool idleHook1() { idleCnt[1]++; return true; }

// wird aus der JPEG-Umwandlung (mjpeg2sd.cpp) aufgerufen
void cpuJpegSample(int64_t us) {
  if (us < 0) return;
  jpgCount++;
  jpgSumUs += (uint32_t)us;
  if ((uint32_t)us > jpgMaxUs) jpgMaxUs = (uint32_t)us;
}

// Dauer der Grau-Umrechnung (nur nachts)
void cpuConvSample(int64_t us) {
  if (us < 0) return;
  convCount++;
  convSumUs += (uint32_t)us;
}

static void cpuStatsTask(void*) {
  uint32_t maxIdle[2] = {1, 1};
  uint32_t lastIdle[2] = {idleCnt[0], idleCnt[1]};
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(CPU_STATS_MS));
    uint32_t d[2], load[2];
    for (int c = 0; c < 2; c++) {
      uint32_t now = idleCnt[c];
      d[c] = now - lastIdle[c];
      lastIdle[c] = now;
      if (d[c] > maxIdle[c]) maxIdle[c] = d[c];
      load[c] = 100 - (uint32_t)(((uint64_t)d[c] * 100) / maxIdle[c]);
    }
    uint32_t n = jpgCount, sum = jpgSumUs, mx = jpgMaxUs;
    uint32_t cn = convCount, cs = convSumUs;
    jpgCount = 0; jpgSumUs = 0; jpgMaxUs = 0; convCount = 0; convSumUs = 0;
    int rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
    // zwei Zeilen, weil LOG_INF maximal 8 Argumente erlaubt
    LOG_INF("CPU-Messung: JPEG %.1f Bilder/s, mittel %u ms, max %u ms | Last Kern0 %u%% Kern1 %u%% | Nacht %s | davon Grau-Umrechnung %u ms",
      n / (CPU_STATS_MS / 1000.0f), (unsigned)(n ? (sum / n) / 1000 : 0), (unsigned)(mx / 1000), (unsigned)load[0], (unsigned)load[1],
      nightTime ? "ja" : "nein", (unsigned)(cn ? (cs / cn) / 1000 : 0));
    LOG_INF("CPU-Messung: Heap frei %u, PSRAM frei %u, RSSI %d dBm",
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(), rssi);
  }
}

void cpuStatsStart() {
  esp_register_freertos_idle_hook_for_cpu(idleHook0, 0);
  esp_register_freertos_idle_hook_for_cpu(idleHook1, 1);
  xTaskCreate(cpuStatsTask, "cpuStats", 4096, NULL, 1, NULL);
}
