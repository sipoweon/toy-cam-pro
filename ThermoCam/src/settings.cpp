#include "settings.h"

#include <Arduino.h>
#include <algorithm>
#include <Preferences.h>

namespace settings {

static Settings g_settings;
static bool g_dirty = false;
static uint32_t g_dirtyAt = 0;
static uint32_t g_changes = 0;

Settings& get() { return g_settings; }

// Aufbau des Blocks bis v13 (3 Looks, alte Rasternummern). Alle Felder 1 Byte groß, also
// ohne Füllbytes. Neue Felder kamen jeweils hinten dazu, ältere Blöcke sind kürzer.
namespace {
struct LookV13 {
  char name[16];
  uint8_t dither;  // 0 Atkinson, 1 Floyd-St., 2 Bayer, 3 Schwelle, 4 Stucki, 5 Sierra, 6 Blue Noise, 7 Halbton
  int8_t brightness, contrast;
  uint8_t gamma10, sharpen;
  bool autoLevel;
};
struct SettingsV13 {
  uint8_t version = 0, format = 4;  // 4 = Vollbild
  LookV13 looks[3] = {};
  uint8_t preset = 0, density = 3, feedRows = 80, speed = 1;
  bool mirror = false, flip = false;
  uint8_t light = 0, lcdLevel = 8, protocol = 0;
  char printerAddr[18] = "";
  uint8_t printerAddrType = 0;
  char printerName[24] = "";
  uint8_t sdSave = 2;     // v7
  bool fastCam = true;    // v8
  int8_t exposure = 0;    // v8
  uint8_t orient = 1;     // v8: 1 = quer
  bool shutterSound = true;
  uint8_t camMhz = 20;    // v10
};

// Abreißrand bis v14 in Punkten (8 = 1 mm); der alte Standard 80 wird zum neuen (5 mm)
uint8_t feedPxToMm(uint8_t px) {
  if (px == 80) return Settings().feedMm;
  return (uint8_t)std::min(kFeedMmMax, (px + 4) / 8);
}

img::Dither mapOldDither(uint8_t d) {
  switch (d) {
    case 0: return img::Dither::Atkinson;
    case 2: return img::Dither::Bayer;
    case 3: return img::Dither::Threshold;
    case 6: return img::Dither::BlueNoise;
    case 7: return img::Dither::Halftone;
    default: return img::Dither::Stucki;  // Stucki, Floyd-Steinberg und Sierra Lite (entfallen)
  }
}

// Alte Einstellungen (bis v13) in den aktuellen Aufbau übernehmen
void upgrade(SettingsV13& o, Settings& n) {
  // Schritte der alten Versionen
  if (o.version == 5) o.version = 6;  // Vollbild-Standard: erledigt in v12 -> v13
  if (o.version == 6) o.version = 7;  // sdSave: Standard aus SettingsV13
  if (o.version == 7) o.version = 10;
  if (o.version == 8) {  // Belichtung in ganzen Blenden, quer als Standard
    o.exposure = (int8_t)(o.exposure / 2);
    o.orient = 1;
    o.version = 9;
  }
  if (o.version == 9) {
    o.camMhz = o.fastCam ? 16 : 10;
    o.version = 10;
  }
  if (o.version == 10 || o.version == 11) o.version = 12;  // alte Werksnamen: s. unten
  if (o.version == 12) {  // nur noch Vollbild/Quadrat/Wide und eine Querlage
    o.format = o.format == 1 ? 1 : 0;
    if (o.orient > 1) o.orient = 1;
    o.version = 13;
  }
  if (o.version != 13) return;  // unbekannt: Werkseinstellungen

  // v13 -> v14: 4 Looks. Ein unverändert benannter alter Look ersetzt den Werks-Look mit
  // demselben Raster (seine Einstellungen bleiben); gibt es keinen, entfällt er. Selbst
  // benannte Looks belegen die übrigen Plätze von hinten.
  static const char* const kOldNames[] = {"Natürlich", "Knackig", "Retro", "Preset 1", "Preset 2", "Preset 3",
                                          "Atkinson", "Floyd-St.", "Bayer", "Schwelle", "Stucki",
                                          "Sierra Lite", "Blue Noise", "Halbton"};
  bool used[kLooks] = {};
  int slotOf[3] = {-1, -1, -1};
  bool own[3];
  for (int i = 0; i < 3; ++i) {
    own[i] = true;
    for (const char* k : kOldNames)
      if (!strncmp(o.looks[i].name, k, sizeof o.looks[i].name)) own[i] = false;
    if (!o.looks[i].name[0]) own[i] = false;
  }
  for (int pass = 0; pass < 2; ++pass)
    for (int i = 0; i < 3; ++i) {
      if (slotOf[i] >= 0 || own[i] != (pass == 1)) continue;
      const img::Dither d = mapOldDither(o.looks[i].dither);
      int j = -1;
      if (!own[i])
        for (int k = 0; k < kLooks && j < 0; ++k)
          if (!used[k] && n.looks[k].dither == d) j = k;
      for (int k = kLooks - 1; k >= 0 && j < 0 && own[i]; --k)
        if (!used[k]) j = k;
      if (j < 0) continue;
      used[j] = true;
      slotOf[i] = j;
      Look& l = n.looks[j];
      const LookV13& ol = o.looks[i];
      if (own[i]) memcpy(l.name, ol.name, sizeof l.name);
      else snprintf(l.name, sizeof l.name, "%s", img::ditherName(d));
      l.name[sizeof l.name - 1] = 0;
      l.dither = d;
      l.brightness = ol.brightness;
      l.contrast = ol.contrast;
      l.gamma10 = ol.gamma10;
      l.sharpen = ol.sharpen;
      l.autoLevel = ol.autoLevel;
    }
  n.preset = (o.preset < 3 && slotOf[o.preset] >= 0) ? (uint8_t)slotOf[o.preset] : 0;
  n.format = (Format)o.format;
  n.density = o.density;
  n.feedMm = feedPxToMm(o.feedRows);
  n.speed = o.speed < (uint8_t)Speed::COUNT ? (Speed)o.speed : Speed::Normal;
  n.mirror = o.mirror;
  n.flip = o.flip;
  n.light = o.light < (uint8_t)Light::COUNT ? (Light)o.light : Light::Off;
  n.lcdLevel = o.lcdLevel;
  n.protocol = o.protocol < (uint8_t)ProtoChoice::COUNT ? (ProtoChoice)o.protocol : ProtoChoice::Auto;
  memcpy(n.printerAddr, o.printerAddr, sizeof n.printerAddr);
  n.printerAddrType = o.printerAddrType;
  memcpy(n.printerName, o.printerName, sizeof n.printerName);
  n.sdSave = o.sdSave < (uint8_t)SdSave::COUNT ? (SdSave)o.sdSave : SdSave::Both;
  n.exposure = o.exposure;
  n.orient = (Orient)o.orient;
  n.shutterSound = o.shutterSound;
  n.camMhz = o.camMhz;
}
}  // namespace

void load() {
  Preferences p;
  // read-write öffnen: beim allerersten Start existiert der Namensraum noch nicht
  if (!p.begin("thermocam", false)) return;
  const size_t len = p.getBytesLength("s");
  constexpr size_t kMax = sizeof(Settings) > sizeof(SettingsV13) ? sizeof(Settings) : sizeof(SettingsV13);
  static uint8_t buf[kMax];
  if (len >= 2 && len <= kMax && p.getBytes("s", buf, kMax) == len) {
    if (buf[0] < 14) {  // Version steht vorn
      SettingsV13 old;
      if (len <= sizeof old) {
        memcpy(&old, buf, len);  // kürzere (ältere) Blöcke: Rest bleibt auf Standard
        Settings tmp;
        upgrade(old, tmp);
        if (old.version == 13) {
          g_settings = tmp;
          g_dirty = true;  // im neuen Aufbau speichern
          g_dirtyAt = millis();
        }
      }
    } else if (len <= sizeof(Settings)) {
      Settings tmp;  // neue Felder werden hinten angehängt
      memcpy(&tmp, buf, len);
      if (tmp.version == 14) {  // gleicher Aufbau, nur der Abreißrand in mm
        tmp.feedMm = feedPxToMm(tmp.feedMm);
        tmp.version = 15;
      }
      if (tmp.version == 15) {  // gleicher Aufbau, das freie Byte wird zum Auto-Aus
        tmp.autoOffMin = Settings().autoOffMin;
        tmp.version = 16;
        g_dirty = true;
        g_dirtyAt = millis();
      }
      if (tmp.version == Settings().version) g_settings = tmp;
    }
  }
  p.end();
  g_settings.zoom = false;   // startet wie jede Kamera ohne Zoom
  g_settings.exposure = 0;   // und ohne Belichtungskorrektur
  // Vier feste Looks: Raster und Name je Platz vorgegeben (ältere Stände konnten beides
  // ändern); die Tonwert-Einstellungen bleiben
  for (int i = 0; i < kLooks; ++i) {
    Look& l = g_settings.looks[i];
    l.dither = kLookDither[i];
    snprintf(l.name, sizeof l.name, "%s", img::ditherName(l.dither));
  }
}

void save() {
  Preferences p;
  if (!p.begin("thermocam", false)) return;
  p.putBytes("s", &g_settings, sizeof(Settings));
  p.end();
  g_dirty = false;
}

void markDirty() {
  ++g_changes;
  g_dirty = true;
  g_dirtyAt = millis();
}

void loop() {
  if (g_dirty && millis() - g_dirtyAt > 3000) save();
}

const char* formatName(Format f, Orient o) {
  // Seitenverhältnis so, wie man die Kamera hält (Breite:Höhe); Display 240x284 ~ 5:6
  const bool quer = o == Orient::Quer;
  switch (f) {
    case Format::Screen: return quer ? "Full 6:5" : "Full 5:6";
    case Format::Square: return "Square 1:1";
    case Format::Wide: return quer ? "Wide 12:5" : "Wide 5:12";
    default: return "?";
  }
}

const char* lightName(Light l) {
  switch (l) {
    case Light::Off: return "Off";
    case Light::Flash: return "Flash";
    case Light::On: return "Steady";
    default: return "?";
  }
}

const char* sdSaveName(SdSave v) {
  switch (v) {
    case SdSave::Off: return "Off";
    case SdSave::Photo: return "Photo";
    case SdSave::Both: return "Photo+print";
    default: return "?";
  }
}

int autoOffIndex(uint8_t min) {
  for (int i = 0; i < kAutoOffCount; ++i)
    if (kAutoOffMin[i] == min) return i;
  return 2;
}

const char* autoOffName(int index) {
  static const char* const n[] = {"Never", "2 min", "5 min", "10 min", "30 min"};
  static_assert(sizeof n / sizeof *n == kAutoOffCount, "Namen passen nicht zu kAutoOffMin");
  return index >= 0 && index < kAutoOffCount ? n[index] : "?";
}

uint32_t changeCount() { return g_changes; }

int camMhzIndex(uint8_t mhz) {
  for (int i = 0; i < kCamMhzCount; ++i)
    if (kCamMhz[i] == mhz) return i;
  return 1;
}

const char* orientName(Orient o) {
  switch (o) {
    case Orient::Hoch: return "Portrait";
    case Orient::Quer: return "Landscape";
    default: return "?";
  }
}

String exposureText(int ev) {
  if (!ev) return "0";
  return (ev > 0 ? "+" : "-") + String(abs(ev));
}

const char* speedName(Speed s) {
  switch (s) {
    case Speed::Fast: return "Fast";
    case Speed::Normal: return "Normal";
    case Speed::Slow: return "Slow";
    default: return "?";
  }
}

uint8_t speedValue(Speed s) {
  switch (s) {
    case Speed::Fast: return 10;
    case Speed::Slow: return 40;
    default: return 22;
  }
}

const char* protoName(ProtoChoice p) {
  switch (p) {
    case ProtoChoice::Auto: return "Auto";
    case ProtoChoice::V5G: return "V5G";
    case ProtoChoice::V5X: return "V5X";
    default: return "?";
  }
}

void resetLook(Settings& s, int index) {
  if (index < 0 || index >= kLooks) return;
  s.looks[index] = Settings().looks[index];
}

img::ProcParams procParams(const Settings& s, uint8_t lo, uint8_t hi) {
  const Look& l = look(s);
  img::ProcParams p;
  p.tone.brightness = l.brightness;
  p.tone.exposure = s.exposure;
  p.tone.contrast = l.contrast;
  p.tone.gamma10 = l.gamma10;
  p.tone.autoLevel = l.autoLevel;
  p.tone.lo = lo;
  p.tone.hi = hi;
  p.sharpen = l.sharpen;
  p.dither = l.dither;
  return p;
}

}  // namespace settings
