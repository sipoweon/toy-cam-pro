// ThermoCam – Sofortbildkamera aus Elecrow AI Camera Module + BLE-Thermodrucker
//
// Core 1: Kamera, Vorschau, Bedienung (Arduino-loop)
// Core 0: BLE-Druckertask (Verbindung, Rastern in Druckauflösung, Senden),
//         Web-Task (WLAN-Einstellungsseite fürs Handy, nur bei Bedarf aktiv)
#include <Arduino.h>
#include <Preferences.h>

#include "src/board.h"
#include "src/camera.h"
#include "src/printer.h"
#include "src/settings.h"
#include "src/sound.h"
#include "src/ui.h"
#include "src/storage.h"
#include "src/web.h"

// Version: setzt der GitHub-Build (-DFW_VERSION=\"v0.1.0\"), sonst "dev"
#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// Neustart-Schleife bei leerem Akku: Display und Kamera ziehen beim Start so viel Strom,
// dass die Spannung einbricht und der ESP32 neu startet (Display flackert, der Akku lädt
// kaum). Jeder Start nach einem Spannungs-Reset zählt im Flash mit; 2 s nach dem Start
// (Display und Kamera laufen dann) wird der Zähler gelöscht. Kurz genug, dass Ein- und
// Ausschalten mit einem Schalter in der Akkuleitung nicht als Schleife zählt. Brownout oder drei abgebrochene Starts in Folge: aus, ohne Display
// und Kamera, bis nach dem Laden jemand die AI-Taste klickt.
static constexpr uint8_t kMaxFailedBoots = 3;
static bool g_bootCounted = false;

static void bootGuard(esp_reset_reason_t reason) {
  if (reason != ESP_RST_BROWNOUT && reason != ESP_RST_POWERON) return;  // Reset-Taste, Flashen, ...
  Preferences p;
  if (!p.begin("boot", false)) return;
  const uint8_t n = p.getUChar("fail", 0);
  if (reason == ESP_RST_BROWNOUT || n >= kMaxFailedBoots) {
    p.putUChar("fail", 0);
    p.end();
    Serial.printf("[boot] Akku zu schwach (%s): bleibe aus. Laden, dann AI-Taste klicken.\n",
                  reason == ESP_RST_BROWNOUT ? "Brownout" : "Neustart-Schleife");
    board::powerOffLowBattery();
  }
  p.putUChar("fail", n + 1);
  p.end();
  g_bootCounted = true;
}

static void bootGuardDone() {
  if (!g_bootCounted || millis() < 2000) return;
  g_bootCounted = false;
  Preferences p;
  if (p.begin("boot", false)) {
    p.putUChar("fail", 0);
    p.end();
  }
}

void setup() {
  Serial.begin(115200);
  // Startgrund: zweimal hintereinander POWERON heißt, der Start lief doppelt
  static const char* const kReason[] = {"?",     "POWERON", "EXT",   "SW",  "PANIC", "INT_WDT",
                                        "TASK_WDT", "WDT",   "DEEPSLEEP", "BROWNOUT", "SDIO",
                                        "USB",   "JTAG",    "EFUSE", "PWR_GLITCH", "CPU_LOCKUP"};
  const int r = (int)esp_reset_reason();
  Serial.printf("\n[ThermoCam] %s, Start (%s) nach %lu ms\n", FW_VERSION,
                r >= 0 && r < (int)(sizeof kReason / sizeof *kReason) ? kReason[r] : "?",
                (unsigned long)millis());
  bootGuard(esp_reset_reason());

  settings::load();
  board::begin();  // hält die Versorgung (Akku) und schaltet den Lautsprecher stumm
  Serial.printf("[boot] Versorgung an nach %lu ms\n", (unsigned long)millis());

  // Display (SPI) und Kamera (eigener I2C-Bus, DMA) brauchen je ein paar hundert ms und
  // haben nichts gemeinsam: Das Display startet auf Core 0, die Kamera gleichzeitig hier
  // auf Core 1 (ihre Interrupts bleiben so auf dem Vorschau-Kern).
  static SemaphoreHandle_t lcdDone = xSemaphoreCreateBinary();
  xTaskCreatePinnedToCore(
      [](void*) {
        lcd.init();
        // Startschrift in der eingestellten Ausrichtung, danach wieder 0 (die Oberfläche
        // dreht nur ihren Canvas, siehe ui.cpp)
        const Orient o = settings::get().orient;
        lcd.setRotation(o == Orient::Quer ? 1 : 0);
        lcd.fillScreen(TFT_BLACK);
        lcd.setFont(&lgfx::fonts::efontJA_16);
        lcd.setTextColor(TFT_WHITE);
        lcd.setTextDatum(lgfx::textdatum_t::middle_center);
        lcd.drawString("ThermoCam", lcd.width() / 2, lcd.height() / 2);
        lcd.setRotation(0);
        board::setBacklight(settings::get().lcdLevel);
        Serial.printf("[boot] Display an nach %lu ms\n", (unsigned long)millis());
        xSemaphoreGive(lcdDone);
        vTaskDelete(nullptr);
      },
      "lcdinit", 8192, nullptr, 2, nullptr, 0);

  const bool camOk = cam::begin(settings::get().camMhz);
  Serial.printf("[boot] Kamera bereit nach %lu ms\n", (unsigned long)millis());
  xSemaphoreTake(lcdDone, portMAX_DELAY);
  sound::begin(settings::get().shutterSound);  // Auslöseton (I2S), Verstärker bleibt stumm
  printer::begin();
  web::begin();
  ui::begin(camOk);
  storage::begin();  // SD-Karte im Hintergrund einbinden
  Serial.printf("[ThermoCam] Kamera %s, PSRAM %u KB\n", camOk ? "ok" : "FEHLER",
                (unsigned)(ESP.getPsramSize() / 1024));
  Serial.printf("[boot] Start fertig nach %lu ms\n", (unsigned long)millis());
}

void loop() {
  ui::loop();
  bootGuardDone();
}
