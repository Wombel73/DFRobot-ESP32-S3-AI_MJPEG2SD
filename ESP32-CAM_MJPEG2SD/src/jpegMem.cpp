// Speicherverwaltung fuer die Bibliothek esp_new_jpeg (v1.1.24)
//
// Die Bibliothek legt ihre Puffer ueber sechs Funktionen an (jpeg_calloc*, jpeg_free*). Die Varianten "_inner"
// versuchen zuerst den INTERNEN RAM (schnell, aber knapp) und weichen nur bei Misserfolg auf PSRAM aus; die Varianten
// ohne "_inner" nehmen zuerst PSRAM. Der Encoder benutzt fuer seine Arbeitspuffer die "_inner"-Varianten und belegt
// dadurch rund 85 KB internen RAM.
// Hier sind alle sechs Funktionen selbst definiert. Der Linker nimmt dann diese Fassung und die der Bibliothek wird
// nicht mehr eingebunden. Mit dem Schalter "Encoder memory" (jpgEncMem) laesst sich festlegen, welche Puffer im PSRAM liegen:
//   0 = wie die Bibliothek (Standard), 1 = grosse Puffer (ab 4 KB) im PSRAM. (Modus 2 'alles im PSRAM' wurde in v1.1.27 entfernt, er war nicht schneller.)
// Ausserdem wird mitgeschrieben, wo jeder Puffer gelandet ist (Log nach dem Oeffnen des Encoders).

#include "appGlobals.h"
#if USE_NEW_JPG_CAM
#include "esp_heap_caps.h"

int jpgEncMem = 0;

#define MEM_REC_MAX 48
struct MemRec { uint32_t size; uint8_t where; }; // where: 1 intern, 2 PSRAM, 0 fehlgeschlagen
static MemRec recs[MEM_REC_MAX];
static volatile uint32_t recCnt = 0;
static uint32_t recShown = 0;

static inline bool inPsram(const void* p) {
  // Adressbereich des externen RAM beim ESP32-S3
  return (uintptr_t)p >= 0x3C000000UL && (uintptr_t)p < 0x3E000000UL;
}

static void record(size_t size, const void* p) {
  uint32_t i = __atomic_fetch_add(&recCnt, 1, __ATOMIC_RELAXED);
  if (i < MEM_REC_MAX) {
    recs[i].size = (uint32_t)size;
    recs[i].where = !p ? 0 : (inPsram(p) ? 2 : 1);
  }
}

static const uint32_t CAP_INT = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
static const uint32_t CAP_PS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

static void* allocPrefer(size_t n, size_t size, int align, bool psFirst) {
  const uint32_t c1 = psFirst ? CAP_PS : CAP_INT;
  const uint32_t c2 = psFirst ? CAP_INT : CAP_PS;
  void* p = align > 0 ? heap_caps_aligned_calloc(align, n, size, c1) : heap_caps_calloc(n, size, c1);
  if (!p) p = align > 0 ? heap_caps_aligned_calloc(align, n, size, c2) : heap_caps_calloc(n, size, c2);
  record(n * size, p);
  return p;
}

static inline bool innerToPsram(size_t size) {
  if (jpgEncMem == 1) return size >= 4096;
  return false; // Bibliothek: intern zuerst
}

extern "C" {
// Namen und Parameter wie in der Bibliothek (esp_jpeg_common.h bzw. aus dem Maschinencode abgelesen)
void* jpeg_calloc_inner(size_t size) { return allocPrefer(1, size, 0, innerToPsram(size)); }
void* jpeg_calloc_align_inner(size_t size, int aligned) { return allocPrefer(1, size, aligned, innerToPsram(size)); }
void* jpeg_calloc(size_t n, size_t size) { return allocPrefer(n, size, 0, true); }
void* jpeg_calloc_align(size_t size, int aligned) { return allocPrefer(1, size, aligned, true); }
void jpeg_free(void* data) { heap_caps_free(data); }
void jpeg_free_align(void* data) { heap_caps_free(data); }
}

void jpegMemRecStart() {
  recCnt = 0;
  recShown = 0;
}

void jpegMemReport(const char* tag) {
  // fasst die seit dem letzten Aufruf angelegten Puffer zusammen: Summe intern / PSRAM und Einzelliste
  uint32_t cnt = recCnt;
  if (cnt > MEM_REC_MAX) cnt = MEM_REC_MAX;
  if (cnt <= recShown) return;
  uint32_t sumInt = 0, sumPs = 0, fail = 0;
  for (uint32_t i = recShown; i < cnt; i++) {
    if (recs[i].where == 1) sumInt += recs[i].size;
    else if (recs[i].where == 2) sumPs += recs[i].size;
    else fail++;
  }
  LOG_INF("Encoder-Puffer (%s, Modus %d): %u neu, intern %u Bytes, PSRAM %u Bytes, fehlgeschlagen %u",
    tag, jpgEncMem, (unsigned)(cnt - recShown), (unsigned)sumInt, (unsigned)sumPs, (unsigned)fail);
  char line[160];
  size_t n = 0;
  line[0] = 0;
  for (uint32_t i = recShown; i < cnt; i++) {
    n += snprintf(line + n, sizeof(line) - n, "%u%s ", (unsigned)recs[i].size, recs[i].where == 2 ? "P" : (recs[i].where == 1 ? "I" : "X"));
    if (n > sizeof(line) - 24 || i == cnt - 1) {
      LOG_INF("Encoder-Puffer: %s", line);
      n = 0;
      line[0] = 0;
    }
  }
  recShown = cnt;
}
#endif
