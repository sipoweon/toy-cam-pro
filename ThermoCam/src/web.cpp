#include "web.h"

#include <Arduino.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>

#include "config.h"
#include "printer.h"
#include "protocol.h"
#include "settings.h"
#include "sound.h"
#include "storage.h"
#include "web_icon.h"
#include "web_page.h"

namespace web {

static const IPAddress kIp(192, 168, 4, 1);
static constexpr int kMaxUploadH = 1600;
static constexpr uint32_t kIdleOffMs = 10 * 60 * 1000;  // ohne Handy: nach 10 min aus

static WebServer* g_srv = nullptr;  // nur im Web-Task benutzt
static DNSServer* g_dns = nullptr;
static std::atomic<bool> g_want{false};
static std::atomic<bool> g_active{false};
static std::atomic<bool> g_failed{false};
static std::atomic<uint32_t> g_pageViews{0};
static char g_ssid[24] = "";
static char g_pass[16] = "";
static QueueHandle_t g_cmds = nullptr;

// Upload (nur Web-Task) und fertiges Bild (an die Bedienung übergeben)
static uint8_t* g_upBuf = nullptr;
static size_t g_upLen = 0, g_upCap = 0;
static bool g_upOverflow = false;
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t* g_ready = nullptr;
static int g_readyW = 0, g_readyH = 0;

// ----------------------------------------------------------- Einstellungen ----
// Beschreibung aller Einstellungen für die Webseite. Neue Einstellung = neue Zeile.
struct Field {
  const char* key;
  const char* label;
  const char* group;
  int16_t min, max, step;
  uint8_t div;          // Anzeige geteilt durch (Gamma: 10)
  const char* unit;
  bool isBool;
  const char* (*optName)(int);  // Auswahlliste, sonst nullptr
  bool isText;                  // Textfeld (zurzeit keins)
  int (*get)(const Settings&);
  void (*set)(Settings&, int);
};

static const char* fmtName(int i) { return settings::formatName((Format)i, settings::get().orient); }
static const char* lightName(int i) { return settings::lightName((Light)i); }
static const char* protoName(int i) { return settings::protoName((ProtoChoice)i); }
static const char* speedName(int i) { return settings::speedName((Speed)i); }
static const char* sdName(int i) { return settings::sdSaveName((SdSave)i); }
static const char* camClkName(int i) {
  static const char* n[] = {"8 MHz", "10 MHz", "16 MHz", "20 MHz"};
  return i >= 0 && i < kCamMhzCount ? n[i] : "?";
}
static const char* autoOffName(int i) { return settings::autoOffName(i); }
static const char* zoomName(int i) { return i ? "2×" : "1×"; }
static const char* orientName(int i) { return settings::orientName((Orient)i); }
static const char* lookName(int i) { return settings::get().looks[i].name; }
static const char* soundName(int i) { return sound::name(i); }
static Look& L(Settings& s) { return settings::look(s); }
static const Look& L(const Settings& s) { return settings::look(s); }

// Reihenfolge = Reihenfolge auf der Seite. Felder der Gruppe "Looks" gehören zum gewählten Look.
static const Field kFields[] = {
    {"preset", "Active look", "Looks", 0, kLooks - 1, 1, 0, "", false, lookName, false,
     [](const Settings& s) { return (int)s.preset; }, [](Settings& s, int v) { s.preset = (uint8_t)v; }},
    {"brightness", "Brightness", "Looks", -5, 5, 1, 0, "", false, nullptr, false,
     [](const Settings& s) { return (int)L(s).brightness; }, [](Settings& s, int v) { L(s).brightness = (int8_t)v; }},
    {"contrast", "Contrast", "Looks", -5, 5, 1, 0, "", false, nullptr, false,
     [](const Settings& s) { return (int)L(s).contrast; }, [](Settings& s, int v) { L(s).contrast = (int8_t)v; }},
    {"gamma", "Gamma", "Looks", 5, 25, 1, 10, "", false, nullptr, false,
     [](const Settings& s) { return (int)L(s).gamma10; }, [](Settings& s, int v) { L(s).gamma10 = (uint8_t)v; }},
    {"sharpen", "Sharpness", "Looks", 0, 3, 1, 0, "", false, nullptr, false,
     [](const Settings& s) { return (int)L(s).sharpen; }, [](Settings& s, int v) { L(s).sharpen = (uint8_t)v; }},
    {"autolevel", "Auto contrast", "Looks", 0, 1, 1, 0, "", true, nullptr, false,
     [](const Settings& s) { return (int)L(s).autoLevel; }, [](Settings& s, int v) { L(s).autoLevel = v != 0; }},

    {"exposure", "Exposure (in stops)", "Image", -3, 3, 1, 0, "", false, nullptr, false,
     [](const Settings& s) { return (int)s.exposure; }, [](Settings& s, int v) { s.exposure = (int8_t)v; }},
    {"format", "Format", "Image", 0, (int)Format::COUNT - 1, 1, 0, "", false, fmtName, false,
     [](const Settings& s) { return (int)s.format; }, [](Settings& s, int v) { s.format = (Format)v; }},
    {"zoom", "Zoom", "Image", 0, 1, 1, 0, "", false, zoomName, false,
     [](const Settings& s) { return (int)s.zoom; }, [](Settings& s, int v) { s.zoom = v != 0; }},
    {"mirror", "Mirror", "Image", 0, 1, 1, 0, "", true, nullptr, false,
     [](const Settings& s) { return (int)s.mirror; }, [](Settings& s, int v) { s.mirror = v != 0; }},
    {"flip", "Upside down", "Image", 0, 1, 1, 0, "", true, nullptr, false,
     [](const Settings& s) { return (int)s.flip; }, [](Settings& s, int v) { s.flip = v != 0; }},

    {"density", "Print density", "Print", 1, 5, 1, 0, "", false, nullptr, false,
     [](const Settings& s) { return (int)s.density; }, [](Settings& s, int v) { s.density = (uint8_t)v; }},
    {"speed", "Print speed", "Print", 0, (int)Speed::COUNT - 1, 1, 0, "", false, speedName, false,
     [](const Settings& s) { return (int)s.speed; }, [](Settings& s, int v) { s.speed = (Speed)v; }},
    {"feed", "Tear-off margin", "Print", 0, kFeedMmMax, 1, 0, " mm", false, nullptr, false,
     [](const Settings& s) { return (int)s.feedMm; }, [](Settings& s, int v) { s.feedMm = (uint8_t)v; }},

    {"sdsave", "Save to SD card", "SD card", 0, (int)SdSave::COUNT - 1, 1, 0, "", false, sdName,
     false, [](const Settings& s) { return (int)s.sdSave; }, [](Settings& s, int v) { s.sdSave = (SdSave)v; }},

    {"orient", "Orientation", "Camera", 0, (int)Orient::COUNT - 1, 1, 0, "", false, orientName, false,
     [](const Settings& s) { return (int)s.orient; }, [](Settings& s, int v) { s.orient = (Orient)v; }},
    {"sound", "Shutter sound", "Camera", 0, sound::kCount - 1, 1, 0, "", false, soundName, false,
     [](const Settings& s) { return std::min<int>(s.shutterSound, sound::kCount - 1); },
     [](Settings& s, int v) { s.shutterSound = (uint8_t)v; }},
    {"light", "Light", "Camera", 0, (int)Light::COUNT - 1, 1, 0, "", false, lightName, false,
     [](const Settings& s) { return (int)s.light; }, [](Settings& s, int v) { s.light = (Light)v; }},
    {"lcd", "Display brightness", "Camera", 1, 10, 1, 0, "", false, nullptr, false,
     [](const Settings& s) { return (int)s.lcdLevel; }, [](Settings& s, int v) { s.lcdLevel = (uint8_t)v; }},
    {"camclk", "Camera clock", "Camera", 0, kCamMhzCount - 1, 1, 0, "", false, camClkName,
     false, [](const Settings& s) { return settings::camMhzIndex(s.camMhz); },
     [](Settings& s, int v) { s.camMhz = kCamMhz[v]; }},
    {"autooff", "Auto power-off", "Camera", 0, kAutoOffCount - 1, 1, 0, "", false, autoOffName,
     false, [](const Settings& s) { return settings::autoOffIndex(s.autoOffMin); },
     [](Settings& s, int v) { s.autoOffMin = kAutoOffMin[v]; }},
    {"protocol", "Printer protocol", "Camera", 0, (int)ProtoChoice::COUNT - 1, 1, 0, "", false, protoName,
     false, [](const Settings& s) { return (int)s.protocol; },
     [](Settings& s, int v) { s.protocol = (ProtoChoice)v; }},
};

// Erklärung unter einer Einstellung (nur, wo der Name allein nicht reicht)
static const char* fieldHint(const char* key) {
  static const char* const k[][2] = {
      {"density", "How hot the print head gets. 1 = very light, 3 = normal, 5 = deep black. "
                  "More heat gives deeper black, but fine gray tones tend to fill in. "
                  "The test print shows all five levels."},
      {"speed", "Slow pulls harder: for thick or sticker paper."},
      {"feed", "Blank paper after each image for tearing off."},
      {"exposure", "How bright the camera shoots (like − ☀ + on the camera). Applies to all looks."},
      {"zoom", "2× = image center, enlarged (a little softer). On the camera: double-tap the image."},
      {"format", "Full = exactly the viewfinder. Wide = two full frames side by side, makes a "
                 "long strip."},
      {"orient", "How you hold the camera. Rotates the controls and SD photos too."},
      {"autooff", "Turns the camera off after this long without use, so it can't drain the "
                  "battery in your bag. Printing and the phone page count as use."},
      {"camclk", "20 MHz = smoothest viewfinder. With image stripes go one step lower."},
  };
  for (const auto& h : k)
    if (!strcmp(h[0], key)) return h[1];
  return nullptr;
}

// ------------------------------------------------------------------ JSON ----
static void jsonStr(String& o, const char* s) {
  o += '"';
  for (; *s; ++s) {
    const unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      o += '\\';
      o += (char)c;
    } else if (c >= 0x20) {
      o += (char)c;
    }
  }
  o += '"';
}

static const char* stateName(printer::State s) {
  switch (s) {
    case printer::State::Ready: return "Ready";
    case printer::State::Printing: return "Printing";
    case printer::State::Connecting: return "Connecting";
    case printer::State::Searching: return "Searching printer";
    default: return "Off";
  }
}

static String stateJson() {
  const printer::Status st = printer::status();
  const Settings& s = settings::get();
  String o;
  o.reserve(3072);
  o += "{\"p\":{\"st\":";
  jsonStr(o, stateName(st.state));
  o += ",\"name\":";
  jsonStr(o, st.state == printer::State::Ready || st.state == printer::State::Printing ? st.name : "");
  o += ",\"fam\":";
  jsonStr(o, st.family == tp::Family::Unknown ? "" : tp::familyName(st.family));
  o += ",\"q\":" + String(st.queued) + ",\"pr\":" + String(st.progress) + ",\"bat\":" + String(st.battery);
  o += ",\"low\":" + String(st.batteryLow ? 1 : 0);
  o += ",\"msg\":";
  jsonStr(o, st.messageAt && millis() - st.messageAt < 5000 ? st.message : "");
  o += "},\"sd\":";
  jsonStr(o, storage::stateText());
  o += ",\"f\":[";
  bool first = true;
  for (const Field& f : kFields) {
    if (!first) o += ',';
    first = false;
    o += "{\"k\":\"";
    o += f.key;
    o += "\",\"l\":";
    jsonStr(o, f.label);
    o += ",\"g\":";
    jsonStr(o, f.group);
    // Druckdichte nur bei Druckern, die sie umsetzen (V5X); sonst gesperrt ("x") mit Hinweis
    const bool lockedDensity = !strcmp(f.key, "density") && !printer::densityAdjustable();
    if (lockedDensity) {
      o += ",\"x\":1,\"h\":";
      jsonStr(o, "Your printer sets the heat itself and ignores the print density. It can only be "
                 "adjusted on printers with the V5X protocol.");
    } else if (const char* h = fieldHint(f.key)) {
      o += ",\"h\":";
      jsonStr(o, h);
    }
    if (f.isText) {
      o += ",\"t\":1,\"v\":";
      jsonStr(o, settings::look(s).name);
      o += '}';
      continue;
    }
    o += ",\"min\":" + String(f.min) + ",\"max\":" + String(f.max) + ",\"s\":" + String(f.step);
    if (f.div) o += ",\"d\":" + String(f.div);
    if (f.unit[0]) {
      o += ",\"u\":";
      jsonStr(o, f.unit);
    }
    if (f.isBool) o += ",\"b\":1";
    if (f.optName) {
      o += ",\"o\":[";
      for (int i = f.min; i <= f.max; ++i) {
        if (i > f.min) o += ',';
        jsonStr(o, f.optName(i));
      }
      o += ']';
    }
    o += ",\"v\":" + String(f.get(s)) + "}";
  }
  o += "]}";
  return o;
}

static void sendJson(const String& body, int code = 200) {
  g_srv->sendHeader("Cache-Control", "no-store");
  g_srv->send(code, "application/json", body);
}

// -------------------------------------------------------------- Handler ----
static void hRoot() {
  g_pageViews.fetch_add(1);
  g_srv->sendHeader("Cache-Control", "no-store");
  g_srv->send_P(200, "text/html; charset=utf-8", kPage, sizeof(kPage) - 1);
}

static void hManifest() {
  g_srv->send_P(200, "application/manifest+json", kManifest, sizeof(kManifest) - 1);
}

static void hIcon() {
  g_srv->sendHeader("Cache-Control", "max-age=86400");
  g_srv->send_P(200, "image/png", (const char*)kIconPng, sizeof(kIconPng));
}

static void hState() { sendJson(stateJson()); }

static void hSet() {
  const String k = g_srv->arg("k");
  const int v = g_srv->arg("v").toInt();
  for (const Field& f : kFields) {
    if (k != f.key) continue;
    Settings& s = settings::get();
    if (f.set) f.set(s, std::max<int>(f.min, std::min<int>(f.max, v)));
    settings::markDirty();
    break;
  }
  sendJson(stateJson());
}

static void pushCmd(Cmd c) {
  if (g_cmds) xQueueSend(g_cmds, &c, 0);
}

static void hDo() {
  const String a = g_srv->arg("a");
  if (a == "shoot") pushCmd(Cmd::Shoot);
  else if (a == "test") pushCmd(Cmd::TestPrint);
  else if (a == "feed") pushCmd(Cmd::Feed);
  else if (a == "again") printer::reprintLast();
  else if (a == "scan") printer::startScan();
  else if (a == "forget") printer::forget();
  else if (a == "sdcheck") storage::recheck();
  else if (a == "resetlook") {
    Settings& s = settings::get();
    settings::resetLook(s, s.preset % kLooks);
    settings::markDirty();
  }
  else if (a == "wifioff") g_want = false;  // Task schaltet nach der Antwort ab
  else if (a == "off") pushCmd(Cmd::PowerOff);
  else {
    sendJson("{\"ok\":0}", 400);
    return;
  }
  sendJson("{\"ok\":1}");
}

static void hPrinters() {
  printer::Found list[16];
  const int n = printer::scanResults(list, 16);
  String o = "{\"running\":";
  o += printer::scanRunning() ? "true" : "false";
  o += ",\"list\":[";
  for (int i = 0; i < n; ++i) {
    if (i) o += ',';
    o += "{\"name\":";
    jsonStr(o, list[i].name[0] ? list[i].name : list[i].addr);
    o += ",\"rssi\":" + String(list[i].rssi) + ",\"likely\":" + String(list[i].likely ? 1 : 0) + "}";
  }
  o += "]}";
  sendJson(o);
}

static void hChoose() {
  printer::Found list[16];
  const int n = printer::scanResults(list, 16);
  const int i = g_srv->arg("i").toInt();
  if (i < 0 || i >= n) {
    sendJson("{\"ok\":0}", 400);
    return;
  }
  printer::choose(list[i]);
  sendJson("{\"ok\":1}");
}

static void freeUpload() {
  free(g_upBuf);
  g_upBuf = nullptr;
  g_upLen = g_upCap = 0;
}

// Format: 2 Byte Breite (LE), 2 Byte Höhe (LE), dann Breite*Höhe Graustufen-Bytes
static void hUploadChunk() {
  HTTPUpload& up = g_srv->upload();
  switch (up.status) {
    case UPLOAD_FILE_START:
      Serial.printf("[web] Bild-Upload startet (%s)\n", up.filename.c_str());
      freeUpload();
      g_upOverflow = false;
      g_upCap = 4 + (size_t)cfg::PRINT_WIDTH * kMaxUploadH;
      g_upBuf = (uint8_t*)heap_caps_malloc(g_upCap, MALLOC_CAP_SPIRAM);
      if (!g_upBuf) g_upCap = 0;
      break;
    case UPLOAD_FILE_WRITE:
      if (g_upBuf && g_upLen + up.currentSize <= g_upCap) {
        memcpy(g_upBuf + g_upLen, up.buf, up.currentSize);
        g_upLen += up.currentSize;
      } else {
        g_upOverflow = true;
      }
      break;
    case UPLOAD_FILE_ABORTED:
      Serial.println("[web] Bild-Upload abgebrochen");
      freeUpload();
      break;
    default:
      break;
  }
}

static void hUploadDone() {
  const char* err = nullptr;
  int w = 0, h = 0;
  if (g_upOverflow) {
    err = "Image too large";
  } else if (!g_upBuf || g_upLen < 4) {
    err = "No image received";
  } else {
    w = g_upBuf[0] | (g_upBuf[1] << 8);
    h = g_upBuf[2] | (g_upBuf[3] << 8);
    if (w != cfg::PRINT_WIDTH || h < 8 || h > kMaxUploadH || g_upLen != 4 + (size_t)w * h)
      err = "Invalid image";
  }
  if (!err) {
    memmove(g_upBuf, g_upBuf + 4, (size_t)w * h);
    bool taken = false;
    portENTER_CRITICAL(&g_mux);
    if (!g_ready) {
      g_ready = g_upBuf;
      g_readyW = w;
      g_readyH = h;
      taken = true;
    }
    portEXIT_CRITICAL(&g_mux);
    if (taken) {
      g_upBuf = nullptr;
      g_upLen = g_upCap = 0;
    } else {
      err = "Camera busy";
    }
  }
  if (err) Serial.printf("[web] Bild-Upload: %s (%u Bytes)\n", err, (unsigned)g_upLen);
  else Serial.printf("[web] Bild vom Handy: %d x %d\n", w, h);
  freeUpload();
  if (err) {
    String o = "{\"ok\":0,\"err\":";
    jsonStr(o, err);
    o += "}";
    sendJson(o);
  } else {
    sendJson("{\"ok\":1}");
  }
}

// Verbindungstests der Handys bestehen lassen: Sonst öffnet das Handy die Seite in einem
// Mini-Browser ("Anmelden"-Fenster), in dem "Foto wählen" nicht funktioniert. Die Seite wird
// stattdessen über den zweiten QR-Code im richtigen Browser geöffnet.
static void hNotFound() {
  const String uri = g_srv->uri();
  const String host = g_srv->hostHeader();
  if (uri == "/hotspot-detect.html" || uri.startsWith("/library/test/success") ||
      host.indexOf("captive.apple.com") >= 0) {  // iPhone, iPad, Mac
    g_srv->send(200, "text/html",
                "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
  } else if (uri == "/generate_204" || uri == "/gen_204") {  // Android, Chrome
    g_srv->send(204, "text/plain", "");
  } else if (uri == "/connecttest.txt") {  // Windows
    g_srv->send(200, "text/plain", "Microsoft Connect Test");
  } else if (uri == "/ncsi.txt") {
    g_srv->send(200, "text/plain", "Microsoft NCSI");
  } else if (uri == "/success.txt" || uri == "/canonical.html") {  // Firefox
    g_srv->send(200, "text/plain", "success\n");
  } else {  // alles andere (z. B. eine Adresse von Hand eingetippt) -> Einstellungsseite
    g_srv->sendHeader("Location", String("http://") + kIp.toString() + "/", true);
    g_srv->send(302, "text/plain", "");
  }
}

// ------------------------------------------------------------ WLAN an/aus ----
static void loadCredentials() {
  const uint64_t mac = ESP.getEfuseMac();
  snprintf(g_ssid, sizeof g_ssid, "ThermoCam-%02X%02X", (unsigned)((mac >> 32) & 0xFF),
           (unsigned)((mac >> 40) & 0xFF));
  // Passwort einmal zufällig erzeugen und behalten, damit das Handy sich wieder verbindet
  Preferences p;
  if (p.begin("thermocam", false)) {
    String pw = p.getString("wpw", "");
    if (pw.length() != 10) {
      static const char kAlpha[] = "abcdefghjkmnpqrstuvwxyz23456789";
      char buf[11];
      for (int i = 0; i < 10; ++i) buf[i] = kAlpha[esp_random() % (sizeof(kAlpha) - 1)];
      buf[10] = 0;
      pw = buf;
      p.putString("wpw", pw);
    }
    p.end();
    snprintf(g_pass, sizeof g_pass, "%s", pw.c_str());
  }
  if (strlen(g_pass) < 8) snprintf(g_pass, sizeof g_pass, "thermocam");
}

static bool startNow() {
  loadCredentials();
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(kIp, kIp, IPAddress(255, 255, 255, 0));
  if (!WiFi.softAP(g_ssid, g_pass, 6, 0, 2)) {
    WiFi.mode(WIFI_OFF);
    Serial.println("[web] WLAN-Start fehlgeschlagen");
    return false;
  }
  g_dns = new DNSServer();
  g_dns->setErrorReplyCode(DNSReplyCode::NoError);
  g_dns->start(53, "*", kIp);

  g_srv = new WebServer(80);
  g_srv->on("/", HTTP_GET, hRoot);
  g_srv->on("/api/state", HTTP_GET, hState);
  g_srv->on("/api/set", HTTP_GET, hSet);
  g_srv->on("/api/do", HTTP_GET, hDo);
  g_srv->on("/api/printers", HTTP_GET, hPrinters);
  g_srv->on("/api/choose", HTTP_GET, hChoose);
  g_srv->on("/api/print", HTTP_POST, hUploadDone, hUploadChunk);
  g_srv->on("/manifest.json", HTTP_GET, hManifest);
  g_srv->on("/icon.png", HTTP_GET, hIcon);
  g_srv->onNotFound(hNotFound);
  g_srv->begin();
  Serial.printf("[web] WLAN \"%s\" aktiv, http://%s/  (intern frei %u KB)\n", g_ssid,
                kIp.toString().c_str(), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
  return true;
}

static void stopNow() {
  if (g_srv) {
    g_srv->stop();
    delete g_srv;
    g_srv = nullptr;
  }
  if (g_dns) {
    g_dns->stop();
    delete g_dns;
    g_dns = nullptr;
  }
  freeUpload();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.println("[web] WLAN aus");
}

static void task(void*) {
  uint32_t lastClient = 0;
  for (;;) {
    if (g_want && !g_active) {
      const bool ok = startNow();
      g_failed = !ok;
      g_active = ok;
      if (!ok) g_want = false;
      lastClient = millis();
    } else if (!g_want && g_active) {
      vTaskDelay(pdMS_TO_TICKS(300));  // letzte Antwort noch ausliefern
      if (g_srv) g_srv->handleClient();
      stopNow();
      g_active = false;
    }
    if (g_active) {
      g_dns->processNextRequest();
      g_srv->handleClient();
      if (WiFi.softAPgetStationNum() > 0) lastClient = millis();
      else if (millis() - lastClient > kIdleOffMs) g_want = false;
      vTaskDelay(pdMS_TO_TICKS(2));
    } else {
      vTaskDelay(pdMS_TO_TICKS(50));
    }
  }
}

// ---------------------------------------------------------- Öffentlich ----
void begin() {
  g_cmds = xQueueCreate(8, sizeof(Cmd));
  xTaskCreatePinnedToCore(task, "web", 8192, nullptr, 1, nullptr, 0);
}

void start() {
  g_failed = false;
  g_want = true;
}
void stop() { g_want = false; }
bool active() { return g_active; }
bool failed() { return g_failed; }
int clients() { return g_active ? WiFi.softAPgetStationNum() : 0; }
uint32_t pageViews() { return g_pageViews; }
const char* ssid() { return g_ssid; }
const char* password() { return g_pass; }
const char* url() { return "http://192.168.4.1/"; }

Cmd takeCommand() {
  Cmd c = Cmd::None;
  if (g_cmds) xQueueReceive(g_cmds, &c, 0);
  return c;
}

bool takeUpload(uint8_t*& gray, int& w, int& h) {
  bool got = false;
  portENTER_CRITICAL(&g_mux);
  if (g_ready) {
    gray = g_ready;
    w = g_readyW;
    h = g_readyH;
    g_ready = nullptr;
    got = true;
  }
  portEXIT_CRITICAL(&g_mux);
  return got;
}

}  // namespace web
