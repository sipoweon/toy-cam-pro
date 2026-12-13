#include "board.h"

#include <Arduino.h>

#include <algorithm>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/rtc_io_reg.h>
#include <ulp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

LGFX::LGFX() {
  {
    auto c = _bus.config();
    c.spi_host = SPI3_HOST;
    c.spi_mode = 0;
    c.freq_write = 60000000;
    c.freq_read = 16000000;
    c.spi_3wire = true;
    c.use_lock = true;
    c.dma_channel = SPI_DMA_CH_AUTO;
    c.pin_sclk = cfg::PIN_LCD_SCK;
    c.pin_mosi = cfg::PIN_LCD_MOSI;
    c.pin_miso = -1;
    c.pin_dc = cfg::PIN_LCD_DC;
    _bus.config(c);
    _panel.setBus(&_bus);
  }
  {
    auto c = _panel.config();
    c.pin_cs = cfg::PIN_LCD_CS;
    c.pin_rst = -1;
    c.pin_busy = -1;
    c.memory_width = cfg::LCD_W;
    c.memory_height = cfg::LCD_H;
    c.panel_width = cfg::LCD_W;
    c.panel_height = cfg::LCD_H;
    c.offset_x = 0;
    c.offset_y = 0;
    c.offset_rotation = 0;
    c.dummy_read_pixel = 16;
    c.dummy_read_bits = 1;
    c.readable = true;
    c.invert = true;
    c.rgb_order = false;
    c.dlen_16bit = false;
    c.bus_shared = true;
    _panel.config(c);
  }
  {
    auto c = _touch.config();
    c.x_min = 0;
    c.x_max = cfg::LCD_W - 1;
    c.y_min = 0;
    c.y_max = cfg::LCD_H - 1;
    c.pin_int = cfg::PIN_TP_INT;
    c.bus_shared = false;
    c.offset_rotation = 2;
    c.i2c_port = cfg::I2C_PORT;
    c.i2c_addr = 0x15;
    c.pin_sda = cfg::PIN_I2C_SDA;
    c.pin_scl = cfg::PIN_I2C_SCL;
    c.freq = 400000;
    _touch.config(c);
    _panel.setTouch(&_touch);
  }
  setPanel(&_panel);
}

LGFX lcd;

// ------------------------------------------------------------- AW9523 ----
// Eigener Mini-Treiber über LovyanGFX' I2C-Funktionen, damit Touch und
// IO-Expander denselben I2C-Treiber benutzen.
namespace {
constexpr uint8_t REG_ID = 0x10, REG_OUT0 = 0x02, REG_CFG0 = 0x04, REG_INT0 = 0x06,
                  REG_GCR = 0x11, REG_LEDMODE0 = 0x12, REG_RESET = 0x7F;
constexpr uint32_t I2C_FREQ = 100000;
bool g_awOk = false;

bool awWrite(uint8_t reg, uint8_t val) {
  return lgfx::i2c::writeRegister8(cfg::I2C_PORT, cfg::AW9523_ADDR, reg, val, 0, I2C_FREQ).has_value();
}
// Bit setzen/löschen per Read-Modify-Write
bool awBit(uint8_t reg, int bit, bool v) {
  const uint8_t m = (uint8_t)(1u << bit);
  return lgfx::i2c::writeRegister8(cfg::I2C_PORT, cfg::AW9523_ADDR, reg, v ? m : 0, (uint8_t)~m,
                                   I2C_FREQ)
      .has_value();
}
void awOutputPin(int pin, bool value) {
  awBit(REG_OUT0 + pin / 8, pin % 8, value);
  awBit(REG_LEDMODE0 + pin / 8, pin % 8, true);  // GPIO-Modus
  awBit(REG_CFG0 + pin / 8, pin % 8, false);     // Ausgang
}
void awLedPin(int pin) {
  awBit(REG_CFG0 + pin / 8, pin % 8, false);
  awBit(REG_LEDMODE0 + pin / 8, pin % 8, false);  // LED-/PWM-Modus
}
void awPwm(int pin, uint8_t val) {
  uint8_t reg;
  if (pin <= 7) reg = 0x24 + pin;
  else if (pin <= 11) reg = 0x20 + pin - 8;
  else reg = 0x2C + pin - 12;
  awWrite(reg, val);
}
}  // namespace

namespace board {

static SemaphoreHandle_t g_displayLock = nullptr;

void lockDisplay() {
  if (g_displayLock) xSemaphoreTake(g_displayLock, portMAX_DELAY);
}
void unlockDisplay() {
  if (g_displayLock) xSemaphoreGive(g_displayLock);
}

static void gaugeDetect();

bool begin() {
  if (!g_displayLock) g_displayLock = xSemaphoreCreateMutex();
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_ULP)
    Serial.println("[board] mit der AI-Taste eingeschaltet");
  rtc_gpio_deinit((gpio_num_t)cfg::PIN_SHUTTER);  // nach dem Tiefschlaf wieder normaler GPIO
  pinMode(cfg::PIN_SHUTTER, INPUT_PULLUP);
  pinMode(cfg::PIN_SHUTTER_EXT, INPUT_PULLUP);  // löst RX vom UART, TX sendet weiter
  lgfx::i2c::init(cfg::I2C_PORT, cfg::PIN_I2C_SDA, cfg::PIN_I2C_SCL);
  delay(20);
  // Nach dem Tiefschlaf ist die geschaltete 3V3-Schiene (Display, Kamera, SD) leer. Der
  // Reset des AW9523 schaltet sie ein (Werkszustand P1_0 = an): Ihre leeren Kondensatoren
  // ziehen 3V3_1 so weit herunter, dass der ESP32 neu startet (rst:0x1 POWERON). Harmlos,
  // solange die AI-Taste dabei losgelassen ist (sonst Flash-Modus, siehe powerOff()).
  awWrite(REG_RESET, 0x00);
  delay(5);
  auto id = lgfx::i2c::readRegister8(cfg::I2C_PORT, cfg::AW9523_ADDR, REG_ID, I2C_FREQ);
  g_awOk = id.has_value() && id.value() == 0x23;
  if (!g_awOk) {
    Serial.println("[board] AW9523 nicht gefunden!");
    return false;
  }
  awWrite(REG_CFG0, 0xFF);  // alle Pins Eingang
  awWrite(REG_CFG0 + 1, 0xFF);
  awWrite(REG_INT0, 0xFF);  // keine Interrupts
  awWrite(REG_INT0 + 1, 0xFF);
  awWrite(REG_GCR, 0x10);   // Port 0 Push-Pull
  awOutputPin(cfg::AW_POWER, true);  // Versorgung halten
  awOutputPin(cfg::AW_MUTE, true);   // Lautsprecher stumm
  awOutputPin(cfg::AW_LIGHT, false);
  awLedPin(cfg::AW_LED_R);
  awLedPin(cfg::AW_LED_G);
  awLedPin(cfg::AW_LED_B);
  awLedPin(cfg::AW_BACKLIGHT);
  setRgb(0, 0, 0);
  awPwm(cfg::AW_BACKLIGHT, 0);
  gaugeDetect();
  return true;
}

void setBacklight(uint8_t level) {
  if (!g_awOk) return;
  if (level > 10) level = 10;
  // wie Elecrow: 0 = aus, sonst 55..255
  awPwm(cfg::AW_BACKLIGHT, level ? (uint8_t)(55 + level * 20) : 0);
}

void setLight(bool on) {
  if (g_awOk) awBit(REG_OUT0 + cfg::AW_LIGHT / 8, cfg::AW_LIGHT % 8, on);
}

void setRgb(uint8_t r, uint8_t g, uint8_t b) {
  if (!g_awOk) return;
  awPwm(cfg::AW_LED_R, r);
  awPwm(cfg::AW_LED_G, g);
  awPwm(cfg::AW_LED_B, b);
}

bool shutterDown() {
  return digitalRead(cfg::PIN_SHUTTER) == LOW || digitalRead(cfg::PIN_SHUTTER_EXT) == LOW;
}

// ------------------------------------------------- Akku-Messchip MAX17048 ----
static bool g_gauge = false;
static Battery g_bat;
static uint32_t g_batAt = 0;

static bool gaugeRead(uint8_t reg, uint16_t& v) {
  uint8_t r[2];
  if (!lgfx::i2c::transactionWriteRead(cfg::I2C_PORT, cfg::GAUGE_ADDR, &reg, 1, r, 2, I2C_FREQ).has_value())
    return false;
  v = (uint16_t)(r[0] << 8 | r[1]);
  return true;
}

static void gaugeDetect() {
  uint16_t ver = 0;  // Register VERSION: MAX17048/49 melden 0x001x
  g_gauge = gaugeRead(0x08, ver) && (ver & 0xFFF0) == 0x0010;
  g_bat.present = g_gauge;
  if (g_gauge) Serial.printf("[board] Akku-Messchip MAX17048 gefunden (Version 0x%04x)\n", ver);
}

Battery battery() {
  if (!g_gauge || (g_batAt && millis() - g_batAt < 2000)) return g_bat;
  g_batAt = millis();
  uint16_t soc, crate;
  if (gaugeRead(0x04, soc) && gaugeRead(0x16, crate)) {
    // SOC: oberes Byte = %, unteres 1/256 %. CRATE: Änderung in 0,208 %/h, mit Vorzeichen.
    g_bat.percent = std::min(100, (int)((soc + 128) >> 8));
    const int rate = (int16_t)crate;
    // Laden: deutlich steigend (> 2 %/h), Ende mit etwas Abstand (< 0,6 %/h), damit die
    // Anzeige beim Voll-Werden nicht flackert
    if (rate > 10) g_bat.charging = true;
    else if (rate < 3) g_bat.charging = false;
  }
  return g_bat;
}

bool readTouch(int& x, int& y) {
  int32_t tx = 0, ty = 0;
  if (!lcd.getTouch(&tx, &ty)) return false;  // wie Elecrow (inkl. offset_rotation)
  if (cfg::TOUCH_FLIP_X) tx = cfg::LCD_W - tx;
  ty += cfg::TOUCH_OFFSET_Y;
  x = tx < 0 ? 0 : (tx >= cfg::LCD_W ? cfg::LCD_W - 1 : tx);
  y = ty < 0 ? 0 : (ty >= cfg::LCD_H ? cfg::LCD_H - 1 : ty);
  return true;
}

void setSpeaker(bool on) {
  if (g_awOk) awBit(REG_OUT0 + cfg::AW_MUTE / 8, cfg::AW_MUTE % 8, !on);
}

// Wecken über den ULP-Coprozessor statt direkt über GPIO0 (ext0): GPIO0 ist der
// Boot-Pin. Weckt ihn das Drücken selbst, ist er beim Neustart noch LOW und der ESP32
// bleibt im Flash-Modus hängen (Display bleibt dunkel, nur Reset hilft). Der ULP schaut
// alle 20 ms nach der Taste und weckt erst nach dem Loslassen, wenn sie lange genug
// gedrückt war (nur gegen Störimpulse; ein normaler Klick reicht).
static constexpr uint32_t ULP_VAR = 100;  // Zähler (Wort im RTC-Speicher, hinter dem Programm)
static constexpr uint32_t ULP_PERIOD_US = 20000;
static constexpr int ULP_MIN_SAMPLES = cfg::POWER_ON_HOLD_MS * 1000 / ULP_PERIOD_US;

static bool armUlpWake() {
  const int io = rtc_io_number_get((gpio_num_t)cfg::PIN_SHUTTER);
  if (io < 0) return false;
  const uint32_t bit = RTC_GPIO_IN_NEXT_S + io;
  const ulp_insn_t prog[] = {
      I_MOVI(R3, ULP_VAR),
      I_RD_REG(RTC_GPIO_IN_REG, bit, bit),  // R0 = Pegel der Taste
      M_BG(1, 0),                           // HIGH = nicht gedrückt
      I_LD(R1, R3, 0),                      // gedrückt: mitzählen
      I_ADDI(R1, R1, 1),
      I_ST(R1, R3, 0),
      I_HALT(),
      M_LABEL(1),
      I_LD(R0, R3, 0),
      M_BG(2, ULP_MIN_SAMPLES - 1),         // lange genug gedrückt -> wecken
      I_MOVI(R1, 0),                        // sonst zu kurz: Zähler zurück
      I_ST(R1, R3, 0),
      I_HALT(),
      M_LABEL(2),
      I_WAKE(),
      I_END(),                              // ULP-Timer aus
      I_HALT(),
  };
  size_t n = sizeof(prog) / sizeof(prog[0]);
  if (ulp_process_macros_and_load(0, prog, &n) != ESP_OK || n >= ULP_VAR) return false;
  RTC_SLOW_MEM[ULP_VAR] = 0;
  rtc_gpio_init((gpio_num_t)cfg::PIN_SHUTTER);
  rtc_gpio_set_direction((gpio_num_t)cfg::PIN_SHUTTER, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en((gpio_num_t)cfg::PIN_SHUTTER);
  rtc_gpio_pulldown_dis((gpio_num_t)cfg::PIN_SHUTTER);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);  // RTC-GPIO lesbar halten
  ulp_set_wakeup_period(0, ULP_PERIOD_US);
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK || ulp_run(0) != ESP_OK) return false;
  return true;
}

// Aus: GPIO44 (externer Auslöser) ist kein RTC-Pin und kann nicht aus dem Tiefschlaf
// wecken. Deshalb leichter Schlaf, aus dem jede der beiden Tasten weckt. Wie beim ULP zählt
// erst ein Druck von POWER_ON_HOLD_MS, gestartet wird nach dem Loslassen (GPIO0 ist der
// Boot-Pin). Braucht mehr Strom als der Tiefschlaf (der ESP32-S3 allein ~0,25 mA).
//
// Eine Taste, die länger als STUCK_MS gedrückt bleibt (in der Tasche eingeklemmt, Kabel
// gegen Masse), ist kein Klick: Sie weckt dann nicht mehr bei jedem Durchlauf (das hielte
// den ESP32 wach und leerte den Akku), sondern wird nur noch einmal pro Sekunde angesehen,
// bis sie losgelassen ist. Die andere Taste weckt weiter sofort.
static constexpr uint32_t STUCK_MS = 3000;

[[noreturn]] static void lightSleepOff() {
  Serial.println("[board] aus (leichter Schlaf, ein Klick auf den Auslöser weckt)");
  const gpio_num_t pins[2] = {(gpio_num_t)cfg::PIN_SHUTTER, (gpio_num_t)cfg::PIN_SHUTTER_EXT};
  bool stuck[2] = {false, false};
  esp_sleep_enable_gpio_wakeup();
  for (;;) {
    bool anyStuck = false;
    for (int i = 0; i < 2; ++i) {
      if (stuck[i]) gpio_wakeup_disable(pins[i]);
      else gpio_wakeup_enable(pins[i], GPIO_INTR_LOW_LEVEL);
      anyStuck |= stuck[i];
    }
    if (anyStuck) esp_sleep_enable_timer_wakeup(1000000);
    else esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    Serial.flush();
    esp_light_sleep_start();
    for (int i = 0; i < 2; ++i)
      if (stuck[i] && digitalRead(pins[i]) == HIGH) {
        stuck[i] = false;
        Serial.printf("[board] GPIO%d wieder frei\n", (int)pins[i]);
      }
    int p = -1;  // gedrückte Taste, die wecken darf
    for (int i = 0; i < 2 && p < 0; ++i)
      if (!stuck[i] && digitalRead(pins[i]) == LOW) p = i;
    if (p < 0) continue;  // Zeitgeber oder Störimpuls
    const uint32_t t0 = millis();
    while (digitalRead(pins[p]) == LOW && millis() - t0 < STUCK_MS) delay(10);
    if (digitalRead(pins[p]) == LOW) {
      stuck[p] = true;
      Serial.printf("[board] GPIO%d bleibt gedrückt: zählt nicht als Klick\n", (int)pins[p]);
      continue;
    }
    const bool longEnough = millis() - t0 >= cfg::POWER_ON_HOLD_MS;
    delay(50);  // Prellen abwarten
    if (longEnough) {
      Serial.println("[board] mit dem Auslöser eingeschaltet");
      Serial.flush();
      // Geschaltete 3V3-Schiene schon jetzt einschalten: Das Laden ihrer Kondensatoren setzt
      // den ESP32 ohnehin zurück (POWERON). Später in begin() gäbe das einen zweiten
      // kompletten Start. Kommt kein Reset, startet esp_restart() neu.
      if (g_awOk) awBit(REG_OUT0 + cfg::AW_POWER / 8, cfg::AW_POWER % 8, true);
      delay(30);
      esp_restart();
    }
  }
}

// Akku zu schwach zum Starten: nur die Versorgung der Peripherie aus (der AW9523 schaltet
// sie nach einem Reset selbst ein) und Tiefschlaf. Kein Display, keine Kamera, kein Funk,
// sonst bricht die Spannung wieder ein und der Start beginnt von vorn (Display flackert).
void powerOffLowBattery() {
  lgfx::i2c::init(cfg::I2C_PORT, cfg::PIN_I2C_SDA, cfg::PIN_I2C_SCL);
  auto id = lgfx::i2c::readRegister8(cfg::I2C_PORT, cfg::AW9523_ADDR, REG_ID, I2C_FREQ);
  g_awOk = id.has_value() && id.value() == 0x23;
  if (g_awOk) {
    awOutputPin(cfg::AW_POWER, false);
    awOutputPin(cfg::AW_MUTE, true);
  }
  powerOff(false);
}

void powerOff(bool lightSleep) {
  setBacklight(0);
  setLight(false);
  setRgb(0, 0, 0);
  setSpeaker(false);
  if (g_awOk) awBit(REG_OUT0 + cfg::AW_POWER / 8, cfg::AW_POWER % 8, false);
  // Erst loslassen, sonst zählt der ULP das Halten zum Ausschalten als neuen Druck. Höchstens
  // STUCK_MS warten: Eine dauerhaft gedrückte Taste darf den ESP32 nicht wach halten.
  const uint32_t t0 = millis();
  while (shutterDown() && millis() - t0 < STUCK_MS) delay(10);
  delay(50);  // Prellen abwarten
  if (lightSleep) lightSleepOff();
  if (armUlpWake()) {
    Serial.println("[board] aus (Tiefschlaf, ein Klick auf die AI-Taste weckt)");
  } else {  // Notlösung: direkt über GPIO0 (Taste beim Aufwachen kurz halten, sonst Reset)
    Serial.println("[board] aus (Tiefschlaf, ULP nicht verfügbar, Wecken über GPIO0)");
    rtc_gpio_pullup_en((gpio_num_t)cfg::PIN_SHUTTER);
    rtc_gpio_pulldown_dis((gpio_num_t)cfg::PIN_SHUTTER);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)cfg::PIN_SHUTTER, 0);
  }
  Serial.flush();
  esp_deep_sleep_start();
}

}  // namespace board
