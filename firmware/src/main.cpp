#include <ESP8266WiFi.h>
#include <WiFiManager.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Ticker.h>
#include <ESP8266Ping.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecure.h>

// Pini po plosci - preklaplja se z build_flags v platformio.ini (-DBOARD_...).
#if defined(BOARD_SONOFF_BASIC)
  // Standardni Sonoff-Basic-kompatibilni razpored znotraj kitajskih vticnic.
  // UGANJENO, NE POTRJENO za konkreten kos - preveri pred prvim priklopom
  // na mains (rele ob napacnem pinu lahko ostane trajno vklopljen/izklopljen).
  #define RELAY_PIN 12
  #define STATUS_LED_PIN 13
  #define STATUS_LED_ACTIVE_LOW true   // Sonoff LED-ji so po navadi aktivno-NIZKO
  #define RELAY_ACTIVE_LOW false       // rele modul navadno sprozi na HIGH
  #define CONFIG_TRIGGER_PIN 0         // fizicni gumb na vticnici (GPIO0/FLASH)
#else  // BOARD_D1_MINI_DEV - razvoj na mizi, brez pravega mains-releja
  #define RELAY_PIN 5    // D1
  #define STATUS_LED_PIN 2  // vgrajena LED na D1 mini (GPIO2)
  #define STATUS_LED_ACTIVE_LOW true
  #define RELAY_ACTIVE_LOW false
  #define CONFIG_TRIGGER_PIN 0  // D3 - zunanji gumb z external pull-up
#endif

#define CONFIG_FILE "/config.json"
#define EVENT_LOG_FILE "/log.txt"
#define EVENT_LOG_MAX_BYTES (20UL * 1024UL)

#define WIFI_PORTAL_AP_NAME "ESP-PowerGuard-Setup"
#define WIFI_PORTAL_AP_PASS "nastavitev"  // min. 8 znakov za WPA2

#define HEALTH_CHECK_INTERVAL_MS (15UL * 1000UL)  // kako pogosto preverjamo cilj
#define WIFI_RETRY_INTERVAL_MS 15000

// ---------------- Optional DNS-failover extension (only relevant if you're
// using this ESP to watch over a remote server behind your own domain, not
// just a local device) ----------------
// These 6 values are NOT secrets by themselves (a Cloudflare zone id/record
// id are only useful together with the API token below, which IS a secret
// and is never hardcoded - see cfApiToken). They ARE specific to one real
// deployment though, so replace every placeholder below with your own
// before building - do not publish your own real values here if you fork
// this. If you don't use this feature at all, leave cfApiToken empty via
// the WiFiManager portal and this entire code path stays a no-op (see
// checkHomeFailover()) - you don't need to touch these defines either way.
#define FAILOVER_STATE_FILE "/failover.json"
#define CF_ZONE_ID "YOUR_CLOUDFLARE_ZONE_ID"
#define CF_RECORD_ID "YOUR_CLOUDFLARE_DNS_RECORD_ID"
#define CF_RECORD_NAME "your.domain.example"
#define HOME_CHECK_URL "https://your.domain.example/"
#define MIRROR_CNAME_TARGET "mirror.your-domain.example"
#define HOME_FAILBACK_IP "203.0.113.1"
#define HOME_CHECK_INTERVAL_MS (30UL * 1000UL)

ESP8266WebServer localWeb(80);
Ticker ledBlinker;

// --- Nastavljivi parametri (shranjeni v /config.json, nastavljivi prek WiFiManager portala) ---
char pingTarget[64] = "8.8.8.8";      // domena ali lokalni IP ciljnega streznika
char deviceId[32] = "guard_1";        // ime te enote - tudi mDNS ime: <deviceId>.local
char apiKey[32] = "";                 // deli ga app/dashboard za /reset klic; prazno = /reset ni zascuten (samo za razvoj!)
uint32_t watchdogTimeoutSec = 120;    // ce cilj ni dosegljiv toliko casa zapored, sprozi power-cycle
uint32_t cycleOffSec = 15;            // kako dolgo je napajanje izklopljeno med power-cyclom
uint32_t graceAfterPowerOnSec = 180;  // po vklopu pocakaj toliko, preden spet zacnemo presojati (cas za boot streznika)

// --- CM Relay DNS-failover (prazno cfApiToken = funkcija izklopljena, glej checkHomeFailover()) ---
char cfApiToken[72] = "";       // Cloudflare API token, DNS Write only za tvojo zono
char mirror57LastIp[16] = "";   // IP 57, ki ga je 57 SAM nazadnje sporocil prek /mirror_announce (glej handleMirrorAnnounce()) - ne nastavljivo prek portala, samo v pomnilniku
char mirror57Secret[56] = "";   // deljen kljuc za /api/v1/ops/mirror_toggle.php na 57
uint32_t homeFailoverTimeoutMin = 12;  // dom nedosegljiv toliko minut zapored -> failover
uint32_t homeRecoveryTimeoutMin = 3;   // dom spet dosegljiv toliko minut zapored -> avtomatski fail-back

bool shouldSaveConfig = false;
bool forcePortalRequested = false;
bool littleFsReady = false;

unsigned long lastHealthCheckMs = 0;
unsigned long lastWifiRetryMs = 0;
unsigned long firstFailMs = 0;      // 0 = trenutno brez neuspehov
bool lastCheckOk = true;

// --- CM Relay DNS-failover stanje ---
unsigned long lastHomeCheckMs = 0;
unsigned long homeDownSinceMs = 0;  // 0 = trenutno ni neprekinjenega izpada
unsigned long homeUpSinceMs = 0;    // 0 = trenutno ni neprekinjene razpolozljivosti
bool homeFailoverActive = false;    // perzistira v /failover.json, da po nakljucnem reboot-u med izpadom ne klicemo Cloudflare znova po nepotrebnem

enum GuardState { STATE_NORMAL, STATE_POWER_OFF, STATE_GRACE };
GuardState state = STATE_NORMAL;
unsigned long stateEnteredMs = 0;

// ---------------- LED pomozne funkcije ----------------
void ledOff() { digitalWrite(STATUS_LED_PIN, STATUS_LED_ACTIVE_LOW ? HIGH : LOW); }
void ledOn() { digitalWrite(STATUS_LED_PIN, STATUS_LED_ACTIVE_LOW ? LOW : HIGH); }
void ledToggle() { digitalWrite(STATUS_LED_PIN, !digitalRead(STATUS_LED_PIN)); }
// Tri razlicne hitrosti utripanja - namerno locene, da se vizualno NE da
// zamenjati "samo se WiFi nastavlja" z "rele je dejansko izklopil napajanje"
// (prej sta oba stanja uporabljala isto hitro utripanje, kar je zgledalo
// kot navaden reset naprave namesto pravega power-cycla, najdeno 2026-12-09).
void ledBlinkApMode() { ledBlinker.attach(1.0, ledToggle); }  // pocasi - WiFi config portal odprt, se NIC ni izklopljeno
void ledBlinkFast() { ledBlinker.attach(0.15, ledToggle); }   // hitro - rele JE izklopil napajanje (POWER_OFF)
void ledBlinkSlow() { ledBlinker.attach(0.6, ledToggle); }    // srednje - GRACE, cakanje po vklopu
void ledStopBlink() { ledBlinker.detach(); ledOff(); }

// ---------------- Log (enak vzorec kot access-control projekt) ----------------
void logEvent(const String &msg) {
  String line = "[" + String(millis() / 1000) + "s] " + msg;
  Serial.println(line);
  if (!littleFsReady) return;
  if (LittleFS.exists(EVENT_LOG_FILE) && LittleFS.open(EVENT_LOG_FILE, "r").size() > EVENT_LOG_MAX_BYTES) {
    LittleFS.remove(EVENT_LOG_FILE);
  }
  File f = LittleFS.open(EVENT_LOG_FILE, "a");
  if (!f) return;
  f.println(line);
  f.close();
}

void dumpLogToSerial() {
  if (!LittleFS.exists(EVENT_LOG_FILE)) {
    Serial.println("--- ni predhodnega loga ---");
    return;
  }
  File f = LittleFS.open(EVENT_LOG_FILE, "r");
  if (!f) return;
  Serial.println("--- dosedanji log ---");
  while (f.available()) Serial.write(f.read());
  Serial.println("--- konec loga, nadaljujem v zivo ---");
  f.close();
}

// ---------------- Konfiguracija na LittleFS (ESP8266 nima Preferences kot ESP32) ----------------
void loadConfig() {
  if (!LittleFS.exists(CONFIG_FILE)) {
    Serial.println("Ni shranjene konfiguracije (prvi zagon?) - uporabljam privzete vrednosti.");
    return;
  }
  File f = LittleFS.open(CONFIG_FILE, "r");
  if (!f) return;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) {
    Serial.println("Napaka pri branju config.json - ignoriram, ostanejo privzete vrednosti.");
    return;
  }
  strlcpy(pingTarget, doc["pingTarget"] | pingTarget, sizeof(pingTarget));
  strlcpy(deviceId, doc["deviceId"] | deviceId, sizeof(deviceId));
  strlcpy(apiKey, doc["apiKey"] | apiKey, sizeof(apiKey));
  watchdogTimeoutSec = doc["watchdogTimeoutSec"] | watchdogTimeoutSec;
  cycleOffSec = doc["cycleOffSec"] | cycleOffSec;
  graceAfterPowerOnSec = doc["graceAfterPowerOnSec"] | graceAfterPowerOnSec;
  strlcpy(cfApiToken, doc["cfApiToken"] | cfApiToken, sizeof(cfApiToken));
  strlcpy(mirror57Secret, doc["mirror57Secret"] | mirror57Secret, sizeof(mirror57Secret));
  homeFailoverTimeoutMin = doc["homeFailoverTimeoutMin"] | homeFailoverTimeoutMin;
  homeRecoveryTimeoutMin = doc["homeRecoveryTimeoutMin"] | homeRecoveryTimeoutMin;
}

void saveConfig() {
  JsonDocument doc;
  doc["pingTarget"] = pingTarget;
  doc["deviceId"] = deviceId;
  doc["apiKey"] = apiKey;
  doc["watchdogTimeoutSec"] = watchdogTimeoutSec;
  doc["cycleOffSec"] = cycleOffSec;
  doc["graceAfterPowerOnSec"] = graceAfterPowerOnSec;
  doc["cfApiToken"] = cfApiToken;
  doc["mirror57Secret"] = mirror57Secret;
  doc["homeFailoverTimeoutMin"] = homeFailoverTimeoutMin;
  doc["homeRecoveryTimeoutMin"] = homeRecoveryTimeoutMin;
  File f = LittleFS.open(CONFIG_FILE, "w");
  if (!f) return;
  serializeJson(doc, f);
  f.close();
  Serial.println("Konfiguracija shranjena.");
}

// Loceno od config.json, ker se spreminja avtomatsko med delovanjem (ne prek
// portala) - po nakljucnem reboot-u sredi izpada ne klicemo Cloudflare/57
// znova, ce je failover ze aktiven (PATCH bi bil sicer neskodljiv/idempotenten,
// a se s tem izognemo odvecnim klicem).
void loadFailoverState() {
  if (!LittleFS.exists(FAILOVER_STATE_FILE)) return;
  File f = LittleFS.open(FAILOVER_STATE_FILE, "r");
  if (!f) return;
  JsonDocument doc;
  if (deserializeJson(doc, f) == DeserializationError::Ok) {
    homeFailoverActive = doc["active"] | false;
  }
  f.close();
}

void saveFailoverState() {
  JsonDocument doc;
  doc["active"] = homeFailoverActive;
  File f = LittleFS.open(FAILOVER_STATE_FILE, "w");
  if (!f) return;
  serializeJson(doc, f);
  f.close();
}

// ---------------- Rele ----------------
void relayOn() { digitalWrite(RELAY_PIN, RELAY_ACTIVE_LOW ? LOW : HIGH); }
void relayOff() { digitalWrite(RELAY_PIN, RELAY_ACTIVE_LOW ? HIGH : LOW); }

// Vstop v power-cycle: napajanje TAKOJ izklopi, vklop pride pozneje v loop()
// prek neblokirajoce casovne zanke (ne delay() - mora ostati odziven na
// web/mDNS/WiFi med celotnim izklopnim oknom, ki je lahko dolgo).
void startPowerCycle(const String &reason) {
  relayOff();
  state = STATE_POWER_OFF;
  stateEnteredMs = millis();
  firstFailMs = 0;
  ledBlinkFast();
  logEvent("POWER-CYCLE sprozen: " + reason + " (izklop za " + String(cycleOffSec) + "s)");
}

const char *stateName() {
  return state == STATE_NORMAL ? "normal" : (state == STATE_POWER_OFF ? "power_off" : "grace");
}

// ---------------- Health check cilja ----------------
bool checkTargetReachable() {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (strlen(pingTarget) == 0) return true;  // brez nastavljenega cilja - nic ne nadzorujemo
  return Ping.ping(pingTarget, 2);  // 2 poskusa, privzet ESP8266Ping timeout
}

// ---------------- Lokalni JSON API za telefonsko app (brez centralnega streznika) ----------------
// Vsaka naprava je samozadostna - app jo klice neposredno na LAN-u (prek
// mDNS imena <deviceId>.local ali IP-ja), nic ne gre skozi vmesni streznik.
void handleStatusApi() {
  JsonDocument doc;
  doc["device"] = deviceId;
  doc["ip"] = WiFi.localIP().toString();
  doc["state"] = stateName();
  doc["target"] = pingTarget;
  doc["target_ok"] = lastCheckOk;
  doc["uptime_s"] = millis() / 1000;
  doc["watchdog_timeout_s"] = watchdogTimeoutSec;
  doc["cycle_off_s"] = cycleOffSec;
  doc["grace_s"] = graceAfterPowerOnSec;
  if (state == STATE_POWER_OFF || state == STATE_GRACE) {
    doc["state_elapsed_s"] = (millis() - stateEnteredMs) / 1000;
  }
  if (strlen(cfApiToken) > 0) {
    doc["cm_relay_failover_active"] = homeFailoverActive;
  }
  String body;
  serializeJson(doc, body);
  localWeb.sendHeader("Access-Control-Allow-Origin", "*");  // app tece kot lokalna/PWA stran, ne s tega izvora
  localWeb.send(200, "application/json", body);
}

// Rocni reset prek app-a. Preprost deljen kljuc namesto gesla/sej - naprava
// nima ure/uporabnikov, le ena akcija. Ce je apiKey prazen (razvoj), je
// klic brez zascite - OPOZORILO, nastavi kljuc pred uporabo na pravi vticnici.
void handleResetApi() {
  localWeb.sendHeader("Access-Control-Allow-Origin", "*");
  if (strlen(apiKey) > 0 && localWeb.arg("key") != String(apiKey)) {
    localWeb.send(403, "application/json", "{\"ok\":false,\"error\":\"napacen kljuc\"}");
    return;
  }
  startPowerCycle("rocni ukaz prek app-a");
  localWeb.send(200, "application/json", "{\"ok\":true}");
}

// 57 at the remote site sam periodicno (cron, glej README na 57) sporoca svoj
// trenutni LAN IP sem - glej toggleMirror57() za razlog, zakaj je smer
// obrnjena (ESP ne zna razresiti 57-jevega mDNS imena nazaj v IP). Isti
// deljen kljuc kot za Cloudflare/57-klice (mirror57Secret), da ni potreben
// se en.
void handleMirrorAnnounce() {
  localWeb.sendHeader("Access-Control-Allow-Origin", "*");
  if (strlen(mirror57Secret) == 0 || localWeb.arg("secret") != String(mirror57Secret)) {
    localWeb.send(403, "application/json", "{\"ok\":false,\"error\":\"napacen kljuc\"}");
    return;
  }
  strlcpy(mirror57LastIp, localWeb.arg("ip").c_str(), sizeof(mirror57LastIp));
  logEvent("57 je sporocil svoj IP: " + String(mirror57LastIp));
  localWeb.send(200, "application/json", "{\"ok\":true}");
}

// ---------------- Lokalna stran za vpogled (brez gesla, zaupanja vredno LAN) ----------------
void handleWebLog() {
  String html = "<pre>";
  html += "Naprava: " + String(deviceId) + " (" + String(deviceId) + ".local)\n";
  html += "WiFi: " + (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("ni povezan")) + "\n";
  html += "Cilj: " + String(pingTarget) + "\n";
  html += "Stanje: " + String(state == STATE_NORMAL ? "normalno" : (state == STATE_POWER_OFF ? "IZKLOP (power-cycle)" : "GRACE (cakanje po vklopu)")) + "\n";
  html += "Zadnje preverjanje cilja: " + String(lastCheckOk ? "OK" : "NEUSPESNO") + "\n";
  html += "Cas delovanja: " + String(millis() / 1000) + "s\n\n";
  html += "--- log ---\n";
  if (LittleFS.exists(EVENT_LOG_FILE)) {
    File f = LittleFS.open(EVENT_LOG_FILE, "r");
    while (f.available()) html += (char)f.read();
    f.close();
  } else {
    html += "(prazen)";
  }
  html += "</pre>";
  localWeb.send(200, "text/html; charset=utf-8", html);
}

// ---------------- PWA dashboard, servirana neposredno iz LittleFS (glej data/app/) ----------------
// Namerno gostovana na sami napravi, ne na kaksnem domacem strezniku - app
// zato ostane dosegljiva tudi, ce vsi "pravi" domaci strezniki obticijo,
// kar je ravno namen tega projekta. Datoteke nalozis z locenim PlatformIO
// ukazom "Upload Filesystem Image" (ne z navadnim Upload) - OPOZORILO: to
// POBRISE CELO LittleFS particijo, torej tudi /config.json in /log.txt
// (napravo bo treba po tem spet nastaviti prek portala).
void serveLittleFsFile(const char *path, const char *contentType) {
  if (!LittleFS.exists(path)) {
    localWeb.send(404, "text/plain", "Datoteka ni najdena na flashu - najprej izvedi 'Upload Filesystem Image'.");
    return;
  }
  File f = LittleFS.open(path, "r");
  localWeb.streamFile(f, contentType);
  f.close();
}
void handleAppIndex() { serveLittleFsFile("/app/index.html", "text/html"); }
void handleAppManifest() { serveLittleFsFile("/app/manifest.json", "application/manifest+json"); }
void handleAppSw() { serveLittleFsFile("/app/sw.js", "application/javascript"); }

// ---------------- CM Relay DNS-failover (only relevant for the remote-site mirror unit) ----------------
// setInsecure() namerno - polni certifikatni store/preverjanje bi tu bil
// prevelik zalogaj za ESP8266 flash, token pa je DNS-Write-only za eno samo
// zono, zato je sprejemljiv kompromis (isto razmisljanje kot za druge IoT
// naprave, ki govorijo z znanimi API-ji).
bool checkHomeReachable() {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.begin(client, HOME_CHECK_URL);
  http.setTimeout(6000);
  int code = http.GET();
  http.end();
  return code > 0;  // katerikoli HTTP odgovor = dom je dosegljiv, tudi ce ni 200
}

bool cloudflarePatchDns(const char *type, const char *content) {
  if (strlen(cfApiToken) == 0) return false;
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.begin(client, "https://api.cloudflare.com/client/v4/zones/" CF_ZONE_ID "/dns_records/" CF_RECORD_ID);
  http.addHeader("Authorization", String("Bearer ") + cfApiToken);
  http.addHeader("Content-Type", "application/json");
  http.setTimeout(8000);

  JsonDocument doc;
  doc["type"] = type;
  doc["name"] = CF_RECORD_NAME;
  doc["content"] = content;
  doc["ttl"] = 1;       // 1 = "Auto" pri Cloudflare
  doc["proxied"] = true;
  String body;
  serializeJson(doc, body);

  int code = http.sendRequest("PATCH", body);
  http.end();
  logEvent(String("Cloudflare PATCH (") + type + " -> " + content + "): HTTP " + code);
  return code == 200;
}

// Isti deljen-kljuc vzorec kot nas lasten /reset - 57 je na isti LAN kot ta
// this is the remote-site unit, so plain HTTP (ne HTTPS) zadostuje in ne obremenjuje
// flasha z dodatnim TLS rokovanjem za ta klic. Naslov 57 NI rocno nastavljen
// niti razresen prek mDNS poizvedbe (ESP8266-jeva LEAmDNS knjiznica nima
// queryHost(), samo queryService() za storitve) - namesto tega 57 sam
// periodicno sporoca svoj trenutni IP prek /mirror_announce (glej
// handleMirrorAnnounce()), ker 57 LAHKO razresi NASE "<deviceId>.local" ime
// (ima avahi), medtem ko ESP ne more razresiti NJEGOVEGA imena nazaj.
bool toggleMirror57(const char *action) {
  if (strlen(mirror57LastIp) == 0) {
    logEvent("57 se ni javil svojega IP-ja (glej /mirror_announce) - preskakujem klic.");
    return false;
  }
  WiFiClient client;
  HTTPClient http;
  String url = "http://" + String(mirror57LastIp) + "/api/v1/ops/mirror_toggle.php?action=" + action + "&secret=" + String(mirror57Secret);
  http.begin(client, url);
  http.setTimeout(5000);
  int code = http.GET();
  http.end();
  logEvent(String("57 mirror_toggle (") + action + ", " + mirror57LastIp + "): HTTP " + code);
  return code == 200;
}

void triggerFailover() {
  logEvent("DOM nedosegljiv " + String(homeFailoverTimeoutMin) + " min zapored - sprozam CM Relay DNS failover.");
  bool cfOk = cloudflarePatchDns("CNAME", MIRROR_CNAME_TARGET);
  bool mirrorOk = toggleMirror57("activate");
  homeFailoverActive = true;
  saveFailoverState();
  logEvent(String("Failover zakljucen - Cloudflare: ") + (cfOk ? "OK" : "NAPAKA") + ", 57: " + (mirrorOk ? "OK" : "NAPAKA"));
}

void triggerFailback() {
  logEvent("DOM spet dosegljiv " + String(homeRecoveryTimeoutMin) + " min zapored - vracam CM Relay DNS na dom.");
  bool cfOk = cloudflarePatchDns("A", HOME_FAILBACK_IP);
  bool mirrorOk = toggleMirror57("deactivate");
  homeFailoverActive = false;
  saveFailoverState();
  logEvent(String("Fail-back zakljucen - Cloudflare: ") + (cfOk ? "OK" : "NAPAKA") + ", 57: " + (mirrorOk ? "OK" : "NAPAKA"));
}

// Loceno od checkTargetReachable() (the remote site's OWN connection, 8.8.8.8) - tu
// gre za dosegljivost DOMA. Steje samo, ce je the remote site's own line hkrati
// v redu, sicer ne moremo lociti "dom je dol" od "nas lastni internet je dol".
void checkHomeFailover() {
  if (strlen(cfApiToken) == 0) return;  // funkcija izklopljena (home-watchdog enota, not the remote-site unit)
  if (millis() - lastHomeCheckMs < HOME_CHECK_INTERVAL_MS) return;
  lastHomeCheckMs = millis();

  bool homeOk = checkHomeReachable();

  if (homeOk) {
    homeDownSinceMs = 0;
    if (homeUpSinceMs == 0) homeUpSinceMs = millis();
    if (homeFailoverActive && lastCheckOk && millis() - homeUpSinceMs >= homeRecoveryTimeoutMin * 60000UL) {
      triggerFailback();
    }
  } else {
    homeUpSinceMs = 0;
    if (!lastCheckOk) {
      homeDownSinceMs = 0;  // the remote site's own connection je tudi dol - ne moremo lociti, ne stejemo
      return;
    }
    if (homeDownSinceMs == 0) {
      homeDownSinceMs = millis();
      logEvent(String("Dom (") + HOME_CHECK_URL + ") nedosegljiv - zacenjam stetje do DNS failoverja.");
    } else if (!homeFailoverActive && millis() - homeDownSinceMs >= homeFailoverTimeoutMin * 60000UL) {
      triggerFailover();
    }
  }
}

void saveConfigCallback() { shouldSaveConfig = true; }
void apModeCallback(WiFiManager *wm) { ledBlinkApMode(); }

void setupWifi() {
  loadConfig();

  char timeoutBuf[8], cycleBuf[8], graceBuf[8], homeFailBuf[8], homeRecBuf[8];
  snprintf(timeoutBuf, sizeof(timeoutBuf), "%u", watchdogTimeoutSec);
  snprintf(cycleBuf, sizeof(cycleBuf), "%u", cycleOffSec);
  snprintf(graceBuf, sizeof(graceBuf), "%u", graceAfterPowerOnSec);
  snprintf(homeFailBuf, sizeof(homeFailBuf), "%u", homeFailoverTimeoutMin);
  snprintf(homeRecBuf, sizeof(homeRecBuf), "%u", homeRecoveryTimeoutMin);

  WiFiManagerParameter pTarget("target", "Ping cilj (domena ali IP)", pingTarget, sizeof(pingTarget) - 1);
  WiFiManagerParameter pDeviceId("id", "Ime te enote (tudi mDNS, samo a-z0-9_)", deviceId, sizeof(deviceId) - 1);
  WiFiManagerParameter pApiKey("key", "API kljuc za app (prazno = brez zascite!)", apiKey, sizeof(apiKey) - 1);
  WiFiManagerParameter pTimeout("timeout", "Timeout pred power-cyclom (s)", timeoutBuf, sizeof(timeoutBuf) - 1);
  WiFiManagerParameter pCycle("cycle", "Trajanje izklopa (s)", cycleBuf, sizeof(cycleBuf) - 1);
  WiFiManagerParameter pGrace("grace", "Cas po vklopu pred novim nadzorom (s)", graceBuf, sizeof(graceBuf) - 1);
  WiFiManagerParameter pCfToken("cftoken", "CM Relay: Cloudflare API token (prazno = izklopljeno)", cfApiToken, sizeof(cfApiToken) - 1);
  WiFiManagerParameter pMirrorSecret("mirrorsecret", "CM Relay: deljen kljuc za 57 (/mirror_announce + /reset na 57)", mirror57Secret, sizeof(mirror57Secret) - 1);
  WiFiManagerParameter pHomeFail("homefail", "CM Relay: min. nedosegljivosti doma pred failoverjem", homeFailBuf, sizeof(homeFailBuf) - 1);
  WiFiManagerParameter pHomeRec("homerec", "CM Relay: min. dosegljivosti doma pred fail-backom", homeRecBuf, sizeof(homeRecBuf) - 1);

  WiFiManager wm;
  wm.addParameter(&pTarget);
  wm.addParameter(&pDeviceId);
  wm.addParameter(&pApiKey);
  wm.addParameter(&pTimeout);
  wm.addParameter(&pCycle);
  wm.addParameter(&pGrace);
  wm.addParameter(&pCfToken);
  wm.addParameter(&pMirrorSecret);
  wm.addParameter(&pHomeFail);
  wm.addParameter(&pHomeRec);
  wm.setSaveConfigCallback(saveConfigCallback);
  wm.setConfigPortalTimeout(120);  // 2 min - dovolj casa za povezavo in izpolnitev obrazca
  wm.setAPCallback(apModeCallback);

  bool connected = forcePortalRequested
    ? wm.startConfigPortal(WIFI_PORTAL_AP_NAME, WIFI_PORTAL_AP_PASS)
    : wm.autoConnect(WIFI_PORTAL_AP_NAME, WIFI_PORTAL_AP_PASS);
  ledStopBlink();

  if (!connected) {
    logEvent("WiFi ni povezan (portal potekel) - nadaljujem offline.");
  } else {
    logEvent("WiFi povezan, IP: " + WiFi.localIP().toString());
  }

  if (shouldSaveConfig) {
    strlcpy(pingTarget, pTarget.getValue(), sizeof(pingTarget));
    strlcpy(deviceId, pDeviceId.getValue(), sizeof(deviceId));
    strlcpy(apiKey, pApiKey.getValue(), sizeof(apiKey));
    watchdogTimeoutSec = (uint32_t) strtoul(pTimeout.getValue(), nullptr, 10);
    cycleOffSec = (uint32_t) strtoul(pCycle.getValue(), nullptr, 10);
    graceAfterPowerOnSec = (uint32_t) strtoul(pGrace.getValue(), nullptr, 10);
    if (watchdogTimeoutSec == 0) watchdogTimeoutSec = 120;
    if (cycleOffSec == 0) cycleOffSec = 15;
    strlcpy(cfApiToken, pCfToken.getValue(), sizeof(cfApiToken));
    strlcpy(mirror57Secret, pMirrorSecret.getValue(), sizeof(mirror57Secret));
    homeFailoverTimeoutMin = (uint32_t) strtoul(pHomeFail.getValue(), nullptr, 10);
    homeRecoveryTimeoutMin = (uint32_t) strtoul(pHomeRec.getValue(), nullptr, 10);
    if (homeFailoverTimeoutMin == 0) homeFailoverTimeoutMin = 12;
    if (homeRecoveryTimeoutMin == 0) homeRecoveryTimeoutMin = 3;
    saveConfig();
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(RELAY_PIN, OUTPUT);
  relayOn();  // privzeto napajanje VKLOPLJENO - varovalka, da naprava ne obtici izklopljena ob samem zagonu/flashanju
  pinMode(STATUS_LED_PIN, OUTPUT);
  ledOff();
  pinMode(CONFIG_TRIGGER_PIN, INPUT_PULLUP);  // fizicni gumb na vticnici

  // Cakalno okno za prisilni portal, enak vzorec kot access-control projekt -
  // drzi gumb znotraj 5s po zagonu za ponovno nastavitev WiFi/parametrov.
  Serial.println("Za prisilni config portal drzi gumb v naslednjih 5s...");
  unsigned long waitStart = millis();
  while (millis() - waitStart < 5000) {
    if (digitalRead(CONFIG_TRIGGER_PIN) == LOW) forcePortalRequested = true;
    bool wantLit = (millis() / 150) % 2 == 0;
    digitalWrite(STATUS_LED_PIN, wantLit == STATUS_LED_ACTIVE_LOW ? LOW : HIGH);
    delay(20);
  }
  ledOff();
  if (forcePortalRequested) Serial.println("Gumb zaznan - prisilni portal se bo odprl.");

  if (!LittleFS.begin()) {
    Serial.println("LittleFS napaka - konfiguracija/log ne bosta na voljo.");
  } else {
    littleFsReady = true;
    dumpLogToSerial();
  }

  setupWifi();
  loadFailoverState();
  logEvent("Zagon (" + String(deviceId) + "), cilj: " + String(pingTarget));
  if (strlen(cfApiToken) > 0) {
    logEvent(String("CM Relay failover AKTIVEN, trenutno stanje: ") + (homeFailoverActive ? "FAILOVER (zrcalo)" : "normalno (dom)"));
  }

  localWeb.on("/", handleWebLog);
  localWeb.on("/status", handleStatusApi);
  localWeb.on("/reset", HTTP_POST, handleResetApi);
  localWeb.on("/mirror_announce", handleMirrorAnnounce);
  localWeb.on("/app", handleAppIndex);
  localWeb.on("/app/", handleAppIndex);
  localWeb.on("/app/index.html", handleAppIndex);
  localWeb.on("/app/manifest.json", handleAppManifest);
  localWeb.on("/app/sw.js", handleAppSw);
  localWeb.begin();

  // mDNS - app na telefonu najde napravo kot "<deviceId>.local" brez
  // rocnega iskanja IP-ja. OPOMBA: resolucija .local v fetch()-u ni
  // zanesljiva na vseh brskalnikih/telefonih (predvsem iOS Safari) - app
  // naj zato vedno omogoca tudi vnos IP-ja kot zanesljivo alternativo.
  if (MDNS.begin(deviceId)) {
    MDNS.addService("http", "tcp", 80);
    logEvent("mDNS aktiven: " + String(deviceId) + ".local");
  } else {
    logEvent("mDNS ni uspel zagnati se.");
  }

  state = STATE_NORMAL;
  stateEnteredMs = millis();
  Serial.println("Pripravljen - nadzor cilja aktiven...");
}

void loop() {
  localWeb.handleClient();
  MDNS.update();

  if (WiFi.status() != WL_CONNECTED && millis() - lastWifiRetryMs > WIFI_RETRY_INTERVAL_MS) {
    lastWifiRetryMs = millis();
    WiFi.reconnect();
  }

  // --- stanje: IZKLOP (power-cycle v teku) - cakaj nastavljeno st. sekund, nato vklopi ---
  if (state == STATE_POWER_OFF) {
    if (millis() - stateEnteredMs >= cycleOffSec * 1000UL) {
      relayOn();
      state = STATE_GRACE;
      stateEnteredMs = millis();
      ledBlinkSlow();
      logEvent("Napajanje VKLOPLJENO, grace obdobje " + String(graceAfterPowerOnSec) + "s pred novim nadzorom.");
    }
    return;  // med izklopom cilja ne preverjamo
  }

  // --- stanje: GRACE - streznik se pravkar vkljucil, dajmo mu cas za boot ---
  if (state == STATE_GRACE) {
    if (millis() - stateEnteredMs >= graceAfterPowerOnSec * 1000UL) {
      state = STATE_NORMAL;
      stateEnteredMs = millis();
      firstFailMs = 0;
      ledStopBlink();
      logEvent("Grace obdobje konec - nadzor cilja ponovno aktiven.");
    }
    return;
  }

  // --- stanje: NORMALNO - redno preverjanje cilja ---
  if (millis() - lastHealthCheckMs > HEALTH_CHECK_INTERVAL_MS) {
    lastHealthCheckMs = millis();
    lastCheckOk = checkTargetReachable();

    if (lastCheckOk) {
      firstFailMs = 0;
    } else {
      if (firstFailMs == 0) {
        firstFailMs = millis();
        logEvent("Cilj (" + String(pingTarget) + ") nedosegljiv - zacenjam stetje casa do power-cycla.");
      } else if (millis() - firstFailMs >= watchdogTimeoutSec * 1000UL) {
        startPowerCycle("cilj (" + String(pingTarget) + ") nedosegljiv " + String(watchdogTimeoutSec) + "s");
      }
    }
  }

  checkHomeFailover();
}
