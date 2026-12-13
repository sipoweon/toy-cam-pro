// Einstellungen (im NVS-Flash gespeichert)
#pragma once

#include <Arduino.h>  // String
#include <stdint.h>

#include "imaging.h"

// Screen = Seitenverhältnis des Displays (Vollbild-Sucher = Druck), 384 x 454.
// Wide = zwei Vollbilder nebeneinander (quer gehalten): 384 x 908, ein langer Streifen.
enum class Format : uint8_t { Screen = 0, Square, Wide, COUNT };
enum class Light : uint8_t { Off = 0, Flash, On, COUNT };
enum class ProtoChoice : uint8_t { Auto = 0, V5G, V5X, COUNT };
// Motortempo beim Drucken. Langsamer = mehr Zugkraft (dickes/Sticker-Papier)
enum class Speed : uint8_t { Fast = 0, Normal, Slow, COUNT };
// Was beim Auslösen auf der microSD-Karte landet
enum class SdSave : uint8_t { Off = 0, Photo, Both, COUNT };
// Wie die Kamera gehalten wird (dreht die Bedienelemente und die Fotos auf der SD-Karte).
// Quer = gegen den Uhrzeigersinn gedreht (Oberkante zeigt nach links).
enum class Orient : uint8_t { Hoch = 0, Quer, COUNT };

// Ein "Look" = eines der vier Rasterverfahren mit seinen Tonwert-Einstellungen. Raster und
// Name stehen fest (kLookDither), einstellbar sind Helligkeit, Kontrast, Gamma, Schärfe und
// Auto-Kontrast. An der Kamera wird mit ‹ › gewechselt.
struct Look {
  char name[16];
  img::Dither dither;
  int8_t brightness;  // -5..5
  int8_t contrast;    // -5..5
  uint8_t gamma10;    // 5..25
  uint8_t sharpen;    // 0..3
  bool autoLevel;
};
constexpr int kLooks = 4;
constexpr int kFeedMmMax = 30;  // Abreißrand höchstens 30 mm
constexpr int kDotsPerMm = 8;   // 203 dpi
constexpr img::Dither kLookDither[kLooks] = {img::Dither::Atkinson, img::Dither::Stucki,
                                             img::Dither::BlueNoise, img::Dither::Halftone};

// Ab v14 (v15: Abreißrand in mm statt Punkten, v16: Auto-Aus). Ältere Blöcke (3 Looks, alte Rasternummern) übersetzt settings::load().
struct Settings {
  uint8_t version = 16;
  Format format = Format::Screen;
  Look looks[kLooks] = {
      // Name = Rasterverfahren (fest, siehe kLookDither)
      {"Atkinson", img::Dither::Atkinson, 0, 1, 12, 1, true},
      {"Stucki", img::Dither::Stucki, 0, 2, 12, 1, true},
      {"Blue Noise", img::Dither::BlueNoise, 0, 3, 11, 2, true},
      {"Halftone", img::Dither::Halftone, 1, 0, 13, 0, true},
  };
  uint8_t preset = 0;      // aktiver Look
  uint8_t density = 3;     // 1..5
  uint8_t feedMm = 5;      // Abreißrand: leerer Vorschub nach dem Bild in mm (8 Punkte = 1 mm)
  Speed speed = Speed::Normal;
  bool mirror = false;
  bool flip = false;
  Light light = Light::Off;
  uint8_t lcdLevel = 8;    // 1..10
  ProtoChoice protocol = ProtoChoice::Auto;
  char printerAddr[18] = "";   // gespeicherter Drucker (leer = automatisch)
  uint8_t printerAddrType = 0;
  char printerName[24] = "";
  SdSave sdSave = SdSave::Both;
  int8_t exposure = 0;           // Belichtungskorrektur in Blenden, -3..+3 (Start immer 0)
  Orient orient = Orient::Quer;
  uint8_t shutterSound = 1;      // Auslöseton: 0 = aus, sonst Nummer in sound::name()
  uint8_t camMhz = 20;           // Kameratakt (8, 10, 16 oder 20 MHz)
  bool zoom = false;             // 2x: mittleres Viertel des Kamerabilds (nach dem Start aus)
  uint8_t autoOffMin = 5;        // Auto-Aus nach so vielen Minuten ohne Bedienung (0 = nie). v16, vorher frei
};

// Wählbare Kameratakte: ganzzahlige Teiler von 80 MHz (kein Taktzittern)
constexpr uint8_t kCamMhz[] = {8, 10, 16, 20};
constexpr int kCamMhzCount = sizeof(kCamMhz) / sizeof(kCamMhz[0]);
// Wählbare Zeiten fürs Auto-Aus in Minuten (0 = nie)
constexpr uint8_t kAutoOffMin[] = {0, 2, 5, 10, 30};
constexpr int kAutoOffCount = sizeof(kAutoOffMin) / sizeof(kAutoOffMin[0]);

namespace settings {
Settings& get();
inline Look& look(Settings& s) { return s.looks[s.preset % kLooks]; }
inline const Look& look(const Settings& s) { return s.looks[s.preset % kLooks]; }
// Tonwert-Einstellungen des Looks auf Werkswerte (Helligkeit, Kontrast, Gamma, ...)
void resetLook(Settings& s, int index);
void load();
void save();          // sofort speichern
void markDirty();     // verzögert speichern (Flash schonen)
void loop();          // speichert, wenn länger nichts geändert wurde

const char* formatName(Format f, Orient o);  // mit Seitenverhältnis, z. B. "Vollbild 6:5"
const char* lightName(Light l);
const char* protoName(ProtoChoice p);
const char* speedName(Speed s);
const char* sdSaveName(SdSave v);
int camMhzIndex(uint8_t mhz);  // Index in kCamMhz (unbekannt -> 10 MHz)
int autoOffIndex(uint8_t min); // Index in kAutoOffMin (unbekannt -> 5 min)
const char* autoOffName(int index);  // "Never", "5 min", ...
uint32_t changeCount();        // zählt Änderungen (markDirty), z. B. vom Handy
const char* orientName(Orient o);
String exposureText(int stops);  // "+1", "-2", "0"
uint8_t speedValue(Speed s);  // V5G-Befehl BD: Schrittzeit des Motors (größer = langsamer)

img::ProcParams procParams(const Settings& s, uint8_t lo, uint8_t hi);
}  // namespace settings
