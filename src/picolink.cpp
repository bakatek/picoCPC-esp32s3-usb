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
static volatile uint32_t toPico, fromPico;

void picolinkUsbInit() {
  pclink.setRxBufferSize(16384);
  pclink.begin(921600);                       // debit sans effet sur l'USB, garde pour l'hote
}

// Un seul client TCP a la fois (le dernier connecte prend la place). Octets bruts dans les deux sens.
static void relayTask(void*) {
  static uint8_t b[2048];
  for (;;) {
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
        if (cl && cl.connected()) cl.write(b, m);   // sans client : jete (le journal passe par GPIO18)
        idle = false;
      }
    }
    if (idle) vTaskDelay(1);
  }
}

void picolinkStart() {
  srv.begin();
  srv.setNoDelay(true);
  xTaskCreatePinnedToCore(relayTask, "picolink", 6144, nullptr, 2, nullptr, 0);
  dbg("Liaison PicoCPC : port serie USB + TCP %d", PICOLINK_PORT);
}

const char* picolinkState() {
  static char s[96];
  snprintf(s, sizeof s, "client %s, vers Pico %u o, depuis Pico %u o",
           (cl && cl.connected()) ? "oui" : "non", (unsigned)toPico, (unsigned)fromPico);
  return s;
}
