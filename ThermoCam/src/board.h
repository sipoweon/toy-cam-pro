// Board-Grundfunktionen: Display, Touch, IO-Expander (Strom, Licht, LED)
#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "config.h"

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7789 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Touch_CST816S _touch;

 public:
  LGFX();
};

extern LGFX lcd;

namespace board {
bool begin();                      // I2C + AW9523, Versorgung halten
void setBacklight(uint8_t level);  // 0..10
void setLight(bool on);            // Zusatzlicht
void setRgb(uint8_t r, uint8_t g, uint8_t b);
bool shutterDown();                // AI-Taste oder externer Auslöser (UART-RX) gedrückt?

// Akku der Kamera. Die Platine misst ihn nicht selbst, nur ein nachgerüsteter Messchip
// MAX17048 an den I2C-Pads P1–P4. Ohne Chip ist present false.
struct Battery {
  bool present = false;
  int percent = -1;       // 0..100
  bool charging = false;  // Ladestrom fließt
};
Battery battery();  // liest den Chip höchstens alle 2 s
bool readTouch(int& x, int& y);    // korrigierte Display-Koordinaten
void setSpeaker(bool on);          // Lautsprecher-Verstärker (sonst stumm)
// Aus: Display, Licht und Peripherie abschalten, Tiefschlaf. AI-Taste (GPIO0) mindestens
// POWER_ON_HOLD_MS halten weckt die Kamera beim Loslassen wieder (= Neustart). Wartet, bis die Taste losgelassen ist.
// lightSleep: leichter Schlaf statt Tiefschlaf, damit auch der externe Auslöser (GPIO44, kein
// RTC-Pin) wecken kann. WLAN und Bluetooth müssen dann schon aus sein.
void powerOff(bool lightSleep);
// Akku zu schwach (Neustart-Schleife): ohne Display und Kamera gleich in den Tiefschlaf.
// Ein Klick auf die AI-Taste startet wieder (nach dem Laden).
void powerOffLowBattery();  // kehrt nicht zurück

// Display und SD-Karte teilen sich die CS-Leitung: Zugriffe gegenseitig ausschließen
void lockDisplay();
void unlockDisplay();
}  // namespace board
