#include "picolink.h"
#include "dbglog.h"
#include <Arduino.h>
#include <WiFi.h>
#include <USB.h>
#include <USBCDC.h>

#define PICOLINK_PORT 2323

static USBCDC pclink(0);
static WiFiServer srv(PICOLINK_PORT);
static WiFiClient cl;
static volatile uint32_t toPico, fromPico, lost;
static SemaphoreHandle_t own;                 // pris par une commande de l'ESP32
static volatile bool owned, relayIdle;

void picolinkUsbInit() {
  pclink.setRxBufferSize(16384);
  pclink.begin(921600);                       // debit sans effet sur l'USB, garde pour l'hote
}

// Un seul client TCP a la fois (le dernier connecte prend la place). Octets bruts dans les deux sens.
static void relayTask(void*) {
  static uint8_t b[2048];
  for (;;) {
    if (owned) { relayIdle = true; vTaskDelay(1); continue; }
    relayIdle = false;
    bool idle = true;
    if (srv.hasClient()) {
      WiFiClient n = srv.available();
      if (cl && cl.connected()) cl.stop();
      cl = n;
      cl.setNoDelay(true);
      dbg("Liaison PicoCPC : client TCP %s", cl.remoteIP().toString().c_str());
    }
    if (cl && cl.connected()) {
      int n = cl.available();
      if (n > 0) {
        int room = pclink.availableForWrite();
        if (room > 0) {
          n = cl.read(b, min(min(n, room), (int)sizeof b));
          if (n > 0) { pclink.write(b, n); toPico += n; idle = false; }
        }
      }
    }
    int m = pclink.available();
    if (m > 0) {
      m = pclink.read(b, min(m, (int)sizeof b));
      if (m > 0) {
        fromPico += m;
        if (cl && cl.connected()) {               // tout envoyer : write() peut n'en prendre qu'une partie
          int off = 0;
          uint32_t t0 = millis();
          while (off < m && cl.connected() && millis() - t0 < 5000) {
            int k = cl.write(b + off, m - off);
            if (k > 0) { off += k; t0 = millis(); } else vTaskDelay(1);
          }
          if (off < m) lost += m - off;
        }                                          // sans client : jete (le journal passe par GPIO18)
        idle = false;
      }
    }
    if (idle) vTaskDelay(1);
  }
}

void picolinkStart() {
  own = xSemaphoreCreateMutex();
  srv.begin();
  srv.setNoDelay(true);
  xTaskCreatePinnedToCore(relayTask, "picolink", 6144, nullptr, 2, nullptr, 0);
  dbg("Liaison PicoCPC : port serie USB + TCP %d", PICOLINK_PORT);
}

const char* picolinkState() {
  static char s[128];
  snprintf(s, sizeof s, "client %s, vers Pico %u o, depuis Pico %u o, perdus %u o",
           (cl && cl.connected()) ? "oui" : "non", (unsigned)toPico, (unsigned)fromPico, (unsigned)lost);
  return s;
}

bool picolinkUp() { return (bool)pclink; }

bool picolinkAcquire(uint32_t ms) {
  if (!own || !xSemaphoreTake(own, pdMS_TO_TICKS(ms))) return false;
  owned = true;
  for (int i = 0; i < 50 && !relayIdle; i++) vTaskDelay(1);
  delay(20);
  while (pclink.available() > 0) { pclink.read(); fromPico++; }   // reste d'une reponse au client TCP
  return true;
}

void picolinkRelease() { owned = false; xSemaphoreGive(own); }

bool picolinkWrite(const uint8_t* b, int n, uint32_t ms) {
  uint32_t t0 = millis();
  while (n > 0) {
    g_beat = millis();
    int room = pclink.availableForWrite();
    if (room > 0) {
      int k = pclink.write(b, min(n, room));
      if (k > 0) { b += k; n -= k; toPico += k; continue; }
    }
    if (millis() - t0 > ms) return false;
    vTaskDelay(1);
  }
  return true;
}

bool picolinkSendLine(const char* l) {
  return picolinkWrite((const uint8_t*)l, strlen(l), 2000) && picolinkWrite((const uint8_t*)"\r\n", 2, 2000);
}

int picolinkRead(uint8_t* b, int n, uint32_t ms) {
  int got = 0;
  uint32_t t0 = millis();
  while (got < n) {
    g_beat = millis();
    int k = pclink.available() > 0 ? pclink.read(b + got, n - got) : 0;
    if (k > 0) { got += k; fromPico += k; t0 = millis(); continue; }
    if (millis() - t0 > ms) break;
    vTaskDelay(1);
  }
  return got;
}

int picolinkReadLine(char* buf, int sz, uint32_t ms) {
  uint32_t t0 = millis();
  int n = 0;
  for (;;) {
    g_beat = millis();
    int c = pclink.available() > 0 ? pclink.read() : -1;
    if (c < 0) { if (millis() - t0 > ms) return -1; vTaskDelay(1); continue; }
    fromPico++;
    if (c == '\r') continue;
    if (c == '\n') {
      buf[n] = 0;
      if (n >= 3 && !strncmp(buf, "@R ", 3)) { memmove(buf, buf + 3, n - 2); return n - 3; }
      n = 0; continue;                      // ligne du journal : ignoree
    }
    if (n < sz - 1) buf[n++] = (char)c;
  }
}
