#include "sertrace.h"
#include <Preferences.h>
#include "config.h"
#include "dbglog.h"

static uint8_t* ring = nullptr;
static uint32_t ringSize = 0;
static uint32_t total = 0;        // octets recus depuis le demarrage
static uint32_t start = 0;        // position effacee (bouton "Effacer")
static volatile uint32_t ovf = 0; // debordements du tampon UART (octets perdus avant d'arriver dans ring)
static SemaphoreHandle_t mx = nullptr;

static bool cOn = true, cInv = false, isOpen = false;
static uint32_t cBaud = SER_BAUD;
static int cRx = SER_RX_PIN, cTx = SER_TX_PIN;

// GPIO utilisables sur l'ESP32-S3 N16R8 : on exclut le bouton BOOT (0), les strapping (3, 45, 46),
// l'USB natif (19, 20), la flash et la PSRAM octale (26-37) et la console UART0 (43, 44).
static bool pinOk(int p) {
  if (p < 0 || p > 48) return false;
  if (p == 0 || p == 3 || p == 19 || p == 20 || (p >= 22 && p <= 37) || p == 43 || p == 44 || p == 45 || p == 46) return false;
  return true;
}

static void lock()   { xSemaphoreTake(mx, portMAX_DELAY); }
static void unlock() { xSemaphoreGive(mx); }

static void onErr(hardwareSerial_error_t e) {
  if (e == UART_BUFFER_FULL_ERROR || e == UART_FIFO_OVF_ERROR) ovf++;
}

static void openUart() {           // appele sous verrou
  if (isOpen) { Serial1.end(); isOpen = false; }
  if (!cOn || !pinOk(cRx)) return;
  Serial1.setRxBufferSize(SER_UART_RXBUF);
  Serial1.begin(cBaud, SERIAL_8N1, cRx, pinOk(cTx) ? cTx : -1, cInv);
  Serial1.onReceiveError(onErr);
  isOpen = true;
  dbg("Traceur serie : RX GPIO%d, TX %s, %lu bauds%s", cRx, pinOk(cTx) ? String(cTx).c_str() : "-", (unsigned long)cBaud, cInv ? ", inverse" : "");
}

// Tache de lecture dediee : vide l'UART toutes les 2 ms, independamment du Wi-Fi / WebSocket
// (un envoi WebSocket lent ne doit pas faire deborder l'UART pendant un gros dump).
static void rxTask(void*) {
  for (;;) { serPoll(); vTaskDelay(pdMS_TO_TICKS(2)); }
}

void serBegin() {
  mx = xSemaphoreCreateMutex();
  // le plus gros tampon possible en PSRAM (un dump memoire complet doit tenir)
  for (uint32_t sz = SER_BUF_SIZE; sz >= 65536 && !ring; sz /= 2) {
    ring = (uint8_t*)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ring) ringSize = sz;
  }
  if (!ring) { ringSize = 16384; ring = (uint8_t*)malloc(ringSize); if (!ring) ringSize = 0; }
  dbg("Traceur serie : tampon %lu Ko", (unsigned long)(ringSize / 1024));
  Preferences p;
  p.begin("ser", false);                    // lecture-ecriture : cree l'espace au 1er demarrage (evite une erreur nvs)
  cOn = p.getBool("on", true);
  cBaud = p.getUInt("baud", SER_BAUD);
  cRx = p.getInt("rx", SER_RX_PIN);
  cTx = p.getInt("tx", SER_TX_PIN);
  cInv = p.getBool("inv", false);
  p.end();
  lock(); openUart(); unlock();
  xTaskCreatePinnedToCore(rxTask, "serrx", 4096, nullptr, 4, nullptr, 1);
}

void serPoll() {
  if (!ring) return;
  lock();
  if (isOpen) {
    int n;
    while ((n = Serial1.available()) > 0) {
      uint8_t b[512];
      n = Serial1.read(b, n > (int)sizeof b ? sizeof b : n);
      if (n <= 0) break;
      uint32_t w = total % ringSize, k = ringSize - w;
      if ((uint32_t)n <= k) memcpy(ring + w, b, n);
      else { memcpy(ring + w, b, k); memcpy(ring, b + k, n - k); }
      total += n;
    }
  }
  unlock();
}

static uint32_t oldest() {         // sous verrou
  uint32_t o = total > ringSize ? total - ringSize : 0;
  return (int32_t)(start - o) > 0 ? start : o;
}

size_t serRead(uint32_t& pos, uint8_t* out, size_t max) {
  if (!ring) return 0;
  lock();
  uint32_t o = oldest();
  if ((int32_t)(pos - o) < 0) pos = o;
  if ((int32_t)(pos - total) > 0) pos = total;
  size_t n = total - pos;
  if (n > max) n = max;
  uint32_t r = pos % ringSize, k = ringSize - r;
  if (n <= k) memcpy(out, ring + r, n);
  else { memcpy(out, ring + r, k); memcpy(out + k, ring, n - k); }
  pos += n;
  unlock();
  return n;
}

uint32_t serTotal() { lock(); uint32_t t = total; unlock(); return t; }
uint32_t serStart() { lock(); uint32_t s = oldest(); unlock(); return s; }
void serClear()     { lock(); start = total; ovf = 0; unlock(); }

size_t serWrite(const uint8_t* d, size_t n) {
  lock();
  size_t w = (isOpen && pinOk(cTx)) ? Serial1.write(d, n) : 0;
  unlock();
  return w;
}

String serCfgJson() {
  lock();
  String j = "{\"on\":" + String(cOn ? "true" : "false") + ",\"open\":" + (isOpen ? "true" : "false") + ",\"baud\":" + String(cBaud) +
             ",\"rx\":" + String(cRx) + ",\"tx\":" + String(pinOk(cTx) ? cTx : -1) + ",\"inv\":" + (cInv ? "true" : "false") +
             ",\"total\":" + String(total) + ",\"used\":" + String(total - oldest()) + ",\"size\":" + String(ringSize) +
             ",\"ovf\":" + String(ovf) + "}";
  unlock();
  return j;
}

String serSetCfg(bool on, uint32_t baud, int rx, int tx, bool inv) {
  if (baud < 300 || baud > 5000000) return "debit invalide (300 a 5000000)";
  if (!pinOk(rx)) return "GPIO RX invalide";
  if (tx >= 0 && (!pinOk(tx) || tx == rx)) return "GPIO TX invalide";
  lock();
  cOn = on; cBaud = baud; cRx = rx; cTx = tx < 0 ? -1 : tx; cInv = inv;
  openUart();
  unlock();
  Preferences p;
  p.begin("ser", false);
  p.putBool("on", on); p.putUInt("baud", baud); p.putInt("rx", rx); p.putInt("tx", cTx); p.putBool("inv", inv);
  p.end();
  return "";
}
