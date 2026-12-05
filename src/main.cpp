// PicoCPC USB Bridge - ESP32-S3
//   * cle USB virtuelle (FAT16 en flash) geree depuis une page web
//   * clavier / souris USB pour la PicoCPC, alimentes par Bluetooth ou par la page web
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <WebSocketsServer.h>
#include <time.h>
#include <Preferences.h>
#include <Update.h>
#include "config.h"
#include "flashdisk.h"
#include "fat16.h"
#include "usb_dev.h"
#include "typer.h"
#include "ble_hid.h"
#include "dbglog.h"
#include "sertrace.h"
#include "web_ui.h"
#include "files_ui.h"
#include "picolink.h"

#ifdef SET_LOOP_TASK_STACK_SIZE
SET_LOOP_TASK_STACK_SIZE(16 * 1024);
#endif

static WebServer server(80);
static WebSocketsServer ws(81);

static bool g_pending = false, g_remountNow = false;
static uint32_t g_changedAt = 0;
static String g_ip = "?";
static String cfgSsid, cfgPass;            // Wi-Fi memorise en flash (prioritaire sur config.h)
static bool g_sta = false;
static bool g_reboot = false;
static uint32_t g_rebootAt = 0;

static void markChanged() { g_pending = true; g_changedAt = millis(); }

static void watchdogTask(void*);

// ---------------------------------------------------------------- utilitaires
static String jesc(const std::string& s) {
  String o;
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
    else if (c < 0x20) o += ' ';
    else o += (char)c;
  }
  return o;
}

static void sendJson(int code, const String& j) { server.send(code, "application/json", j); }
static void sendErr(int code, const std::string& m) { sendJson(code, "{\"ok\":false,\"error\":\"" + jesc(m) + "\"}"); }
static void sendOk() { sendJson(200, "{\"ok\":true}"); }

// ---------------------------------------------------------------- fichiers de la PicoCPC (SD + cle /USB)
// Par le port serie USB (commandes de service LS, GETB, PUTB, DEL, MKDIR, MVF) : la page /files.
static bool pcTake() {
  if (!picolinkUp()) { sendErr(503, "PicoCPC non reliee (port serie USB ferme)"); return false; }
  if (!picolinkAcquire(4000)) { sendErr(503, "liaison PicoCPC occupee"); return false; }
  return true;
}

static void hPLs() {
  std::string path = server.arg("path").c_str();
  if (path.empty()) path = "0:/";
  if (!pcTake()) return;
  picolinkSendLine(("LS " + path).c_str());
  String js = "{\"ok\":true,\"files\":[";
  bool first = true, ok = false;
  static char l[400];
  while (picolinkReadLine(l, sizeof l, 6000) >= 0) {
    if (!strcmp(l, "LS fin")) { ok = true; break; }
    if (!strcmp(l, "LS absent")) break;
    if (strncmp(l, "L ", 2)) continue;
    char* sp = strchr(l + 2, ' ');
    if (!sp) continue;
    *sp = 0;
    std::string name = sp + 1;
    bool dir = !name.empty() && name.back() == '/';
    if (dir) name.pop_back();
    js += first ? "" : ",";
    js += "{\"name\":\"" + jesc(name) + "\",\"size\":" + String(l + 2) + ",\"dir\":" + (dir ? "true" : "false") + "}";
    first = false;
  }
  picolinkRelease();
  if (!ok) { sendErr(404, "dossier illisible : " + path); return; }
  sendJson(200, js + "]}");
}

static void hPGet() {
  std::string path = server.arg("path").c_str();
  if (!pcTake()) return;
  static uint8_t buf[4096];
  static char l[200], cmd[320];
  unsigned long off = 0, size = 0;
  bool started = false;
  WiFiClient c = server.client();
  for (;;) {
    snprintf(cmd, sizeof cmd, "GETB %s|%lu|16384", path.c_str(), off);
    picolinkSendLine(cmd);
    unsigned long k = 0, sz = 0;
    if (picolinkReadLine(l, sizeof l, 6000) < 0 || sscanf(l, "GETB %lu %lu", &k, &sz) != 2) break;
    if (!started) {
      size = sz;
      std::string nm = path.substr(path.find_last_of('/') + 1);
      server.sendHeader("Content-Disposition", ("attachment; filename=\"" + nm + "\"").c_str());
      server.setContentLength(size);
      server.send(200, "application/octet-stream", "");
      started = true;
    }
    while (k) {
      int r = picolinkRead(buf, k < sizeof buf ? (int)k : (int)sizeof buf, 3000);
      if (r <= 0) { k = 0; off = size; break; }
      c.write(buf, r);
      k -= r; off += r;
    }
    if (off >= size) break;
  }
  picolinkRelease();
  if (!started) sendErr(404, "fichier illisible : " + path);
}

static bool pUpOk, pUpOwned;
static std::string pUpErr;
static void hPUpData() {
  HTTPUpload& up = server.upload();
  static char l[200];
  if (up.status == UPLOAD_FILE_START) {
    pUpOk = true; pUpErr.clear(); pUpOwned = false;
    if (!picolinkUp() || !picolinkAcquire(4000)) { pUpOk = false; pUpErr = "liaison PicoCPC absente ou occupee"; return; }
    pUpOwned = true;
    std::string dir = server.arg("path").c_str(), n = up.filename.c_str();
    size_t p = n.find_last_of("/\\");
    if (p != std::string::npos) n = n.substr(p + 1);
    if (dir.empty() || dir.back() != '/') dir += '/';
    std::string line = "PUTB " + dir + n + "|" + std::string(server.arg("size").c_str()) + "|-";
    picolinkSendLine(line.c_str());
    if (picolinkReadLine(l, sizeof l, 6000) < 0 || strncmp(l, "PUTB OK", 7)) { pUpOk = false; pUpErr = l[0] ? l : "pas de reponse"; }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (pUpOk && !picolinkWrite(up.buf, up.currentSize, 6000)) { pUpOk = false; pUpErr = "envoi vers la PicoCPC"; }
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (!pUpOwned) return;
    if (up.status == UPLOAD_FILE_ABORTED) { pUpOk = false; pUpErr = "envoi interrompu"; }
    l[0] = 0;
    while (picolinkReadLine(l, sizeof l, 8000) >= 0 && strncmp(l, "PUTB FIN", 8)) { }
    if (pUpOk && strncmp(l, "PUTB FIN OK", 11)) { pUpOk = false; pUpErr = l[0] ? l : "pas de fin"; }
    picolinkRelease();
    pUpOwned = false;
  }
}
static void hPUpDone() { if (pUpOk) sendOk(); else sendErr(400, pUpErr); }

static void hPCmd() {
  std::string op = server.arg("op").c_str(), a = server.arg("a").c_str(), b = server.arg("b").c_str(), line, want;
  if (op == "del") { line = "DEL " + a; want = "DEL "; }
  else if (op == "mkdir") { line = "MKDIR " + a; want = "MKDIR "; }
  else if (op == "mv") { line = "MVF " + a + "|" + b; want = "MVF "; }
  else { sendErr(400, "operation inconnue"); return; }
  if (a.empty() || line.find('\n') != std::string::npos) { sendErr(400, "chemin"); return; }
  if (!pcTake()) return;
  picolinkSendLine(line.c_str());
  static char l[300];
  bool got = false;
  while (picolinkReadLine(l, sizeof l, 120000) >= 0) if (!strncmp(l, want.c_str(), want.size())) { got = true; break; }
  picolinkRelease();
  if (!got) { sendErr(504, "pas de reponse"); return; }
  bool ok = strstr(l, " OK") || strstr(l, "créé");
  if (ok) sendOk(); else sendErr(400, l);
}

// ---------------------------------------------------------------- HTTP
static void hStatus() {
  uint32_t total = g_fat.totalBytes(), fr = g_fat.freeBytes();
  String j = "{\"total\":" + String(total) + ",\"free\":" + String(fr) + ",\"usb\":" + (usbMounted() ? "true" : "false") +
             ",\"hid\":" + String(usbHidMode()) + ",\"fw\":\"" FW_VERSION " " __DATE__ " " __TIME__ "\",\"pending\":" + (g_pending ? "true" : "false") + ",\"ip\":\"" + g_ip + "\",\"picolink\":\"" + String(picolinkState()) + "\"}";
  sendJson(200, j);
}

static void hFiles() {
  std::vector<FatFileInfo> l;
  if (!g_fat.list(l)) {
    // volume illisible (ex. reformate en FAT32 par l'hote) : on l'indique
    sendErr(500, g_fat.lastError + " - utilisez \"Formater\"");
    return;
  }
  String j = "{\"files\":[";
  for (size_t i = 0; i < l.size(); i++) {
    if (i) j += ',';
    j += "{\"name\":\"" + jesc(l[i].name) + "\",\"short\":\"" + jesc(l[i].shortName) + "\",\"size\":" + String(l[i].size) +
         ",\"dir\":" + (l[i].dir ? "true" : "false") + "}";
  }
  j += "]}";
  sendJson(200, j);
}

static void hDelete() {
  if (!g_fat.remove(server.arg("name").c_str())) { sendErr(400, g_fat.lastError); return; }
  markChanged(); sendOk();
}

static void hRename() {
  if (!g_fat.rename(server.arg("from").c_str(), server.arg("to").c_str())) { sendErr(400, g_fat.lastError); return; }
  markChanged(); sendOk();
}

static void hFormat() {
  if (server.arg("confirm") != "1") { sendErr(400, "confirmation manquante"); return; }
  if (!g_fat.format(VOLUME_LABEL)) { sendErr(500, g_fat.lastError); return; }
  dbg("Volume formate depuis la page web");
  markChanged(); g_remountNow = true; sendOk();
}

static void hRemount() { g_remountNow = true; sendOk(); }
static void hPad() {                           // /api/pad?x=&y=&hat=&b= (essais sans navigateur)
  bool ok = usbPad(server.arg("x").toInt(), server.arg("y").toInt(), server.hasArg("hat") ? server.arg("hat").toInt() : 8,
                   (uint8_t)server.arg("b").toInt());
  if (ok) sendOk(); else server.send(409, "text/plain", "mode clavier + souris requis");
}

static void hHidMode() {
  usbSetHidMode(server.arg("m").toInt());
  sendOk();
  g_reboot = true; g_rebootAt = millis() + 800;
}

// ---- mise a jour du firmware (OTA) : on envoie le fichier firmware.bin (application seule)
static bool fwOk = true, fwDone = false;
static std::string fwErr;
static size_t fwWritten = 0;

static std::string uerr() { return std::string(String(Update.errorString()).c_str()); }
static void fwFail(const std::string& m) { if (fwOk) { fwOk = false; fwErr = m; } Update.abort(); dbg("OTA : echec : %s", m.c_str()); }

static void hFwData() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    fwOk = true; fwDone = false; fwErr.clear(); fwWritten = 0;
    g_disk.flush();
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) fwFail("Update.begin : " + uerr());
    else dbg("OTA : debut (%s)", up.filename.c_str());
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!fwOk) return;
    if (fwWritten == 0) {                      // en-tete d'image ESP : magic 0xE9, puce a l'offset 12 (ESP32-S3 = 9)
      if (up.currentSize < 16 || up.buf[0] != 0xE9) { fwFail("ce n'est pas un firmware ESP32 (utilisez firmware.bin, pas le fichier complet)"); return; }
      if (up.buf[12] != 9 || up.buf[13] != 0) { fwFail("firmware prevu pour une autre puce que l'ESP32-S3"); return; }
    }
    if (Update.write(up.buf, up.currentSize) != up.currentSize) { fwFail("ecriture flash : " + uerr()); return; }
    fwWritten += up.currentSize;
  } else if (up.status == UPLOAD_FILE_END) {
    if (!fwOk) return;
    if (!Update.end(true)) fwFail("verification : " + uerr());
    else { fwDone = true; dbg("OTA : %u octets ecrits, redemarrage", (unsigned)fwWritten); }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    fwFail("envoi annule");
  }
}

static void hFwDone() {
  if (fwOk && fwDone) { sendOk(); g_reboot = true; g_rebootAt = millis() + 1500; }
  else sendErr(500, fwErr.empty() ? "echec de la mise a jour" : fwErr);
}

static bool upOk = true;
static std::string upErr;

static void hUploadData() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    upOk = true; upErr.clear();
    std::string n = up.filename.c_str();
    size_t p = n.find_last_of("/\\");
    if (p != std::string::npos) n = n.substr(p + 1);
    if (!g_fat.beginWrite(n)) { upOk = false; upErr = g_fat.lastError; }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (upOk && !g_fat.writeData(up.buf, up.currentSize)) { upOk = false; upErr = g_fat.lastError; g_fat.abortWrite(); }
  } else if (up.status == UPLOAD_FILE_END) {
    if (upOk) { if (g_fat.endWrite()) markChanged(); else { upOk = false; upErr = g_fat.lastError; } }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    g_fat.abortWrite(); upOk = false; upErr = "envoi annule";
  }
}

static void hUploadDone() {
  if (upOk) sendOk(); else sendErr(500, upErr);
}

static void hDownload() {
  std::string name = server.arg("name").c_str();
  uint32_t size = 0;
  if (!g_fat.openRead(name, size)) { server.send(404, "text/plain", "introuvable"); return; }
  String safe;
  for (char c : name) safe += (c == '"' || (uint8_t)c < 0x20) ? '_' : c;
  server.sendHeader("Content-Disposition", "attachment; filename=\"" + safe + "\"");
  server.setContentLength(size);
  server.send(200, "application/octet-stream", "");
  WiFiClient cl = server.client();
  static uint8_t buf[2048];
  int n;
  while ((n = g_fat.readData(buf, sizeof buf)) > 0) {
    if (cl.write(buf, n) != (size_t)n) break;
  }
}

// ---- Wi-Fi : configuration depuis la page ----
static void hWifi() {
  String j = "{\"ssid\":\"" + jesc(cfgSsid.c_str()) + "\",\"mode\":\"" + (g_sta ? "STA" : "AP") + "\",\"ap\":\"" AP_SSID "\",\"ip\":\"" + g_ip + "\"}";
  sendJson(200, j);
}

static void hWifiScan() {
  if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);   // le scan exige le mode station
  int n = WiFi.scanNetworks();
  String j = "{\"nets\":[";
  bool first = true;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    if (!first) j += ',';
    first = false;
    j += "{\"ssid\":\"" + jesc(s.c_str()) + "\",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
  }
  j += "]}";
  WiFi.scanDelete();
  sendJson(200, j);
}

static void hWifiSave() {
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  if (ssid.length() > 32 || pass.length() > 63 || (pass.length() && pass.length() < 8)) {
    sendErr(400, "SSID 32 caracteres max ; mot de passe de 8 a 63 caracteres");
    return;
  }
  Preferences p;
  p.begin("wifi", false);
  p.putString("ssid", ssid);                 // SSID vide = retour au point d'acces
  p.putString("pass", pass);
  p.end();
  sendOk();
  g_reboot = true; g_rebootAt = millis() + 800;
}

static void hLog()   { server.send(200, "text/plain; charset=utf-8", dbgDump()); }
static void hLogClear() { dbgClear(); sendOk(); }

// ---- traceur serie ----
static void hSerial() { sendJson(200, serCfgJson()); }
static void hSerialCfg() {
  String e = serSetCfg(server.arg("on") == "1", server.arg("baud").toInt(), server.arg("rx").toInt(),
                       server.hasArg("tx") && server.arg("tx").length() ? server.arg("tx").toInt() : -1, server.arg("inv") == "1");
  if (e.length()) sendErr(400, e.c_str()); else sendJson(200, serCfgJson());
}
static void hSerialClear() { serClear(); sendOk(); }
// contenu brut du tampon (tout l'historique, ou les ?tail=N derniers octets) ;
// l'en-tete X-Pos donne la position absolue de la fin (pour raccorder le flux WebSocket).
// Envoi par morceaux depuis le tampon circulaire : pas de copie complete en memoire.
static void hSerialDump() {
  uint32_t pos = serStart();
  uint32_t end = serTotal();
  if (server.hasArg("tail")) {
    uint32_t t = server.arg("tail").toInt();
    if (end - pos > t) pos = end - t;
  }
  server.sendHeader("X-Pos", String(end));
  server.sendHeader("X-Start", String(pos));
  server.sendHeader("Cache-Control", "no-store");
  if (server.arg("dl") == "1") server.sendHeader("Content-Disposition", "attachment; filename=\"picocpc-serial.txt\"");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/octet-stream", "");
  static uint8_t b[4096];
  while ((int32_t)(end - pos) > 0) {
    uint32_t want = end - pos;
    size_t n = serRead(pos, b, want > sizeof b ? sizeof b : want);
    if (!n) break;
    server.sendContent((const char*)b, n);
    if (!server.client().connected()) break;
  }
  server.sendContent("");                     // fin du transfert par morceaux
}

static void hBle()        { sendJson(200, bleJson()); }
static void hBleScan()    { bleScan(); sendOk(); }
static void hBleConnect() { bleConnect(server.arg("addr")); sendOk(); }
static void hBleForget()  { bleForget(server.arg("addr")); sendOk(); }

// traceur serie : demandes en attente, par client WebSocket (voir serService)
static const int SER_CLIENTS = 8;
static bool serWait[SER_CLIENTS];
static uint32_t serWantPos[SER_CLIENTS], serWaitSince[SER_CLIENTS];

// ---------------------------------------------------------------- WebSocket (clavier / souris)
static uint8_t hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : 255; }

static void wsEvent(uint8_t num, WStype_t type, uint8_t* p, size_t len) {
  if (type == WStype_DISCONNECTED) { usbReleaseAll(); if (num < SER_CLIENTS) serWait[num] = false; return; }
  if (type != WStype_TEXT || len < 1) return;
  const char* s = (const char*)p;
  if (s[0] == 'k') {
    if (typerActive()) return;                 // saisie automatique en cours : on ignore le clavier direct
    int m, k[6];
    if (sscanf(s, "k %d %d %d %d %d %d %d", &m, &k[0], &k[1], &k[2], &k[3], &k[4], &k[5]) == 7) {
      uint8_t r[8] = {(uint8_t)m, 0, (uint8_t)k[0], (uint8_t)k[1], (uint8_t)k[2], (uint8_t)k[3], (uint8_t)k[4], (uint8_t)k[5]};
      usbKeyboardReport(r);
    }
  } else if (s[0] == 'c') {                   // c <code> <1|0> : caractere appuye / relache
    int c, d;
    if (sscanf(s, "c %d %d", &c, &d) == 2) usbChar((uint8_t)c, d != 0);
  } else if (s[0] == 'm') {
    int b, dx, dy, w;
    if (sscanf(s, "m %d %d %d %d", &b, &dx, &dy, &w) == 4) usbMouse(b & 7, dx, dy, w);
  } else if (s[0] == 'j') {                   // j <x> <y> <croix> <boutons> : manette
    int x, y, h, b;
    if (sscanf(s, "j %d %d %d %d", &x, &y, &h, &b) == 4) usbPad(x, y, h, (uint8_t)b);
  } else if (s[0] == 'r') {
    usbReleaseAll();
  } else if (s[0] == 'P') {                    // mesure de latence : on renvoie tel quel
    ws.sendTXT(num, (const char*)p, len);
  } else if (s[0] == 't') {                    // t <maintien ms> <pause ms> <fin de ligne ms> <hex...>
    int h, g, e, off = 0;
    if (sscanf(s, "t %d %d %d %n", &h, &g, &e, &off) >= 3 && off > 0) {
      typerSetTiming(h, g, e);
      uint8_t tmp[300]; size_t n = 0;
      for (size_t i = off; i + 1 < len && n < sizeof tmp; i += 2) {
        uint8_t hi = hexv(s[i]), lo = hexv(s[i + 1]);
        if (hi == 255 || lo == 255) break;
        tmp[n++] = hi << 4 | lo;
      }
      typerPush(tmp, n);
    }
  } else if (s[0] == 'x') {                    // abandon de la saisie automatique
    typerAbort();
  } else if (s[0] == 'R') {                    // R <position> : demande de donnees du traceur serie
    unsigned long pos;
    if (num < SER_CLIENTS && sscanf(s, "R %lu", &pos) == 1) { serWantPos[num] = pos; serWaitSince[num] = millis(); serWait[num] = true; }
  } else if (s[0] == 'S') {                    // S <hex...> : envoi vers la PicoCPC (traceur serie)
    uint8_t tmp[256]; size_t n = 0;
    for (size_t i = 2; i + 1 < len && n < sizeof tmp; i += 2) {
      uint8_t hi = hexv(s[i]), lo = hexv(s[i + 1]);
      if (hi == 255 || lo == 255) break;
      tmp[n++] = hi << 4 | lo;
    }
    serWrite(tmp, n);
  }
}

// Traceur serie, transfert pilote par la page (rien n'est perdu) :
//   la page envoie "R <position>" ; l'ESP32 repond (des que des donnees existent a partir de cette
//   position) par une trame binaire [position sur 4 octets LE][octets...] lue dans son tampon de 4 Mo.
//   La page redemande toujours a partir de ce qu'elle a vraiment recu : un envoi rate est simplement redemande.

static void serService() {
  static uint8_t b[4 + 8192];
  for (int c = 0; c < SER_CLIENTS; c++) {
    if (!serWait[c]) continue;
    uint32_t pend = serTotal() - serWantPos[c];
    if ((int32_t)pend <= 0) continue;
    if (pend < 1024 && millis() - serWaitSince[c] < 20) continue;   // regroupe les petits paquets
    uint32_t pos = serWantPos[c];
    size_t n = serRead(pos, b + 4, sizeof b - 4);
    if (!n) continue;
    uint32_t p0 = pos - n;                     // position reelle (ajustee si deja ecrasee)
    b[0] = p0; b[1] = p0 >> 8; b[2] = p0 >> 16; b[3] = p0 >> 24;
    serWait[c] = false;
    ws.sendBIN(c, b, n + 4);
  }
}

// Tache d'entree : WebSocket, Bluetooth, saisie automatique et envoi HID, toutes les ms,
// independamment des requetes HTTP (televersements...) qui bloquent la boucle principale.
static void inputTask(void*) {
  uint32_t lastProg = 0;
  bool wasActive = false;
  for (;;) {
    ws.loop();
    InputEvt e;
    for (int n = 0; n < 16 && blePop(e); n++) {
      if (e.type == 1) usbKeyboardReport(e.d);
      else if (e.type == 3) usbPad((int8_t)e.d[0], (int8_t)e.d[1], e.d[2], e.d[3]);
      else usbMouse(e.d[0] & 7, (int8_t)e.d[1], (int8_t)e.d[2], (int8_t)e.d[3]);
    }
    typerRun();
    usbPump();
    serService();
    bool act = typerActive();
    if ((act && millis() - lastProg > 150) || (wasActive && !act)) {
      lastProg = millis();
      String m = "t " + String(typerRemaining());
      ws.broadcastTXT(m);
    }
    wasActive = act;
    vTaskDelay(1);
  }
}

// ---------------------------------------------------------------- Wi-Fi
static void wifiSetup() {
  WiFi.setHostname(HOSTNAME);
  Preferences p;
  p.begin("wifi", false);
  cfgSsid = p.getString("ssid", WIFI_SSID);  // la flash l'emporte sur config.h
  cfgPass = p.getString("pass", WIFI_PASS);
  p.end();
  bool sta = false;
  if (cfgSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
    for (int i = 0; i < 30 && WiFi.status() != WL_CONNECTED; i++) delay(500);
    sta = WiFi.status() == WL_CONNECTED;
  }
  g_sta = sta;
  if (sta) {
    g_ip = WiFi.localIP().toString();
    configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    g_ip = WiFi.softAPIP().toString();
  }
  // NB : ne pas appeler WiFi.setSleep(false) : incompatible avec le Bluetooth actif (abort() dans coex).
  if (MDNS.begin(HOSTNAME)) MDNS.addService("http", "tcp", 80);
  Serial.printf("Wi-Fi %s - http://%s/ (ou http://%s.local/)\n", sta ? "STA" : "AP", g_ip.c_str(), HOSTNAME);
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\nPicoCPC USB Bridge");

  if (!g_disk.begin(DISK_PART_LABEL, CACHE_BLOCKS)) {
    Serial.println("ERREUR : partition 'disk' introuvable ou memoire insuffisante (verifiez partitions.csv / PSRAM)");
    for (;;) delay(1000);
  }
  if (!g_fat.mount()) {
    Serial.printf("Volume absent ou illisible (%s) : formatage FAT16\n", g_fat.lastError.c_str());
    if (!g_fat.format(VOLUME_LABEL)) Serial.printf("Formatage impossible : %s\n", g_fat.lastError.c_str());
  }
  Serial.printf("Disque : %u Ko, libre %u Ko\n", g_fat.totalBytes() / 1024, g_fat.freeBytes() / 1024);

  pinMode(0, INPUT_PULLUP);                  // bouton BOOT : appui de 3 s = reformatage du volume
  usbSetup();
  wifiSetup();
  bleBegin();
  serBegin();

  server.on("/", HTTP_GET, [] { server.sendHeader("Cache-Control", "no-store"); server.send_P(200, "text/html; charset=utf-8", INDEX_HTML); });
  server.on("/files", HTTP_GET, [] { server.sendHeader("Cache-Control", "no-store"); server.send_P(200, "text/html; charset=utf-8", FILES_HTML); });
  server.on("/api/pico/ls", HTTP_GET, hPLs);
  server.on("/api/pico/get", HTTP_GET, hPGet);
  server.on("/api/pico/put", HTTP_POST, hPUpDone, hPUpData);
  server.on("/api/pico/cmd", HTTP_POST, hPCmd);
  server.on("/api/status", HTTP_GET, hStatus);
  server.on("/api/files", HTTP_GET, hFiles);
  server.on("/api/delete", HTTP_POST, hDelete);
  server.on("/api/rename", HTTP_POST, hRename);
  server.on("/api/format", HTTP_POST, hFormat);
  server.on("/api/remount", HTTP_POST, hRemount);
  server.on("/api/hidmode", HTTP_POST, hHidMode);
  server.on("/api/pad", HTTP_POST, hPad);
  server.on("/api/fwupdate", HTTP_POST, hFwDone, hFwData);
  server.on("/api/upload", HTTP_POST, hUploadDone, hUploadData);
  server.on("/download", HTTP_GET, hDownload);
  server.on("/api/log", HTTP_GET, hLog);
  server.on("/api/log/clear", HTTP_POST, hLogClear);
  server.on("/api/wifi", HTTP_GET, hWifi);
  server.on("/api/wifi/scan", HTTP_GET, hWifiScan);
  server.on("/api/wifi/save", HTTP_POST, hWifiSave);
  server.on("/api/serial", HTTP_GET, hSerial);
  server.on("/api/serial/cfg", HTTP_POST, hSerialCfg);
  server.on("/api/serial/clear", HTTP_POST, hSerialClear);
  server.on("/api/serial/dump", HTTP_GET, hSerialDump);
  server.on("/api/ble", HTTP_GET, hBle);
  server.on("/api/ble/scan", HTTP_POST, hBleScan);
  server.on("/api/ble/connect", HTTP_POST, hBleConnect);
  server.on("/api/ble/forget", HTTP_POST, hBleForget);
  server.onNotFound([] { server.send(404, "text/plain", "404"); });
  server.begin();

  ws.begin();
  ws.onEvent(wsEvent);
  xTaskCreatePinnedToCore(inputTask, "input", 8192, nullptr, 3, nullptr, 1);
  picolinkStart();
  g_beat = millis();
  xTaskCreatePinnedToCore(watchdogTask, "wdog", 3072, nullptr, 5, nullptr, 0);
}

// ---------------------------------------------------------------- chien de garde
// La boucle principale (page web, disque) bat à chaque tour, et pendant les longues commandes vers
// la PicoCPC. Sans battement pendant 90 s : redémarrage. En client Wi-Fi, réseau perdu 60 s :
// reconnexion ; toujours perdu après 3 min : redémarrage. Le journal garde la raison.
volatile uint32_t g_beat;
static void watchdogTask(void*) {
  uint32_t lost = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(5000));
    uint32_t now = millis();
    if (now - g_beat > 90000) { dbg("Chien de garde : boucle bloquee depuis %lu s, redemarrage", (unsigned long)((now - g_beat) / 1000)); delay(200); ESP.restart(); }
    if (WiFi.getMode() & WIFI_MODE_STA && !(WiFi.getMode() & WIFI_MODE_AP)) {
      if (WiFi.status() == WL_CONNECTED) lost = 0;
      else {
        if (!lost) lost = now;
        if (now - lost > 180000) { dbg("Chien de garde : Wi-Fi perdu depuis 3 min, redemarrage"); delay(200); ESP.restart(); }
        static uint32_t lastTry;
        if (now - lost > 60000 && now - lastTry > 60000) { lastTry = now; dbg("Chien de garde : Wi-Fi perdu, reconnexion"); WiFi.reconnect(); }
      }
    }
  }
}

void loop() {
  g_beat = millis();
  server.handleClient();

  g_disk.flushIfIdle(FLUSH_IDLE_MS);

  // Secours : bouton BOOT maintenu 3 s -> reformatage du volume + remontage
  static uint32_t lowSince = 0;
  static bool fmtDone = false;
  if (digitalRead(0) == LOW) {
    if (!lowSince) lowSince = millis();
    if (!fmtDone && millis() - lowSince > 3000) {
      fmtDone = true;
      dbg("Bouton BOOT : reformatage du volume");
      if (g_fat.format(VOLUME_LABEL)) { markChanged(); g_remountNow = true; }
      else dbg("Formatage impossible : %s", g_fat.lastError.c_str());
    }
  } else { lowSince = 0; fmtDone = false; }

  static int lastMounted = -1;
  int mm = usbMounted() ? 1 : 0;
  if (mm != lastMounted) { lastMounted = mm; dbg(mm ? "USB : l'hote a enumere l'ESP32 (monte)" : "USB : non monte / debranche"); }

  if (g_reboot && millis() > g_rebootAt) { g_disk.flush(); ESP.restart(); }

  bool due = AUTO_REMOUNT && g_pending && (millis() - g_changedAt > REMOUNT_DELAY_MS);
  if ((g_remountNow || due) && !g_fat.writing()) {
    g_remountNow = false; g_pending = false;
    usbRemount();
  }
  delay(1);
}
