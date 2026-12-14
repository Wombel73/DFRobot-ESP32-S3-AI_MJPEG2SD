// SD-Ueberwachung: erkennt, wenn die SD-Karte im Betrieb nicht mehr erreichbar ist, und startet das Board neu.
//
// Alle 30 s wird eine kleine Datei geschrieben (mit fsync, damit wirklich auf die Karte zugegriffen wird)
// und wieder gelesen. Nach 3 Fehlern in Folge erfolgt ein Neustart. Haengt ein Zugriff ganz, loest ein
// Timer nach ca. 2 Minuten den Neustart aus. Nach SD_MAX_RESTARTS Neustarts ohne stabile Phase wird nur
// noch gewarnt, damit keine Neustartschleife entsteht.
// Nach einem solchen Neustart wird die Karte weder formatiert noch /data geloescht.

#include "appGlobals.h"
#include <errno.h>
#include <unistd.h>

#define SD_CHECK_MS 30000       // Pruefintervall
#define SD_RETRY_MS 10000       // Intervall nach einem Fehler
#define SD_MAX_FAILS 3          // Fehler in Folge bis zum Neustart
#define SD_MAX_RESTARTS 3       // Neustarts in Folge
#define SD_STABLE_CHECKS 20     // fehlerfreie Pruefungen (ca. 10 min), dann Zaehler zuruecksetzen
#define SD_HANG_TICKS 12        // x 10 s ohne Rueckmeldung = Zugriff haengt
#define SD_MAGIC 0x5D0C4EC1
#define SD_CHECK_FILE "/sdcard" DATA_DIR "/sdcheck.txt"

// ueberlebt einen Software-Neustart, nach Stromausfall zufaellig -> Magic pruefen
static RTC_NOINIT_ATTR uint32_t sdMagic;
static RTC_NOINIT_ATTR uint32_t sdRestarts;
static RTC_NOINIT_ATTR char sdReason[48];

static volatile uint32_t hangTicks = 0;

static void initState() {
  if (sdMagic != SD_MAGIC || esp_reset_reason() == ESP_RST_POWERON) {
    sdMagic = SD_MAGIC;
    sdRestarts = 0;
    sdReason[0] = 0;
  }
}

bool sdRecoveryBoot() {
  // true, solange nach einem Neustart durch die Ueberwachung noch keine stabile Phase erreicht wurde
  initState();
  return sdRestarts > 0;
}

void sdRestart(const char* reason) {
  // Neustart ohne weitere SD-Zugriffe, da diese haengen koennen
  initState();
  if (sdRestarts >= SD_MAX_RESTARTS) return;
  sdRestarts = sdRestarts + 1;
  snprintf(sdReason, sizeof(sdReason), "%s", reason);
  Serial.printf("SD-Ueberwachung: Neustart %u/%u (%s)\n", (unsigned)sdRestarts, SD_MAX_RESTARTS, reason);
  Serial.flush();
  delay(200);
  esp_restart();
}

static bool sdAccessOk(int& err) {
  // Testdatei schreiben, auf die Karte zwingen und zuruecklesen
  char out[16], in[16] = {0};
  int len = snprintf(out, sizeof(out), "%lu", (unsigned long)millis());
  errno = 0;
  FILE* f = fopen(SD_CHECK_FILE, "w");
  bool ok = f != NULL;
  if (ok) {
    ok = fwrite(out, 1, len, f) == (size_t)len && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = (fclose(f) == 0) && ok;
  }
  if (ok) {
    f = fopen(SD_CHECK_FILE, "r");
    ok = f != NULL;
    if (ok) {
      ok = fread(in, 1, len, f) == (size_t)len && !memcmp(in, out, len);
      fclose(f);
    }
  }
  err = errno;
  return ok || err == ENOSPC; // volle Karte ist kein Ausfall
}

static void hangTimer(void* arg) {
  if (++hangTicks >= SD_HANG_TICKS) {
    hangTicks = 0;
    sdRestart("SD-Zugriff haengt");
  }
}

static void sdMonitorTask(void* parameter) {
  int fails = 0, good = 0;
  uint32_t waitMs = SD_CHECK_MS;
  while (true) {
    for (uint32_t t = 0; t < waitMs; t += 1000) {
      delay(1000);
      hangTicks = 0; // Warten ist kein Haenger
    }
    int err = 0;
    bool ok = sdAccessOk(err);
    hangTicks = 0;
    if (ok) {
      if (fails) LOG_INF("SD-Karte wieder erreichbar");
      fails = 0;
      waitMs = SD_CHECK_MS;
      if (sdRestarts && ++good >= SD_STABLE_CHECKS) sdRestarts = 0;
    } else {
      good = 0;
      fails++;
      waitMs = SD_RETRY_MS;
      // nur seriell: das Schreiben ins SD-Log koennte selbst haengen
      Serial.printf("SD-Ueberwachung: Zugriff fehlgeschlagen %d/%d, errno %d %s\n", fails, SD_MAX_FAILS, err, strerror(err));
      if (fails >= SD_MAX_FAILS) {
        char reason[48];
        snprintf(reason, sizeof(reason), "Zugriff fehlgeschlagen, errno %d", err);
        sdRestart(reason);
        // hierher nur, wenn die maximale Anzahl Neustarts erreicht ist
        LOG_WRN("SD-Karte nicht erreichbar, keine weiteren Neustarts - Karte pruefen");
        fails = 0;
        waitMs = 10 * SD_CHECK_MS;
      }
    }
  }
}

void sdMonitorStart() {
  initState();
  if (sdRestarts) LOG_WRN("Neustart durch SD-Ueberwachung (%u/%u): %s", (unsigned)sdRestarts, SD_MAX_RESTARTS, sdReason);
  static bool running = false;
  if (running) return;
  running = true;
  xTaskCreate(&sdMonitorTask, "sdMonitorTask", 1024 * 6, NULL, 2, NULL);
  static esp_timer_handle_t timer;
  esp_timer_create_args_t args = {};
  args.callback = &hangTimer;
  args.name = "sdHang";
  args.skip_unhandled_events = true;
  if (esp_timer_create(&args, &timer) == ESP_OK) esp_timer_start_periodic(timer, 10 * 1000000ULL);
}
