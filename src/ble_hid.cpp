// Client Bluetooth LE "HID over GATT" : se connecte a un clavier / une souris BLE
// et transmet leurs rapports vers l'USB (via une file lue par loop()).
// Utilise NimBLE-Arduino 1.4.x. Mode "boot protocol" privilegie (rapports fixes,
// pas besoin d'analyser le descripteur HID).
#include "ble_hid.h"
#include "config.h"
#include "dbglog.h"
#include <NimBLEDevice.h>
#include <vector>

struct Found {
  NimBLEAddress a;
  String s, name;
  int rssi = 0;
  bool hid = false, bonded = false;
  Found(const NimBLEAddress& x) : a(x) {}
};
struct Conn { NimBLEClient* cl; String s, name, kind; bool alive; };
struct Cmd { uint8_t t; char a[24]; };

static SemaphoreHandle_t mtx;
static QueueHandle_t inQ, cmdQ;
static std::vector<Found> found;
static std::vector<Conn> conns;
static String status = "Prêt";
static bool scanning = false;

struct Lock { Lock() { xSemaphoreTake(mtx, portMAX_DELAY); } ~Lock() { xSemaphoreGive(mtx); } };

static String esc(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}
static void setStatus(const String& s) { Lock l; status = s; }

// ---------------------------------------------------------------- rapports -> file
static void onBootKbd(NimBLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
  InputEvt e{1, {0}};
  memcpy(e.d, d, n < 8 ? n : 8);
  xQueueSend(inQ, &e, 0);
}
static void onBootMouse(NimBLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
  if (n < 3) return;
  InputEvt e{2, {0}};
  e.d[0] = d[0]; e.d[1] = d[1]; e.d[2] = d[2]; e.d[3] = n > 3 ? d[3] : 0;
  xQueueSend(inQ, &e, 0);
}
// Repli (peripherique sans boot protocol) : on devine d'apres la taille du rapport.
static void onReport(NimBLERemoteCharacteristic* c, uint8_t* d, size_t n, bool b) {
  if (n == 8) onBootKbd(c, d, n, b);
  else if (n >= 3 && n <= 5) onBootMouse(c, d, n, b);
}


// ---------------------------------------------------------------- manettes (HID « joystick » / « gamepad »)
// Le descripteur de rapport (Report Map, 0x2A4B) dit ou sont X, Y, la croix et les boutons ;
// chaque caracteristique Report porte son numero (descripteur 0x2908). On envoie a la PicoCPC
// la manette simulee de l'ESP32 (rapport USB 4) seulement quand une direction ou un bouton change.
struct PadF { uint16_t off; uint8_t size; int32_t min, max; };
struct PadDef { uint8_t rid; PadF x, y, hat; uint16_t btn[8]; uint8_t nbtn; };
struct PadSub { NimBLERemoteCharacteristic* ch; PadDef d; uint8_t last[4]; };
static std::vector<PadSub> pads;

static int32_t sxt(uint32_t v, uint8_t size) { return size && size < 32 && ((v >> (size - 1)) & 1) ? (int32_t)(v | ~((1u << size) - 1)) : (int32_t)v; }

static std::vector<PadDef> padParse(const uint8_t* d, size_t len) {
  std::vector<PadDef> out;
  uint16_t page = 0, usages[16], nu = 0, umin = 0, umax = 0, rcount = 0;
  int32_t lmin = 0, lmax = 0;
  uint8_t rsize = 0, rid = 0, depth = 0, app = 0;
  static uint16_t bitoff[256];
  memset(bitoff, 0, sizeof bitoff);
  for (size_t i = 0; i < len;) {
    uint8_t b = d[i], sz = b & 3, type = (b >> 2) & 3, tag = b >> 4;
    if (b == 0xFE) { i += 3 + (i + 1 < len ? d[i + 1] : 0); continue; }
    if (sz == 3) sz = 4;
    uint32_t v = 0;
    for (uint8_t k = 0; k < sz && i + 1 + k < len; k++) v |= (uint32_t)d[i + 1 + k] << (8 * k);
    i += 1 + sz;
    if (type == 1) {
      if (tag == 0) page = (uint16_t)v;
      else if (tag == 1) lmin = sxt(v, sz * 8);
      else if (tag == 2) lmax = sz < 4 && lmin < 0 ? sxt(v, sz * 8) : (int32_t)v;
      else if (tag == 7) rsize = (uint8_t)v;
      else if (tag == 8) rid = (uint8_t)v;
      else if (tag == 9) rcount = (uint16_t)v;
    } else if (type == 2) {
      if (tag == 0 && nu < 16) usages[nu++] = (uint16_t)v;
      else if (tag == 1) umin = (uint16_t)v;
      else if (tag == 2) umax = (uint16_t)v;
    } else if (type == 0) {
      if (tag == 10) { if (depth == 0) app = nu ? (uint8_t)usages[0] : 0; depth++; }
      else if (tag == 12) { if (depth) depth--; }
      else if (tag == 8) {
        if (app == 4 || app == 5) {
          PadDef* p = nullptr;
          for (auto& q : out) if (q.rid == rid) p = &q;
          if (!p) { PadDef z; memset(&z, 0, sizeof z); z.rid = rid; out.push_back(z); p = &out.back(); }
          for (uint16_t k = 0; !(v & 1) && k < rcount; k++) {
            uint16_t u = k < nu ? usages[k] : (umin || umax) ? (uint16_t)(umin + k) : nu ? usages[nu - 1] : 0;
            PadF f{(uint16_t)(bitoff[rid] + k * rsize), rsize, lmin, lmax};
            if (page == 1 && u == 0x30 && !p->x.size) p->x = f;
            else if (page == 1 && u == 0x31 && !p->y.size) p->y = f;
            else if (page == 1 && u == 0x39 && !p->hat.size) p->hat = f;
            else if (page == 9 && rsize == 1 && p->nbtn < 8) p->btn[p->nbtn++] = f.off;
          }
        }
        bitoff[rid] += (uint16_t)(rcount * rsize);
      }
      nu = 0; umin = umax = 0;
    }
  }
  for (size_t k = 0; k < out.size();)
    if (!out[k].x.size && !out[k].hat.size && !out[k].nbtn) out.erase(out.begin() + k); else k++;
  return out;
}

static uint32_t bitsAt(const uint8_t* r, size_t len, uint16_t off, uint8_t size) {
  uint32_t v = 0;
  for (uint8_t k = 0; k < size && k < 32; k++) { uint16_t b = off + k; if ((b >> 3) < len && ((r[b >> 3] >> (b & 7)) & 1)) v |= 1u << k; }
  return v;
}
static int8_t axis3(const PadF& f, const uint8_t* r, size_t len) {      // -127, 0 ou 127 (quart de la course)
  if (!f.size || f.max <= f.min) return 0;
  uint32_t raw = bitsAt(r, len, f.off, f.size);
  int32_t v = f.min < 0 ? sxt(raw, f.size) : (int32_t)raw, q = (f.max - f.min) / 4;
  return v <= f.min + q ? -127 : v >= f.max - q ? 127 : 0;
}
static void onPad(NimBLERemoteCharacteristic* c, uint8_t* d, size_t n, bool) {
  for (auto& p : pads) {
    if (p.ch != c) continue;
    InputEvt e{3, {0}};
    e.d[0] = (uint8_t)axis3(p.d.x, d, n);
    e.d[1] = (uint8_t)axis3(p.d.y, d, n);
    e.d[2] = 8;
    if (p.d.hat.size) { int32_t h = (int32_t)bitsAt(d, n, p.d.hat.off, p.d.hat.size) - p.d.hat.min; if (h >= 0 && h < 8) e.d[2] = (uint8_t)h; }
    for (int b = 0; b < p.d.nbtn; b++) if (bitsAt(d, n, p.d.btn[b], 1)) e.d[3] |= (uint8_t)(1u << b);
    if (memcmp(e.d, p.last, 4)) { memcpy(p.last, e.d, 4); xQueueSend(inQ, &e, 0); }
    return;
  }
}

static void pushRelease() {
  InputEvt k{1, {0}}, m{2, {0}};
  xQueueSend(inQ, &k, 0);
  xQueueSend(inQ, &m, 0);
}

// ---------------------------------------------------------------- callbacks NimBLE
class CCb : public NimBLEClientCallbacks {
public:
  void onConnect(NimBLEClient*) {}
  void onDisconnect(NimBLEClient* c) {
    {
      Lock l;
      for (auto& x : conns) if (x.cl == c) { x.alive = false; status = "Déconnecté : " + x.name; }
    }
    pushRelease();
  }
};
static CCb ccb;

class AdvCb : public NimBLEAdvertisedDeviceCallbacks {
public:
  void onResult(NimBLEAdvertisedDevice* d) {
    String s = d->getAddress().toString().c_str();
    bool hid = d->isAdvertisingService(NimBLEUUID((uint16_t)0x1812));
    String name = d->getName().c_str();
    if (!hid && name.length() == 0) return;
    Lock l;
    for (auto& f : found) if (f.s == s) { f.rssi = d->getRSSI(); if (name.length()) f.name = name; f.hid |= hid; return; }
    if (found.size() >= 30) return;
    Found f(d->getAddress());
    f.s = s; f.name = name; f.rssi = d->getRSSI(); f.hid = hid;
    found.push_back(f);
  }
};
static AdvCb advCb;

// ---------------------------------------------------------------- operations (tache BLE)
static void doScan(uint32_t secs) {
  { Lock l; scanning = true; found.clear(); status = "Recherche en cours…"; }
  NimBLEScan* sc = NimBLEDevice::getScan();
  sc->setAdvertisedDeviceCallbacks(&advCb);
  sc->setActiveScan(true);
  sc->setInterval(97);
  sc->setWindow(37);
  sc->clearResults();
  sc->start(secs);
  sc->clearResults();
  Lock l;
  for (auto& f : found) f.bonded = NimBLEDevice::isBonded(f.a);
  scanning = false;
  status = "Recherche terminée (" + String((int)found.size()) + " appareil(s))";
}

static bool isConnected(const String& s) {
  Lock l;
  for (auto& c : conns) if (c.alive && c.s == s) return true;
  return false;
}

static void connectDev(const String& s) {
  if (isConnected(s)) return;
  NimBLEAddress* ap = nullptr;
  String name;
  {
    Lock l;
    for (auto& f : found) if (f.s == s) { ap = new NimBLEAddress(f.a); name = f.name; }
  }
  if (!ap) { setStatus("Appareil inconnu : relancez une recherche"); return; }
  if (!name.length()) name = s;
  setStatus("Connexion à " + name + "…");

  NimBLEClient* c = NimBLEDevice::createClient();
  c->setClientCallbacks(&ccb, false);
  c->setConnectionParams(12, 12, 0, 51);
  c->setConnectTimeout(10);
  bool ok = c->connect(*ap);
  delete ap;
  if (!ok) { NimBLEDevice::deleteClient(c); setStatus("Échec de connexion à " + name); return; }

  setStatus("Appairage de " + name + " (code " + String(BLE_PASSKEY) + " si demandé)…");
  c->secureConnection();                       // sans effet si deja chiffre ; erreur ignoree

  NimBLERemoteService* hid = c->getService(NimBLEUUID((uint16_t)0x1812));
  if (!hid) { c->disconnect(); NimBLEDevice::deleteClient(c); setStatus(name + " n'est pas un périphérique HID"); return; }

  NimBLERemoteCharacteristic *bootK = nullptr, *bootM = nullptr, *proto = nullptr;
  std::vector<NimBLERemoteCharacteristic*> reports;
  auto* chars = hid->getCharacteristics(true);
  if (chars) {
    for (auto* ch : *chars) {
      NimBLEUUID u = ch->getUUID();
      if (u == NimBLEUUID((uint16_t)0x2A22)) bootK = ch;
      else if (u == NimBLEUUID((uint16_t)0x2A33)) bootM = ch;
      else if (u == NimBLEUUID((uint16_t)0x2A4E)) proto = ch;
      else if (u == NimBLEUUID((uint16_t)0x2A4D) && ch->canNotify()) reports.push_back(ch);
    }
  }

  String kind;
  if (bootK || bootM) {
    if (proto) { uint8_t z = 0; proto->writeValue(&z, 1, false); }     // Protocol Mode = Boot
    if (bootK && bootK->canNotify() && bootK->subscribe(true, onBootKbd)) kind += "clavier";
    if (bootM && bootM->canNotify() && bootM->subscribe(true, onBootMouse)) kind += (kind.length() ? " + souris" : "souris");
  }
  if (!kind.length()) {                                   // manette : descripteur lu, rapports par numero
    NimBLERemoteCharacteristic* map = hid->getCharacteristic(NimBLEUUID((uint16_t)0x2A4B));
    std::string rm;
    if (map) { NimBLEAttValue v = map->readValue(); rm.assign((const char*)v.data(), v.length()); }
    std::vector<PadDef> defs = padParse((const uint8_t*)rm.data(), rm.size());
    int np = 0;
    for (auto* r : reports) {
      NimBLERemoteDescriptor* ref = r->getDescriptor(NimBLEUUID((uint16_t)0x2908));
      std::string rr;
      if (ref) { NimBLEAttValue v = ref->readValue(); rr.assign((const char*)v.data(), v.length()); }
      if (rr.size() < 2 || rr[1] != 1) continue;          // rapports d'entree seulement
      for (auto& d : defs) if (d.rid == (uint8_t)rr[0] || (defs.size() == 1 && d.rid == 0)) {
        PadSub ps; ps.ch = r; ps.d = d; memset(ps.last, 0xFF, 4);
        { Lock l; pads.push_back(ps); }
        if (r->subscribe(true, onPad)) np++;
        break;
      }
    }
    if (np) kind = "manette (" + String(defs[0].x.size ? "manche" : "") + (defs[0].hat.size ? " croix" : "") + " " + String(defs[0].nbtn) + " boutons)";
    dbg("BLE %s : descripteur %u octets, %u manette(s), %d rapport(s) suivis", name.c_str(), (unsigned)rm.size(), (unsigned)defs.size(), np);
  }
  if (!kind.length()) {                                   // repli : caracteristiques "Report"
    int ok2 = 0;
    for (auto* r : reports) if (r->subscribe(true, onReport)) ok2++;
    if (ok2) kind = "HID (rapports, best effort)";
  }
  if (!kind.length()) { c->disconnect(); NimBLEDevice::deleteClient(c); setStatus("Aucun rapport HID utilisable sur " + name); return; }

  Lock l;
  conns.push_back({c, s, name, kind, true});
  status = "Connecté : " + name + " (" + kind + ")";
}

static void forgetDev(const String& s) {
  // deconnexion eventuelle
  NimBLEClient* cl = nullptr;
  { Lock l; for (auto& c : conns) if (c.s == s && c.alive) cl = c.cl; }
  if (cl) cl->disconnect();
  bool done = false;
  { Lock l; for (auto& f : found) if (f.s == s) { NimBLEDevice::deleteBond(f.a); f.bonded = false; done = true; } }
  if (!done) {
    int n = NimBLEDevice::getNumBonds();
    for (int i = 0; i < n; i++) {
      NimBLEAddress b = NimBLEDevice::getBondedAddress(i);
      if (String(b.toString().c_str()) == s) { NimBLEDevice::deleteBond(b); done = true; break; }
    }
  }
  setStatus(done ? "Appairage supprimé" : "Appareil inconnu");
}

static void autoReconnect() {
  if (NimBLEDevice::getNumBonds() == 0) return;
  { Lock l; int alive = 0; for (auto& c : conns) if (c.alive) alive++; if (alive >= 2 || alive >= (int)NimBLEDevice::getNumBonds()) return; }   // tout le monde est la : pas de scan (il gene le Wi-Fi)
  doScan(4);
  std::vector<String> todo;
  { Lock l; for (auto& f : found) if (f.bonded) todo.push_back(f.s); }
  for (auto& s : todo) connectDev(s);
}

static void purgeDead() {
  std::vector<NimBLEClient*> dead;
  {
    Lock l;
    for (size_t i = 0; i < conns.size();) {
      if (!conns[i].alive) { dead.push_back(conns[i].cl); conns.erase(conns.begin() + i); }
      else i++;
    }
  }
  for (auto* c : dead) NimBLEDevice::deleteClient(c);
}

static void bleTask(void*) {
  NimBLEDevice::init("PicoCPC-ESP32");
  NimBLEDevice::setSecurityAuth(true, false, true);        // bonding, sans MITM, Secure Connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);  // le code s'affiche sur la page web
  NimBLEDevice::setSecurityPasskey(BLE_PASSKEY);
  NimBLEDevice::setPower(ESP_PWR_LVL_P6);
  setStatus("Prêt");

  uint32_t lastAuto = millis();
  for (;;) {
    Cmd c;
    if (xQueueReceive(cmdQ, &c, pdMS_TO_TICKS(1000)) == pdTRUE) {
      String a = c.a;
      switch (c.t) {
        case 1: doScan(5); break;
        case 2: connectDev(a); break;
        case 3: forgetDev(a); break;
      }
      lastAuto = millis();
    } else {
      purgeDead();
      if (millis() - lastAuto > 20000) { lastAuto = millis(); autoReconnect(); }
    }
  }
}

// ---------------------------------------------------------------- API
void bleBegin() {
  mtx = xSemaphoreCreateMutex();
  inQ = xQueueCreate(64, sizeof(InputEvt));
  cmdQ = xQueueCreate(8, sizeof(Cmd));
  xTaskCreatePinnedToCore(bleTask, "ble", 10240, nullptr, 1, nullptr, 0);
}

static void post(uint8_t t, const String& a) {
  Cmd c{t, {0}};
  strncpy(c.a, a.c_str(), sizeof(c.a) - 1);
  xQueueSend(cmdQ, &c, 0);
}
void bleScan() { post(1, ""); }
void bleConnect(const String& addr) { post(2, addr); }
void bleForget(const String& addr) { post(3, addr); }

bool blePop(InputEvt& e) { return inQ && xQueueReceive(inQ, &e, 0) == pdTRUE; }

String bleJson() {
  Lock l;
  String j = "{\"status\":\"" + esc(status) + "\",\"scanning\":" + (scanning ? "true" : "false") +
             ",\"pin\":" + String(BLE_PASSKEY) + ",\"devices\":[";
  bool first = true;
  for (auto& c : conns) {
    if (!c.alive) continue;
    if (!first) j += ',';
    first = false;
    j += "{\"addr\":\"" + c.s + "\",\"name\":\"" + esc(c.name) + "\",\"connected\":true,\"bonded\":true,\"hid\":true,\"kind\":\"" + esc(c.kind) + "\"}";
  }
  for (auto& f : found) {
    bool conn = false;
    for (auto& c : conns) if (c.alive && c.s == f.s) conn = true;
    if (conn) continue;
    if (!first) j += ',';
    first = false;
    j += "{\"addr\":\"" + f.s + "\",\"name\":\"" + esc(f.name) + "\",\"rssi\":" + String(f.rssi) +
         ",\"connected\":false,\"bonded\":" + (f.bonded ? "true" : "false") + ",\"hid\":" + (f.hid ? "true" : "false") + "}";
  }
  j += "]}";
  return j;
}
