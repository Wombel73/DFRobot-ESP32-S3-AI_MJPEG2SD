// CPU-Messung (Testbuild): schreibt alle 10 s eine Zeile ins Log mit
// - Software-JPEG: Bilder pro Sekunde, mittlere und maximale Dauer in ms
// - Auslastung beider Kerne (ueber Idle-Zaehler, relativ zur ruhigsten Messung seit dem Start)
// - freier Heap/PSRAM und WLAN-Signal (RSSI)
// Dient nur zur Diagnose und aendert nichts am Verhalten.

#include "appGlobals.h"
#include "esp_timer.h"
#include "esp_freertos_hooks.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"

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


// v1.1.9: einmalige Auflistung aller Tasks (Kern, Prioritaet, Stack-Reserve, Stack im internen RAM oder PSRAM),
// um die Verbraucher des knappen internen RAMs zu finden. Je Task eine Logzeile.
void heapPoint(const char* tag) {
  LOG_INF("HEAP-Punkt %s: intern frei %u, groesster Block %u, Minimum seit Start %u",
    tag,
    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

static void logTasks() {
  UBaseType_t cnt = uxTaskGetNumberOfTasks();
  TaskStatus_t* st = (TaskStatus_t*)ps_malloc(sizeof(TaskStatus_t) * (cnt + 4));
  if (st == NULL) return;
  cnt = uxTaskGetSystemState(st, cnt + 4, NULL);
  uint32_t internalStacks = 0;
  LOG_INF("TASKS: %u Tasks (Name | Kern | Prio | Stack-Reserve min Bytes | Stack-Lage)", (unsigned)cnt);
  for (UBaseType_t i = 0; i < cnt; i++) {
    bool ext = esp_ptr_external_ram(st[i].pxStackBase);
    int core = (int)st[i].xCoreID; // 2 oder 0x7FFFFFFF = nicht festgelegt
    LOG_INF("TASK %s | Kern %d | Prio %u | frei %u | %s", st[i].pcTaskName, core > 1 ? -1 : core,
      (unsigned)st[i].uxCurrentPriority, (unsigned)st[i].usStackHighWaterMark, ext ? "PSRAM" : "intern");
    if (!ext) internalStacks++;
  }
  LOG_INF("TASKS: %u davon mit Stack im internen RAM", (unsigned)internalStacks);
  free(st);
}

static void cpuStatsTask(void*) {
  uint32_t cycle = 0;
  uint32_t maxIdle[2] = {1, 1};
  uint32_t lastIdle[2] = {idleCnt[0], idleCnt[1]};
  for (;;) {
    // v1.1.14: alle 500 ms den freien internen Heap pruefen, damit der Tiefstwert je Intervall im Log steht
    uint32_t intervalMin = 0xFFFFFFFF;
    for (uint32_t t = 0; t < CPU_STATS_MS; t += 500) {
      vTaskDelay(pdMS_TO_TICKS(500));
      const uint32_t f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (f < intervalMin) intervalMin = f;
    }
    cycle++;
    uint32_t d[2], load[2];
    for (int c = 0; c < 2; c++) {
      uint32_t now = idleCnt[c];
      d[c] = now - lastIdle[c];
      lastIdle[c] = now;
      if (d[c] > maxIdle[c]) maxIdle[c] = d[c];
      load[c] = 100 - (uint32_t)(((uint64_t)d[c] * 100) / maxIdle[c]);
    }
    uint32_t n = jpgCount, sum = jpgSumUs, mx = jpgMaxUs;
    // v1.1.19: Last Kern 1 aus der Kodierzeit (Bilder x mittlere Zeit) statt aus dem Leerlaufzaehler, der bei Aufnahme falsche 0 % lieferte
    load[1] = sum / (CPU_STATS_MS * 10);
    if (load[1] > 100) load[1] = 100;
    uint32_t cn = convCount, cs = convSumUs;
    jpgCount = 0; jpgSumUs = 0; jpgMaxUs = 0; convCount = 0; convSumUs = 0;
    int rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
    // zwei Zeilen, weil LOG_INF maximal 8 Argumente erlaubt
    LOG_INF("CPU-Messung: JPEG %.1f Bilder/s, mittel %u ms, max %u ms | Last Kern0 %u%% Kern1 %u%% | Nacht %s | davon Grau-Umrechnung %u ms",
      n / (CPU_STATS_MS / 1000.0f), (unsigned)(n ? (sum / n) / 1000 : 0), (unsigned)(mx / 1000), (unsigned)load[0], (unsigned)load[1],
      nightTime ? "ja" : "nein", (unsigned)(cn ? (cs / cn) / 1000 : 0));
    const uint32_t internalFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t internalLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t internalMin = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t psramLargest = psramFound() ? heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : 0;
    LOG_INF("RAM intern: frei %u, groesster Block %u, Minimum seit Start %u Bytes, Tiefstwert im Intervall %u",
      (unsigned)internalFree, (unsigned)internalLargest, (unsigned)internalMin, (unsigned)intervalMin);
    LOG_INF("RAM extern: PSRAM frei %u, groesster Block %u | RSSI %d dBm",
      (unsigned)ESP.getFreePsram(), (unsigned)psramLargest, rssi);
    if (cycle == 3 || cycle == 18) logTasks(); // nach 30 s und nach 3 Minuten
  }
}

void cpuStatsStart() {
  esp_register_freertos_idle_hook_for_cpu(idleHook0, 0);
  esp_register_freertos_idle_hook_for_cpu(idleHook1, 1);
  // The diagnostics task does no DMA or time-critical work. Put its 4 KB
  // stack in PSRAM on ESP32-S3 to preserve scarce internal DRAM.
  BaseType_t created = xTaskCreateWithCaps(cpuStatsTask, "cpuStats", 4096, NULL, 1, NULL, STACK_MEM);
  if (created != pdPASS) {
    // Keep diagnostics available if PSRAM task-stack allocation fails.
    xTaskCreate(cpuStatsTask, "cpuStats", 4096, NULL, 1, NULL);
  }
}
