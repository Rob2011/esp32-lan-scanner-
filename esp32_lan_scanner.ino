/*
 * ESP32 LAN Device Scanner  ->  REST / JSON  ->  Homey Pro
 * ----------------------------------------------------------------------------
 * Scant periodiek het lokale subnet via ARP, houdt per MAC-adres bij:
 *   - huidig IP
 *   - status (online / offline)
 *   - first seen   (eerste keer ooit gezien)
 *   - last seen    (laatste keer online gezien, datum + tijd)
 *   - online sinds + huidige online-duur
 *   - totale online-tijd (cumulatief over sessies)
 *
 * De lijst wordt aangeboden als JSON via een REST-interface:
 *   GET /            -> simpele statuspagina (HTML)
 *   GET /devices     -> volledige lijst (JSON)  <-- gebruik deze in Homey
 *   GET /online      -> alleen online apparaten (JSON)
 *   GET /status      -> scanner-status (JSON)
 *   GET /scan        -> forceer direct een nieuwe scan
 *
 * Persistente opslag in LittleFS zodat first/last seen een herstart overleven.
 *
 * Benodigde libraries (Arduino IDE -> Library Manager):
 *   - ArduinoJson  (v7.x, door Benoit Blanchon)
 * Board: "ESP32 Dev Module" (arduino-esp32 core 2.x of 3.x)
 * ----------------------------------------------------------------------------
 */

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <time.h>
#include <map>
#include <set>

// lwIP / esp-netif: nodig om ARP-requests te sturen en de ARP-tabel te lezen
extern "C" {
  #include "lwip/etharp.h"
  #include "lwip/netif.h"
  #include "lwip/tcpip.h"           // LOCK_TCPIP_CORE() / UNLOCK_TCPIP_CORE()
  #include "esp_netif.h"
  #include "esp_netif_net_stack.h"
}

// ============================== CONFIG =====================================
const char* WIFI_SSID     = "JOUW_WIFI_NAAM";
const char* WIFI_PASSWORD = "JOUW_WIFI_WACHTWOORD";

// Vaste hostnaam (handig om de ESP32 terug te vinden in je router)
const char* HOSTNAME      = "esp32-lanscanner";

// Tijdzone Nederland (CET/CEST met automatische zomertijd) + NTP-servers
const char* TZ_INFO       = "CET-1CEST,M3.5.0,M10.5.0/3";
const char* NTP_SERVER_1  = "time.nl";
const char* NTP_SERVER_2  = "pool.ntp.org";

// Scan-gedrag
const uint32_t SCAN_INTERVAL_MS     = 60000;   // hoe vaak een volledige scan (ms)
const uint8_t  BATCH_SIZE           = 5;       // ARP-requests per batch (ARP-tabel = 10 entries)
const uint16_t ARP_WAIT_MS          = 120;     // wachttijd op ARP-antwoord per batch (ms)
const uint8_t  OFFLINE_AFTER_MISSES = 3;       // pas offline na X gemiste scans (debounce)
const uint32_t MAX_HOSTS            = 1024;    // veiligheidslimiet bij groot subnet
const uint32_t SAVE_MIN_INTERVAL_MS = 300000;  // sla hooguit 1x per 5 min op (flash-slijtage)

// Optioneel: geef bekende MAC-adressen een vriendelijke naam (UPPERCASE, met dubbele punten)
std::map<String, String> knownNames = {
  // { "AA:BB:CC:DD:EE:FF", "iPhone Jan" },
  // { "11:22:33:44:55:66", "Smart TV woonkamer" },
};
// ===========================================================================

WebServer server(80);

struct Device {
  String   mac;
  String   ip;
  String   mdnsName;           // naam via mDNS (indien gevonden)
  bool     online;
  time_t   firstSeen;          // epoch: eerste keer ooit gezien
  time_t   lastSeen;           // epoch: laatste keer online gezien
  time_t   onlineSince;        // epoch: start huidige online-sessie
  uint32_t totalOnlineSeconds; // cumulatief over afgesloten sessies
  uint8_t  misses;             // opeenvolgende gemiste scans
};

std::map<String, Device> devices;     // key = MAC
std::set<String>         seenThisScan;
bool mdnsReady = false;

// Scanner state machine
enum ScanPhase { SCAN_IDLE, SCAN_SEND, SCAN_WAIT, SCAN_READ };
ScanPhase scanPhase = SCAN_IDLE;
uint32_t  scanCursor = 0;        // huidige host (linear formaat)
uint32_t  scanBroadcast = 0;     // broadcast-adres (linear)
uint32_t  batchLinear[BATCH_SIZE];
int       batchCount = 0;
unsigned long batchSentAt = 0;
unsigned long nextScanDue = 0;
time_t    lastScanEpoch = 0;
bool      scanInProgress = false;

bool      dirty = false;         // wijzigingen die opgeslagen moeten worden
unsigned long lastSaveMs = 0;
unsigned long bootMs = 0;

// --------------------------- Hulpfuncties ----------------------------------

// IPAddress <-> "linear" uint32 (octet0 = MSB) puur voor het aftellen van hosts.
// Let op: voor lwIP gebruiken we altijd (uint32_t)IPAddress, NIET deze linear vorm.
uint32_t toLinear(IPAddress a) {
  return ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | (uint32_t)a[3];
}
IPAddress fromLinear(uint32_t v) {
  return IPAddress((uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v);
}

String macStr(const uint8_t* m) {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  return String(b);
}

bool timeIsValid() {
  return time(nullptr) > 1600000000; // > sep 2020 => NTP is gesynchroniseerd
}

String isoTime(time_t t) {
  if (t <= 0) return "";
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[25];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tmv);
  return String(buf);
}

String humanDuration(uint32_t s) {
  uint32_t d = s / 86400; s %= 86400;
  uint32_t h = s / 3600;  s %= 3600;
  uint32_t m = s / 60;    s %= 60;
  String r;
  if (d) r += String(d) + "d ";
  if (h || d) r += String(h) + "h ";
  r += String(m) + "m " + String(s) + "s";
  return r;
}

uint32_t currentOnlineSeconds(const Device& d) {
  if (!d.online || d.onlineSince <= 0) return 0;
  time_t now = time(nullptr);
  return (now > d.onlineSince) ? (uint32_t)(now - d.onlineSince) : 0;
}

String friendlyName(const String& mac) {
  auto it = knownNames.find(mac);
  return (it != knownNames.end()) ? it->second : String("");
}

// De lwIP netif van de WiFi-station interface ophalen.
struct netif* getStaNetif() {
  esp_netif_t* en = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!en) return nullptr;
  return (struct netif*) esp_netif_get_netif_impl(en);
}

// --------------------------- Persistentie ----------------------------------

void saveDevices() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (auto& kv : devices) {
    Device& d = kv.second;
    JsonObject o = arr.add<JsonObject>();
    o["mac"]         = d.mac;
    o["ip"]          = d.ip;
    o["mdns"]        = d.mdnsName;
    o["online"]      = d.online;
    o["firstSeen"]   = (int64_t)d.firstSeen;
    o["lastSeen"]    = (int64_t)d.lastSeen;
    o["onlineSince"] = (int64_t)d.onlineSince;
    o["total"]       = d.totalOnlineSeconds;
  }
  File f = LittleFS.open("/devices.json", "w");
  if (!f) { Serial.println("[FS] kon /devices.json niet openen voor schrijven"); return; }
  serializeJson(doc, f);
  f.close();
}

void loadDevices() {
  if (!LittleFS.exists("/devices.json")) return;
  File f = LittleFS.open("/devices.json", "r");
  if (!f) return;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) { Serial.printf("[FS] JSON-fout: %s\n", err.c_str()); return; }
  for (JsonObject o : doc.as<JsonArray>()) {
    Device d;
    d.mac               = o["mac"].as<String>();
    d.ip                = o["ip"].as<String>();
    d.mdnsName          = o["mdns"] | "";
    d.online            = o["online"] | false;
    d.firstSeen         = (time_t)(o["firstSeen"].as<int64_t>());
    d.lastSeen          = (time_t)(o["lastSeen"].as<int64_t>());
    d.onlineSince       = (time_t)(o["onlineSince"].as<int64_t>());
    d.totalOnlineSeconds= o["total"] | 0;
    d.misses            = 0;
    if (d.mac.length()) devices[d.mac] = d;
  }
  Serial.printf("[FS] %u apparaten geladen\n", (unsigned)devices.size());
}

// --------------------------- Scan-logica -----------------------------------

void recordSeen(const String& mac, const String& ip, time_t now) {
  seenThisScan.insert(mac);
  auto it = devices.find(mac);
  if (it == devices.end()) {
    Device d;
    d.mac = mac; d.ip = ip; d.online = true;
    d.firstSeen = now; d.lastSeen = now; d.onlineSince = now;
    d.totalOnlineSeconds = 0; d.misses = 0;
    devices[mac] = d;
    dirty = true;
    Serial.printf("[NIEUW] %s  %s\n", mac.c_str(), ip.c_str());
  } else {
    Device& d = it->second;
    d.ip = ip;
    d.lastSeen = now;
    d.misses = 0;
    if (!d.online) {            // kwam net weer online -> nieuwe sessie
      d.online = true;
      d.onlineSince = now;
      dirty = true;
      Serial.printf("[ONLINE] %s  %s\n", mac.c_str(), ip.c_str());
    }
  }
}

void startScan() {
  IPAddress ip   = WiFi.localIP();
  IPAddress mask = WiFi.subnetMask();
  uint32_t base  = toLinear(ip) & toLinear(mask);
  uint32_t bcast = base | (~toLinear(mask));

  if ((bcast - base) > MAX_HOSTS + 1) bcast = base + MAX_HOSTS + 1; // cap

  scanBroadcast = bcast;
  scanCursor    = base + 1;   // sla netwerk-adres over
  seenThisScan.clear();
  scanInProgress = true;
  scanPhase = SCAN_SEND;
}

// API-verschil tussen core-versies: oudere cores hebben MDNS.IP()/hostname(),
// nieuwere (3.x/4.x) hebben MDNS.address()/instanceName().
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  #define MDNS_ADDR(i)  MDNS.address(i)
  #define MDNS_NAME(i)  (MDNS.instanceName(i).length() ? MDNS.instanceName(i) : MDNS.hostname(i))
#else
  #define MDNS_ADDR(i)  MDNS.IP(i)
  #define MDNS_NAME(i)  MDNS.hostname(i)
#endif

// mDNS: vraag per scan EEN servicetype op (blokkeert ~1s) en roteer door de
// lijst. Koppelt de gevonden naam op IP-adres aan een bekend apparaat.
void mdnsQueryRotate() {
  if (!mdnsReady) return;
  static const char* SVCS[] = {
    "googlecast", "airplay", "raop", "companion-link", "spotify-connect",
    "sonos", "ipp", "printer", "http", "workstation", "smb", "hap"
  };
  static const int NSVC = sizeof(SVCS) / sizeof(SVCS[0]);
  static int svcIdx = 0;
  const char* svc = SVCS[svcIdx];
  svcIdx = (svcIdx + 1) % NSVC;

  int n = MDNS.queryService(svc, "tcp");   // ~1s timeout, blokkerend
  Serial.printf("[mDNS] %s._tcp -> %d resultaten\n", svc, n);
  for (int i = 0; i < n; i++) {
    IPAddress ip = MDNS_ADDR(i);
    String nm;
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
    nm = MDNS.txt(i, "fn");                       // vriendelijke naam (Chromecast e.d.)
    if (!nm.length()) nm = MDNS.instanceName(i);  // anders de instance-naam
    if (!nm.length()) nm = MDNS.hostname(i);      // anders de hostnaam
#else
    nm = MDNS.hostname(i);
#endif
    Serial.printf("   [%d] naam='%s' ip=%s\n", i, nm.c_str(), ip.toString().c_str());
    if ((uint32_t)ip == 0) continue;
    String ipStr = ip.toString();
    nm.replace(".local.", "");
    nm.replace(".local", "");
    nm.trim();
    if (!nm.length()) continue;
    for (auto& kv : devices) {
      if (kv.second.ip == ipStr) {
        if (kv.second.mdnsName != nm) { kv.second.mdnsName = nm; dirty = true; }
        break;
      }
    }
  }
}

void finalizeScan() {
  time_t now = time(nullptr);
  for (auto& kv : devices) {
    Device& d = kv.second;
    if (seenThisScan.count(d.mac)) continue;     // is gezien -> al verwerkt
    if (d.online) {
      d.misses++;
      if (d.misses >= OFFLINE_AFTER_MISSES) {
        d.online = false;
        if (d.lastSeen > d.onlineSince)
          d.totalOnlineSeconds += (uint32_t)(d.lastSeen - d.onlineSince);
        dirty = true;
        Serial.printf("[OFFLINE] %s (laatst gezien %s)\n", d.mac.c_str(), isoTime(d.lastSeen).c_str());
      }
    }
  }

  mdnsQueryRotate();   // één servicetype per sweep ophalen

  lastScanEpoch  = now;
  scanInProgress = false;
  nextScanDue    = millis() + SCAN_INTERVAL_MS;
  scanPhase      = SCAN_IDLE;

  if (dirty && (millis() - lastSaveMs > SAVE_MIN_INTERVAL_MS)) {
    saveDevices();
    dirty = false;
    lastSaveMs = millis();
  }
}

void scannerTick() {
  if (WiFi.status() != WL_CONNECTED) return;

  switch (scanPhase) {

    case SCAN_IDLE:
      if ((long)(millis() - nextScanDue) >= 0) startScan();
      break;

    case SCAN_SEND: {
      uint32_t self = (uint32_t)WiFi.localIP();
      batchCount = 0;
      // Stel eerst de batch samen (geen lwIP-calls)
      while (batchCount < BATCH_SIZE && scanCursor < scanBroadcast) {
        IPAddress hostIp = fromLinear(scanCursor++);
        if ((uint32_t)hostIp == self) continue;     // sla onszelf over
        batchLinear[batchCount++] = toLinear(hostIp);
      }
      if (batchCount == 0) { finalizeScan(); break; }
      // Verstuur de ARP-requests met de TCPIP core lock vast (verplicht!)
      struct netif* nif = getStaNetif();
      if (nif) {
        LOCK_TCPIP_CORE();
        for (int i = 0; i < batchCount; i++) {
          ip4_addr_t target; target.addr = (uint32_t)fromLinear(batchLinear[i]);
          etharp_request(nif, &target);
        }
        UNLOCK_TCPIP_CORE();
      }
      batchSentAt = millis();
      scanPhase = SCAN_WAIT;
    } break;

    case SCAN_WAIT:
      if (millis() - batchSentAt >= ARP_WAIT_MS) scanPhase = SCAN_READ;
      break;

    case SCAN_READ: {
      struct netif* nif = getStaNetif();
      time_t now = time(nullptr);
      for (int i = 0; i < batchCount; i++) {
        IPAddress hostIp = fromLinear(batchLinear[i]);
        ip4_addr_t target; target.addr = (uint32_t)hostIp;
        struct eth_addr* eth = nullptr;
        const ip4_addr_t* ipr = nullptr;
        uint8_t mac[6];
        bool found = false;
        if (nif) {
          // ARP-tabel lezen onder de lock; MAC meteen kopieren want de
          // pointer wijst in de tabel die daarna weer kan wijzigen.
          LOCK_TCPIP_CORE();
          if (etharp_find_addr(nif, &target, &eth, &ipr) >= 0 && eth) {
            memcpy(mac, eth->addr, 6);
            found = true;
          }
          UNLOCK_TCPIP_CORE();
        }
        if (found) recordSeen(macStr(mac), hostIp.toString(), now);  // heap-werk buiten de lock
      }
      if (scanCursor >= scanBroadcast) finalizeScan();
      else scanPhase = SCAN_SEND;
    } break;
  }
}

// --------------------------- JSON / REST -----------------------------------

void buildDeviceObject(JsonObject o, const Device& d) {
  o["mac"]                 = d.mac;
  o["mdns"]                = d.mdnsName;
  o["name"]                = d.mdnsName.length() ? d.mdnsName : friendlyName(d.mac);
  o["ip"]                  = d.ip;
  o["online"]              = d.online;
  o["first_seen"]          = isoTime(d.firstSeen);
  o["first_seen_epoch"]    = (int64_t)d.firstSeen;
  o["last_seen"]           = isoTime(d.lastSeen);
  o["last_seen_epoch"]     = (int64_t)d.lastSeen;
  uint32_t cur = currentOnlineSeconds(d);
  o["online_since"]        = d.online ? isoTime(d.onlineSince) : "";
  o["online_duration_s"]   = cur;
  o["online_duration"]     = d.online ? humanDuration(cur) : "";
  o["total_online_s"]      = d.totalOnlineSeconds + cur;
}

void sendDevices(bool onlyOnline) {
  JsonDocument doc;
  JsonObject scanner = doc["scanner"].to<JsonObject>();
  scanner["ip"]            = WiFi.localIP().toString();
  scanner["gateway"]       = WiFi.gatewayIP().toString();
  scanner["subnet"]        = WiFi.subnetMask().toString();
  scanner["hostname"]      = HOSTNAME;
  scanner["uptime_s"]      = (millis() - bootMs) / 1000;
  scanner["last_scan"]     = isoTime(lastScanEpoch);
  scanner["time_synced"]   = timeIsValid();

  int total = 0, online = 0;
  JsonArray arr = doc["devices"].to<JsonArray>();
  for (auto& kv : devices) {
    const Device& d = kv.second;
    total++;
    if (d.online) online++;
    if (onlyOnline && !d.online) continue;
    buildDeviceObject(arr.add<JsonObject>(), d);
  }
  scanner["device_count"] = total;
  scanner["online_count"] = online;

  String out;
  serializeJson(doc, out);
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", out);
}

void handleStatus() {
  JsonDocument doc;
  doc["ip"]           = WiFi.localIP().toString();
  doc["hostname"]     = HOSTNAME;
  doc["uptime_s"]     = (millis() - bootMs) / 1000;
  doc["last_scan"]    = isoTime(lastScanEpoch);
  doc["scanning"]     = scanInProgress;
  doc["time_synced"]  = timeIsValid();
  doc["device_count"] = (int)devices.size();
  int online = 0; for (auto& kv : devices) if (kv.second.online) online++;
  doc["online_count"] = online;
  doc["rssi"]         = WiFi.RSSI();
  doc["free_heap"]    = ESP.getFreeHeap();
  String out; serializeJson(doc, out);
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", out);
}

void handleRoot() {
  int online = 0; for (auto& kv : devices) if (kv.second.online) online++;
  String html = "<!doctype html><html><head><meta charset='utf-8'>"
                "<title>ESP32 LAN Scanner</title>"
                "<style>body{font-family:sans-serif;margin:2rem;max-width:640px}"
                "code{background:#eee;padding:2px 6px;border-radius:4px}</style></head><body>";
  html += "<h1>ESP32 LAN Scanner</h1>";
  html += "<p>IP: <b>" + WiFi.localIP().toString() + "</b><br>";
  html += "Apparaten bekend: <b>" + String((int)devices.size()) + "</b> &middot; ";
  html += "online: <b>" + String(online) + "</b><br>";
  html += "Laatste scan: <b>" + isoTime(lastScanEpoch) + "</b></p>";
  html += "<h3>REST endpoints</h3><ul>";
  html += "<li><a href='/devices'><code>/devices</code></a> &ndash; alles (JSON)</li>";
  html += "<li><a href='/online'><code>/online</code></a> &ndash; alleen online (JSON)</li>";
  html += "<li><a href='/status'><code>/status</code></a> &ndash; scannerstatus (JSON)</li>";
  html += "<li><a href='/scan'><code>/scan</code></a> &ndash; nu scannen</li></ul>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}

void handleScanNow() {
  nextScanDue = millis();
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", "{\"ok\":true,\"msg\":\"scan ingepland\"}");
}

// ------------------------------- Setup -------------------------------------

void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setSleep(false);                 // geen modem-sleep -> stabieler ARP
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("[WiFi] verbinden");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 30000) {
    delay(300); Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("[WiFi] verbonden, IP=%s, masker=%s\n",
                  WiFi.localIP().toString().c_str(), WiFi.subnetMask().toString().c_str());
  else
    Serial.println("[WiFi] GEEN verbinding (probeer opnieuw in loop)");
}

void setup() {
  Serial.begin(115200);
  delay(200);
  bootMs = millis();

  if (!LittleFS.begin(true)) Serial.println("[FS] LittleFS mount mislukt");
  else loadDevices();

  connectWiFi();

  if (WiFi.status() == WL_CONNECTED && MDNS.begin(HOSTNAME)) {
    mdnsReady = true;
    MDNS.addService("http", "tcp", 80);   // adverteer onszelf (zoals jouw code)
    Serial.println("[mDNS] gestart en geadverteerd als " + String(HOSTNAME) + ".local");
  } else {
    Serial.println("[mDNS] starten mislukt");
  }

  configTzTime(TZ_INFO, NTP_SERVER_1, NTP_SERVER_2);
  Serial.print("[NTP] tijd synchroniseren");
  uint32_t t0 = millis();
  while (!timeIsValid() && millis() - t0 < 10000) { delay(300); Serial.print("."); }
  Serial.println();
  if (timeIsValid()) Serial.printf("[NTP] tijd: %s\n", isoTime(time(nullptr)).c_str());

  server.on("/",        handleRoot);
  server.on("/devices", [](){ sendDevices(false); });
  server.on("/online",  [](){ sendDevices(true);  });
  server.on("/status",  handleStatus);
  server.on("/scan",    handleScanNow);
  server.begin();
  Serial.println("[HTTP] server gestart op poort 80");

  nextScanDue = millis() + 2000;        // eerste scan kort na boot
}

void loop() {
  // WiFi reconnect
  static unsigned long lastWifiCheck = 0;
  if (WiFi.status() != WL_CONNECTED && millis() - lastWifiCheck > 5000) {
    lastWifiCheck = millis();
    Serial.println("[WiFi] herverbinden...");
    WiFi.reconnect();
  }

  server.handleClient();   // blijft altijd responsief (scan is non-blocking)
  scannerTick();
}
