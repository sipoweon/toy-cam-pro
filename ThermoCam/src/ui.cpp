#include "ui.h"

#include <Arduino.h>
#include <math.h>

#include <algorithm>
#include <functional>
#include <vector>

#include "board.h"
#include "camera.h"
#include "config.h"
#include "imaging.h"
#include "printer.h"
#include "settings.h"
#include "sound.h"
#include "storage.h"
#include "web.h"

// Bedienung für das 240x284-Display mit runden Ecken:
//  - Bedienelemente groß (Touch-Fläche ≥ 44 px) und mit Abstand zu den Ecken
//  - Kamera: Vollbild-Sucher; Antippen blendet die Bedienelemente ein/aus
//  - Menü: Liste mit großen Zeilen; Werte werden auf einer eigenen Seite mit − / + geändert

namespace ui {

// ---------------------------------------------------------------- Farben ----
static uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return lcd.color565(r, g, b); }
static uint16_t swapped(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }

// Thermopapier-Look: warmweißes Papier, fast schwarze Punkte
static uint16_t C_PAPER, C_INK, C_BG, C_BAR, C_BAR2, C_TEXT, C_DIM, C_ACCENT, C_OK, C_WARN, C_ERR,
    C_BLUE;
static uint16_t S_PAPER, S_INK;          // byte-getauscht für den Direktzugriff
static uint16_t S_PAPER_DIM, S_INK_DIM;  // außerhalb des Druckbereichs

static const lgfx::IFont* F_SMALL = &lgfx::fonts::efontJA_12;
static const lgfx::IFont* F_MED = &lgfx::fonts::efontJA_16;
static const lgfx::IFont* F_BIG = &lgfx::fonts::efontJA_24;

static LGFX_Sprite canvas(&lcd);

// Display und SD-Karte teilen sich die CS-Leitung -> Ausgabe unter der Sperre
static void pushCanvas() {
  board::lockDisplay();
  canvas.pushSprite(&lcd, 0, 0);
  board::unlockDisplay();
}

// Ausrichtung: Der Canvas wird dauerhaft gedreht (gilt nur fürs Zeichnen, nicht für
// pushSprite und den direkten Pufferzugriff des Suchers). Kamera und Display drehen sich
// gemeinsam, das Sucherbild steht also immer richtig; gedreht werden alle Bedienelemente,
// Menüs und die Touch-Koordinaten.
static int VW() { return canvas.width(); }  // Größe der (evtl. gedrehten) Ansicht
static int VH() { return canvas.height(); }

static uint8_t viewRotation() {
  switch (settings::get().orient) {
    case Orient::Quer: return 1;  // Oberkante der Ansicht = rechter Displayrand
    default: return 0;
  }
}

// Touch (Display hochkant) -> Koordinaten der Ansicht
static void toView(int& x, int& y) {
  const int px = x, py = y;
  switch (viewRotation()) {
    case 1:
      x = py;
      y = cfg::LCD_W - 1 - px;
      break;
    default: break;
  }
}


enum class Screen { Camera, Menu, List, Edit, Printers, Remote };  // Menu = Karten, List = Kategorie
static Screen g_screen = Screen::Camera;
static bool g_cameraOk = false;
static bool g_dirty = true;

// Kamera-Ansicht
static float g_lo = 0, g_hi = 255;  // geglättete Auto-Level-Werte
static bool g_controls = false;     // Bedienelemente eingeblendet (Start im Vollbild)
static uint32_t g_controlsAt = 0;   // letzte Berührung im Sucher: nach CONTROLS_HIDE_MS Vollbild
static constexpr uint32_t CONTROLS_HIDE_MS = 2000;
static bool g_shootRequest = false;
static bool g_shotRemote = false;   // vom Handy ausgelöst: Licht blitzt kurz als Bestätigung
static uint32_t g_freezeUntil = 0;  // nach dem Auslösen kurz Standbild
static uint32_t g_flashUntil = 0;
static int g_shotCount = 0;
static char g_toast[48] = "";
static uint32_t g_toastAt = 0;
static uint32_t g_lookToastAt = 0;  // großer Hinweis beim Look-Wechsel
static uint32_t g_fpsT0 = 0;
static int g_fpsFrames = 0, g_fps = 0;

// Touch
static bool g_touchDown = false;
static int g_tx0, g_ty0, g_tx, g_ty;
static bool g_dragging = false;
// Taster
static bool g_btnLast = false;
static uint32_t g_btnChange = 0;
static uint32_t g_btnDownAt = 0;
static bool g_btnArmed = true;        // nach dem Einschalten erst loslassen
static bool g_shotFromButton = false;  // Druck/Speichern erst beim Loslassen
static bool g_speakerOn = false;
static constexpr int EV_MIN = -3, EV_MAX = 3;  // Belichtungskorrektur in ganzen Blenden

// Handy-Verbindung
static uint32_t g_remoteViews0 = 0;  // Seitenaufrufe beim Öffnen des QR-Bildschirms

// Menü
static int g_menuScroll = 0;
static int g_menuScrollStart = 0;
static int g_editIdx = -1;
static int g_cat = 0;                    // geöffnete Menükategorie (Index in g_cats)
static Screen g_printersBack = Screen::Menu;  // wohin "Back" in der Druckerauswahl führt

static void toast(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_toast, sizeof g_toast, fmt, ap);
  va_end(ap);
  g_toastAt = millis();
  g_dirty = true;
}

static void applyLightSetting() {
  board::setLight(settings::get().light == Light::On && g_screen == Screen::Camera);
}

static void goCamera() {
  g_screen = Screen::Camera;
  g_controlsAt = millis();
  g_dirty = true;
  settings::markDirty();
  applyLightSetting();
}

// ----------------------------------------------------- Vorschau-Geometrie ----
// Vollbild-Sucher: Der Druckbereich wird so groß wie möglich gezeigt, der Rest des
// Displays mit dem angrenzenden Kamerabild gefüllt und abgedunkelt (wird nicht gedruckt).
struct View {
  img::Rect src;           // Ausschnitt aus dem Kamerabild
  int x, y, w, h;          // Lage auf dem Display
  int px, py, pw, ph;      // Druckbereich auf dem Display
};

static View viewFor(Format f, bool zoom, int fw, int fh) {
  const img::Rect c = cam::cropFor(f, fw, fh, zoom);
  const float s = std::min((float)cfg::PREVIEW_W / c.w, (float)cfg::PREVIEW_H / c.h);
  const int ew = std::min(fw, (int)(cfg::PREVIEW_W / s));
  const int eh = std::min(fh, (int)(cfg::PREVIEW_H / s));
  View v;
  v.src = {std::max(0, std::min(fw - ew, c.x + c.w / 2 - ew / 2)),
           std::max(0, std::min(fh - eh, c.y + c.h / 2 - eh / 2)), ew, eh};
  v.w = std::min(cfg::PREVIEW_W, (int)lroundf(ew * s));
  v.h = std::min(cfg::PREVIEW_H, (int)lroundf(eh * s));
  v.x = (cfg::PREVIEW_W - v.w) / 2;
  v.y = cfg::PREVIEW_Y + (cfg::PREVIEW_H - v.h) / 2;
  v.pw = std::min(v.w, (int)lroundf(c.w * s));
  v.ph = std::min(v.h, (int)lroundf(c.h * s));
  v.px = (cfg::PREVIEW_W - v.pw) / 2;
  v.py = cfg::PREVIEW_Y + (cfg::PREVIEW_H - v.ph) / 2;
  return v;
}

// Eine gerasterte Sucherzeile (0/1) in den Canvas: im Druckbereich Papier/Tinte,
// außerhalb abgedunkelt. Wird aus beiden Kernen aufgerufen (verschiedene Zeilen).
static void emitRow(void* ctx, int y, const uint8_t* bits) {
  const View& v = *(const View*)ctx;
  uint16_t* dst = (uint16_t*)canvas.getBuffer() + (size_t)(v.y + y) * cfg::LCD_W + v.x;
  const int dy = v.y + y;
  if (dy < v.py || dy >= v.py + v.ph) {
    for (int x = 0; x < v.w; ++x) dst[x] = bits[x] ? S_INK_DIM : S_PAPER_DIM;
    return;
  }
  const int a = v.px - v.x, b = a + v.pw;  // Druckbereich innerhalb der Zeile
  for (int x = 0; x < a; ++x) dst[x] = bits[x] ? S_INK_DIM : S_PAPER_DIM;
  for (int x = a; x < b; ++x) dst[x] = bits[x] ? S_INK : S_PAPER;
  for (int x = b; x < v.w; ++x) dst[x] = bits[x] ? S_INK_DIM : S_PAPER_DIM;
}

// Helfer auf Core 0: rechnet die untere Hälfte des Sucherbilds parallel zur oberen
struct PreviewWork {
  img::PreviewParams p;
  View v;
  int y0, y1;
  uint32_t hist[256];
};
static PreviewWork g_work;
static uint8_t* g_scratch[2] = {nullptr, nullptr};  // je Kern ein Zeilenpuffer (intern)
static TaskHandle_t g_helper = nullptr;
static SemaphoreHandle_t g_helperDone = nullptr;
static constexpr int kSeamWarmup = 8;  // Vorlauf-Zeilen gegen eine sichtbare Naht

static void helperTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    memset(g_work.hist, 0, sizeof g_work.hist);
    img::previewRows(g_work.p, g_work.y0, g_work.y1, kSeamWarmup, g_scratch[1], g_work.hist,
                     emitRow, &g_work.v);
    xSemaphoreGive(g_helperDone);
  }
}

static void initPreview() {
  const size_t n = img::previewScratchSize(cfg::LCD_W);
  for (auto& sc : g_scratch) {
    sc = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!sc) sc = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  }
  g_helperDone = xSemaphoreCreateBinary();
  // Priorität unter dem Drucker-Task (3): beim Drucken hat der Vorrang
  if (g_scratch[1] && g_helperDone)
    xTaskCreatePinnedToCore(helperTask, "preview", 4096, nullptr, 2, &g_helper, 0);
}

// ------------------------------------------------------------ Druckjobs ----
static printer::Job* newJob(uint8_t* gray, int w, int h) {
  auto* j = new printer::Job();
  j->gray = gray;
  j->w = (uint16_t)w;
  j->h = (uint16_t)h;
  const Settings& s = settings::get();
  j->density = s.density;
  j->feedRows = s.feedMm * kDotsPerMm;
  j->speed = settings::speedValue(s.speed);
  return j;
}

static void submitOrDrop(printer::Job* j, const char* okMsg) {
  if (printer::submit(j)) {
    if (okMsg) toast("%s", okMsg);
  } else {
    free(j->gray);
    delete j;
    toast("Queue full!");
  }
}

// Ein aufgenommenes Foto: Druckjob und (optional) Daten für die SD-Karte.
// Beim Auslöser wird es erst beim Loslassen abgeschickt – wer die Taste zum Ausschalten
// hält, bekommt keinen Druck.
struct Shot {
  printer::Job* job = nullptr;
  uint8_t* rgb = nullptr;  // Farbfoto für die SD-Karte
  int cw = 0, ch = 0;
  uint8_t* gray = nullptr;  // Kopie fürs Druckbild auf der SD-Karte
  int w = 0, h = 0;
  img::ProcParams proc;
  uint8_t turns = 0;  // Vierteldrehungen gegen den Uhrzeigersinn (Querformat)
};
static Shot g_pending;

static uint8_t sdTurns(Orient o) {
  return o == Orient::Quer ? 1 : 0;
}

static void dropShot(Shot& sh) {
  if (sh.job) {
    free(sh.job->gray);
    delete sh.job;
  }
  free(sh.rgb);
  free(sh.gray);
  sh = Shot();
}

static void commitShot(Shot& sh) {
  if (!sh.job) return;
  // Foto (farbig) und Druckbild im Hintergrund auf die SD-Karte schreiben
  if (sh.rgb && !storage::queuePhoto(sh.rgb, sh.cw, sh.ch, sh.gray, sh.w, sh.h, sh.proc, sh.turns)) {
    free(sh.rgb);
    free(sh.gray);
  }
  ++g_shotCount;
  char msg[32];
  snprintf(msg, sizeof msg, "Photo %d  ->  print", g_shotCount);
  submitOrDrop(sh.job, msg);
  sh = Shot();
}

static bool captureFrom(camera_fb_t* fb, Shot& sh) {
  const Settings& s = settings::get();
  int w, h;
  uint8_t* gray = cam::captureGray(fb, s, w, h);
  if (!gray) {
    toast("Out of memory");
    return false;
  }
  uint8_t lo = 0, hi = 255;
  if (settings::look(s).autoLevel) img::findLevels(gray, (size_t)w * h, lo, hi);
  sh.proc = settings::procParams(s, lo, hi);
  sh.w = w;
  sh.h = h;
  sh.turns = sdTurns(s.orient);
  if (s.sdSave != SdSave::Off && storage::accepting()) {
    sh.rgb = cam::captureColor(fb, s, sh.cw, sh.ch);
    if (sh.rgb && s.sdSave == SdSave::Both) {
      sh.gray = (uint8_t*)heap_caps_malloc((size_t)w * h, MALLOC_CAP_SPIRAM);
      if (sh.gray) memcpy(sh.gray, gray, (size_t)w * h);
    }
  }
  sh.job = newJob(gray, w, h);
  sh.job->proc = sh.proc;
  return true;
}

// Testdruck. Oben ein schwarzer Balken: Er wärmt den Druckkopf vor – nach einer Pause druckt
// der kalte Kopf die ersten Millimeter deutlich blasser. Darunter Streifen mit Graustufen,
// Vollschwarz, Haarlinien und Schrift, immer mit Stucki und neutraler Tonkurve (unabhängig
// vom Look). Lässt sich die Dichte einstellen (V5X), kommen fünf Streifen mit Dichte 1 bis 5,
// sonst einer. Die Hitze wird pro Druckauftrag gesetzt, deshalb ist dann jeder Streifen ein
// eigener Auftrag (ohne Vorschub dazwischen). Die Warteschlange fasst nur JOB_QUEUE_LEN
// Aufträge; der Rest wartet hier und loop() schiebt ihn nach.
static constexpr int TEST_HEAD_H = 32, STRIP_H = 72, TEST_STRIPS = 5, MAX_STRIPS = TEST_STRIPS;
static printer::Job* g_testPending[MAX_STRIPS];
static int g_testPendingN = 0, g_testPendingNext = 0;

static void feedTestStrips() {
  while (g_testPendingNext < g_testPendingN && printer::queueFree() > 0) {
    if (!printer::submit(g_testPending[g_testPendingNext])) break;
    g_testPending[g_testPendingNext++] = nullptr;
  }
  if (g_testPendingNext >= g_testPendingN) g_testPendingN = g_testPendingNext = 0;
}

static void freeJobs(printer::Job** jobs, int n) {
  for (int i = 0; i < n; ++i) {
    if (!jobs[i]) continue;
    free(jobs[i]->gray);
    delete jobs[i];
    jobs[i] = nullptr;
  }
}

// Ein Streifen. d = 1..5: Dichte-Stufe; d = 0: Dichte regelt der Drucker
static void drawTestStrip(LGFX_Sprite& spr, int d, bool current) {
  static const char* const kName[5] = {"very light", "light", "normal", "strong", "deep black"};
  const int W = spr.width();
  char line[48];
  spr.setTextDatum(lgfx::textdatum_t::top_left);
  spr.setFont(&lgfx::fonts::efontJA_16_b);
  if (d) {
    snprintf(line, sizeof line, "Density %d", d);
    spr.drawString(line, 4, 1);
    spr.setFont(&lgfx::fonts::efontJA_16);
    spr.drawString(kName[d - 1], 88, 1);
  } else {
    const printer::Status st = printer::status();
    spr.drawString(st.name[0] ? st.name : "Printer", 4, 1);
    spr.setFont(&lgfx::fonts::efontJA_16);
    spr.drawString("density set by printer", 120, 1);
  }
  if (current) {  // eingestellte Dichte markieren
    spr.fillRoundRect(W - 104, 0, 104, 18, 9, TFT_BLACK);
    spr.setTextColor(TFT_WHITE);
    spr.setTextDatum(lgfx::textdatum_t::top_center);
    spr.drawString("selected", W - 52, 1);
    spr.setTextColor(TFT_BLACK);
    spr.setTextDatum(lgfx::textdatum_t::top_left);
  }
  for (int i = 0; i < 8; ++i) {
    const uint8_t g = (uint8_t)(255 - i * 255 / 7);
    spr.fillRect(i * 48, 20, 48, 24, spr.color888(g, g, g));
  }
  spr.drawRect(0, 20, W, 24, TFT_BLACK);
  spr.fillRect(0, 47, 96, 20, TFT_BLACK);
  for (int y = 47; y < 67; y += 3) spr.drawFastHLine(100, y, 92, TFT_BLACK);
  for (int x = 196; x < 288; x += 3) spr.drawFastVLine(x, 47, 20, TFT_BLACK);
  spr.setFont(&lgfx::fonts::efontJA_12);
  spr.drawString("Text 123", 296, 47);
  spr.drawString("abc ÄÖÜ ß", 296, 57);
  for (int x = 0; x < W; x += 6) spr.drawFastHLine(x, STRIP_H - 1, 3, TFT_BLACK);
}

// Kopfbalken (optional) + Streifen als gerasterter Auftrag; nullptr = kein Speicher
static printer::Job* testJob(int d, bool current, bool head, const img::ProcParams& proc) {
  const int W = cfg::PRINT_WIDTH, hh = head ? TEST_HEAD_H : 0, H = hh + STRIP_H;
  uint8_t* gray = (uint8_t*)heap_caps_malloc((size_t)W * H, MALLOC_CAP_SPIRAM);
  LGFX_Sprite spr(&lcd);
  spr.setPsram(true);
  spr.setColorDepth(lgfx::color_depth_t::grayscale_8bit);
  if (!gray || !spr.createSprite(W, STRIP_H)) {
    free(gray);
    return nullptr;
  }
  if (head) {  // schwarz mit weißer Schrift, direkt als 0/1 (1 = schwarz)
    spr.fillScreen(TFT_BLACK);
    spr.setTextColor(TFT_WHITE);
    spr.setTextDatum(lgfx::textdatum_t::middle_center);
    spr.setFont(&lgfx::fonts::efontJA_16_b);
    spr.drawString("ThermoCam test print", W / 2, TEST_HEAD_H / 2);
    const uint8_t* src = (const uint8_t*)spr.getBuffer();
    for (int i = 0; i < W * TEST_HEAD_H; ++i) gray[i] = src[i] < 128 ? 1 : 0;
  }
  spr.fillScreen(TFT_WHITE);
  spr.setTextColor(TFT_BLACK);
  drawTestStrip(spr, d, current);
  memcpy(gray + (size_t)W * hh, spr.getBuffer(), (size_t)W * STRIP_H);
  spr.deleteSprite();
  // schon hier rastern: Ein Testdruck soll das "letzte Bild" nicht ersetzen
  if (!img::process(gray + (size_t)W * hh, W, STRIP_H, proc)) {
    free(gray);
    return nullptr;
  }
  printer::Job* j = newJob(gray, W, H);
  j->proc = proc;
  j->preDithered = true;
  return j;
}

static void testPrint() {
  if (g_testPendingN) {
    toast("Test print still running");
    return;
  }
  const Settings& s = settings::get();
  img::ProcParams proc;
  proc.tone.gamma10 = 10;
  proc.tone.autoLevel = false;
  proc.sharpen = 0;
  proc.dither = img::Dither::Stucki;

  if (!printer::densityAdjustable()) {
    printer::Job* j = testJob(0, false, true, proc);
    if (!j) {
      toast("Out of memory");
      return;
    }
    submitOrDrop(j, "Test print sent");
    return;
  }
  printer::Job* jobs[TEST_STRIPS] = {};
  for (int d = 1; d <= TEST_STRIPS; ++d) {
    printer::Job* j = testJob(d, d == s.density, d == 1, proc);
    if (!j) {
      freeJobs(jobs, TEST_STRIPS);
      toast("Out of memory");
      return;
    }
    j->density = (uint8_t)d;
    j->feedRows = d == TEST_STRIPS ? s.feedMm * kDotsPerMm : 0;
    jobs[d - 1] = j;
  }
  if (!printer::submit(jobs[0])) {
    freeJobs(jobs, TEST_STRIPS);
    toast("Queue full!");
    return;
  }
  jobs[0] = nullptr;
  for (int i = 1; i < TEST_STRIPS; ++i) g_testPending[i - 1] = jobs[i];
  g_testPendingN = TEST_STRIPS - 1;
  g_testPendingNext = 0;
  feedTestStrips();
  toast("Test print sent");
}

static void feedPaper() {
  const int W = cfg::PRINT_WIDTH, H = 8;
  uint8_t* gray = (uint8_t*)heap_caps_calloc((size_t)W * H, 1, MALLOC_CAP_SPIRAM);
  if (!gray) return;
  printer::Job* j = newJob(gray, W, H);
  j->preDithered = true;
  j->feedRows = 120;
  submitOrDrop(j, "Feeding paper");
}

// --------------------------------------------------------- Zeichenhilfen ----
// Layout: Die Ecken des Displays sind abgerundet (Radius ca. 36 px). Alles Bedienbare
// bleibt mindestens so weit vom Rand weg, dass es vollständig sichtbar ist.
static constexpr int TITLE_H = 46;

static void pill(int x, int y, int w, int h, uint16_t c) { canvas.fillRoundRect(x, y, w, h, h / 2, c); }

static void roundButton(int cx, int cy, int r) {
  canvas.fillCircle(cx, cy, r, C_BAR);
  canvas.drawCircle(cx, cy, r, C_BAR2);
}

// dicke Pfeilspitze, dir = -1 links (‹), +1 rechts (›)
static void chevron(int cx, int cy, int dir, int size, uint16_t c) {
  for (int t = -2; t <= 1; ++t) {
    canvas.drawLine(cx - size / 2 * dir + t, cy - size, cx + size / 2 * dir + t, cy, c);
    canvas.drawLine(cx + size / 2 * dir + t, cy, cx - size / 2 * dir + t, cy + size, c);
  }
}

static void menuIcon(int cx, int cy, uint16_t c) {
  for (int i = -1; i <= 1; ++i) canvas.fillRoundRect(cx - 10, cy - 2 + i * 7, 20, 4, 2, c);
}

static void plusMinus(int cx, int cy, bool plus, uint16_t c) {
  canvas.fillRoundRect(cx - 14, cy - 3, 28, 6, 3, c);
  if (plus) canvas.fillRoundRect(cx - 3, cy - 14, 6, 28, 3, c);
}

static bool hitCircle(int x, int y, int cx, int cy, int r) {
  return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
}

// Kopfzeile: "‹ Zurück" als großer Knopf links, Titel rechts
static void drawTitle(const char* title) {
  canvas.fillRect(0, 0, VW(), TITLE_H, C_BG);
  canvas.drawFastHLine(18, TITLE_H - 1, VW() - 36, C_BAR2);
  pill(30, 9, 86, 30, C_BAR);
  chevron(45, 24, -1, 5, C_ACCENT);  // Die Schrift hat kein "‹" -> selbst zeichnen
  canvas.setFont(F_MED);
  canvas.setTextColor(C_ACCENT);
  canvas.setTextDatum(lgfx::textdatum_t::middle_left);
  canvas.drawString("Back", 55, 24);
  canvas.setTextColor(C_TEXT);
  canvas.setTextDatum(lgfx::textdatum_t::middle_right);
  // langer Titel (hochkant "Image & Print"): näher an den Rand statt in den Zurück-Knopf
  const int right = canvas.textWidth(title) > VW() - 30 - 126 ? VW() - 16 : VW() - 30;
  canvas.drawString(title, right, 24);
}
static bool titleBackHit(int x, int y) { return y < TITLE_H && x < 130; }

// --------------------------------------------------------------- Menü ----
// Value = Zahl mit − / +, Choice = Auswahl aus einer Liste (Text)
enum class Kind : uint8_t { Header, Value, Choice, Toggle, Action };
struct MenuItem {
  Kind kind;
  const char* label;
  std::function<String()> value;     // Value/Choice/Toggle: Anzeige
  std::function<void(int)> change;   // Value: ±1; Choice: Eintrag wählen; Toggle/Action: ausführen
  bool look = false;                 // gehört zum aktuellen Look
  std::function<bool()> enabled;     // gesperrt, wenn false (nullptr = immer frei)
  const char* lockedMsg = nullptr;   // Hinweis beim Antippen eines gesperrten Eintrags
  int nOpts = 0;                     // Choice: Anzahl Einträge
  std::function<String(int)> opt;    // Choice: Text eines Eintrags
  std::function<int()> sel;          // Choice: gewählter Eintrag
};
static bool locked(const MenuItem& it) { return it.enabled && !it.enabled(); }

// Erklärung unter dem Wert im Einstellbildschirm (bis zu zwei kurze Zeilen, mit \n getrennt)
static const char* hintFor(const char* label) {
  const Settings& s = settings::get();
  if (!strcmp(label, "Print density")) {
    static const char* const k[5] = {"very light", "light", "normal", "strong", "deep black"};
    static char buf[48];
    snprintf(buf, sizeof buf, "%s\nprint head heat (1-5)", k[std::max(1, std::min(5, (int)s.density)) - 1]);
    return buf;
  }
  if (!strcmp(label, "Print speed"))
    return s.speed == Speed::Slow ? "more pulling force\nfor thick/sticker paper"
           : s.speed == Speed::Fast ? "finishes faster\nthin paper only"
                                    : "for normal thermal paper";
  if (!strcmp(label, "Auto power-off")) return "turns off when unused\nsaves the battery";
  if (!strcmp(label, "Tear-off margin")) return "blank paper after the image\nfor tearing off";
  if (!strcmp(label, "Exposure")) return "shoot brighter / darker\napplies to all looks";
  if (!strcmp(label, "Format"))
    return s.format == Format::Wide ? "two full frames wide\nmakes a long strip"
           : s.format == Format::Square ? "square crop" : "exactly as in the viewfinder";
  return nullptr;
}

static std::vector<MenuItem> g_items;

template <typename T>
static void cycle(T& v, int dir, int count) {
  int i = ((int)v + dir + count) % count;
  v = (T)i;
}
static void clampAdd(int8_t& v, int d, int lo, int hi) { v = (int8_t)std::max(lo, std::min(hi, v + d)); }
static void clampAddU(uint8_t& v, int d, int lo, int hi) { v = (uint8_t)std::max(lo, std::min(hi, (int)v + d)); }
static String signedStr(int v) { return (v > 0 ? "+" : "") + String(v); }
static String onOff(bool b) { return b ? "On" : "Off"; }

static Settings& S() { return settings::get(); }
static Look& LK() { return settings::look(settings::get()); }

static void switchLook(int dir) {
  Settings& s = settings::get();
  s.preset = (uint8_t)((s.preset + dir + kLooks) % kLooks);
  settings::markDirty();
  g_lookToastAt = millis();
  g_dirty = true;
}

static void openRemote() {
  web::start();
  g_remoteViews0 = web::pageViews();
  g_screen = Screen::Remote;
  g_dirty = true;
}

static void openMenu() {
  g_screen = Screen::Menu;
  g_dirty = true;
  applyLightSetting();
}

// Ausschalten (Menü, Handy, AI-Taste lange halten). Kehrt nicht zurück.
static void shutdown() {
  dropShot(g_pending);
  settings::save();
  // Leichter Schlaf (damit auch der externe Auslöser weckt): vorher WLAN und Bluetooth aus
  board::setBacklight(0);
  web::stop();
  for (int i = 0; i < 100 && web::active(); ++i) delay(20);
  // Hängt der Funk (z. B. mitten im Druck), lieber Tiefschlaf: Wecken dann nur mit der AI-Taste
  const bool radioOff = printer::shutdown(8000) && !web::active();
  board::powerOff(radioOff);
}

static MenuItem header(const char* t) { return {Kind::Header, t, nullptr, nullptr}; }
static MenuItem choice(const char* t, int n, std::function<String(int)> opt, std::function<int()> sel,
                       std::function<void(int)> pick) {
  MenuItem m{Kind::Choice, t, nullptr, pick};
  m.nOpts = n;
  m.opt = opt;
  m.sel = sel;
  m.value = [opt, sel] { return opt(sel()); };
  return m;
}

// Auslöseton wählen und gleich vorspielen
static void pickSound(int i) {
  S().shutterSound = (uint8_t)i;
  sound::select(i);
  if (i && !sound::busy()) {
    board::setSpeaker(true);  // wird in loop() wieder stumm geschaltet
    g_speakerOn = true;
    sound::shutter();
  }
}
static MenuItem action(const char* t, std::function<void(int)> f) { return {Kind::Action, t, nullptr, f}; }

static void buildCats();
static void buildMenu() {
  g_items = {
      header("Look"),
      choice("Look", kLooks, [](int i) { return String(S().looks[i].name); },
             [] { return (int)(S().preset % kLooks); },
             [](int i) { S().preset = (uint8_t)i; }),
      {Kind::Value, "Brightness", [] { return signedStr(LK().brightness); },
       [](int d) { clampAdd(LK().brightness, d, -5, 5); }, true},
      {Kind::Value, "Contrast", [] { return signedStr(LK().contrast); },
       [](int d) { clampAdd(LK().contrast, d, -5, 5); }, true},
      {Kind::Value, "Gamma", [] { return String(LK().gamma10 / 10.0f, 1); },
       [](int d) { clampAddU(LK().gamma10, d, 5, 25); }, true},
      {Kind::Value, "Sharpness", [] { return String(LK().sharpen); },
       [](int d) { clampAddU(LK().sharpen, d, 0, 3); }, true},
      {Kind::Toggle, "Auto contrast", [] { return onOff(LK().autoLevel); },
       [](int) { LK().autoLevel = !LK().autoLevel; }, true},
      action("Reset look", [](int) {
        // zweimal tippen, damit nichts aus Versehen verloren geht
        static uint32_t armedAt = 0;
        if (!armedAt || millis() - armedAt > 3000) {
          armedAt = millis();
          toast("Tap again to reset");
          return;
        }
        armedAt = 0;
        settings::resetLook(S(), S().preset % kLooks);
        settings::markDirty();
        toast("%s reset", LK().name);
      }),

      header("Image & Print"),
      {Kind::Value, "Exposure", [] { return settings::exposureText(S().exposure); },
       [](int d) { clampAdd(S().exposure, d, EV_MIN, EV_MAX); }},
      choice("Format", (int)Format::COUNT,
             [](int i) { return String(settings::formatName((Format)i, S().orient)); },
             [] { return (int)S().format; }, [](int i) { S().format = (Format)i; }),
      {Kind::Value, "Print density",
       [] { return printer::densityAdjustable() ? String(S().density) : String("auto"); },
       [](int d) { clampAddU(S().density, d, 1, 5); }, false, [] { return printer::densityAdjustable(); },
       "Set by the printer itself"},
      choice("Print speed", (int)Speed::COUNT, [](int i) { return String(settings::speedName((Speed)i)); },
             [] { return (int)S().speed; }, [](int i) { S().speed = (Speed)i; }),
      {Kind::Value, "Tear-off margin", [] { return String(S().feedMm) + " mm"; },
       [](int d) { clampAddU(S().feedMm, d, 0, kFeedMmMax); }},
      {Kind::Toggle, "Zoom 2x", [] { return onOff(S().zoom); }, [](int) { S().zoom = !S().zoom; }},
      {Kind::Toggle, "Mirror", [] { return onOff(S().mirror); }, [](int) { S().mirror = !S().mirror; }},
      {Kind::Toggle, "Upside down", [] { return onOff(S().flip); }, [](int) { S().flip = !S().flip; }},

      header("Camera"),
      choice("Orientation", (int)Orient::COUNT, [](int i) { return String(settings::orientName((Orient)i)); },
             [] { return (int)S().orient; }, [](int i) { S().orient = (Orient)i; }),
      choice("Shutter sound", sound::kCount, [](int i) { return String(sound::name(i)); },
             [] { return std::min<int>(S().shutterSound, sound::kCount - 1); }, pickSound),
      choice("Light", (int)Light::COUNT, [](int i) { return String(settings::lightName((Light)i)); },
             [] { return (int)S().light; }, [](int i) { S().light = (Light)i; }),
      {Kind::Value, "Display brightness", [] { return String(S().lcdLevel); },
       [](int d) {
         clampAddU(S().lcdLevel, d, 1, 10);
         board::setBacklight(S().lcdLevel);
       }},
      // Kamera startet in serviceWeb() neu
      choice("Camera clock", kCamMhzCount, [](int i) { return String(kCamMhz[i]) + " MHz"; },
             [] { return settings::camMhzIndex(S().camMhz); }, [](int i) { S().camMhz = kCamMhz[i]; }),
      choice("Auto power-off", kAutoOffCount, [](int i) { return String(settings::autoOffName(i)); },
             [] { return settings::autoOffIndex(S().autoOffMin); },
             [](int i) { S().autoOffMin = kAutoOffMin[i]; }),
      action("Power off", [](int) { shutdown(); }),

      header("SD card"),
      choice("Save", (int)SdSave::COUNT, [](int i) { return String(settings::sdSaveName((SdSave)i)); },
             [] { return (int)S().sdSave; }, [](int i) { S().sdSave = (SdSave)i; }),
      action("Check card", [](int) {
        storage::recheck();
        toast("Looking for SD card");
      }),

      header("Printer"),
      action("Test print", [](int) { testPrint(); }),
      action("Feed paper", [](int) { feedPaper(); }),
      action("Print last image", [](int) { printer::reprintLast(); toast("Last image"); }),
      action("Find printer", [](int) {
        printer::startScan();
        g_printersBack = Screen::List;
        g_screen = Screen::Printers;
      }),
      choice("Protocol", (int)ProtoChoice::COUNT,
             [](int i) { return String(settings::protoName((ProtoChoice)i)); },
             [] { return (int)S().protocol; }, [](int i) { S().protocol = (ProtoChoice)i; }),
      action("Forget printer", [](int) { printer::forget(); }),
  };
  buildCats();
}

// Kategorien = Abschnitte zwischen den Überschriften in g_items
struct Cat {
  const char* title;
  int first, end;  // Einträge [first, end) ohne Überschrift
};
static std::vector<Cat> g_cats;

static void buildCats() {
  g_cats.clear();
  for (int i = 0; i < (int)g_items.size(); ++i) {
    if (g_items[i].kind == Kind::Header) g_cats.push_back({g_items[i].label, i + 1, i + 1});
    else if (!g_cats.empty()) g_cats.back().end = i + 1;
  }
}

static constexpr int ROW_H = 44;
static constexpr int MENU_BOTTOM_PAD = 44;  // letzte Zeile über die runden Ecken scrollen

static const Cat& curCat() { return g_cats[std::max(0, std::min((int)g_cats.size() - 1, g_cat))]; }
static int listContentH() { return (curCat().end - curCat().first) * ROW_H + MENU_BOTTOM_PAD; }
static int menuMaxScroll() { return std::max(0, listContentH() - (VH() - TITLE_H)); }

// ---- Startseite: eine Karte pro Kategorie, davor "Phone" ----
static const char* printerStateName();
static constexpr int CARD_GAP = 8, CARD_COLS = 2, CARD_ROWS = 3;
static int cardCount() { return 1 + (int)g_cats.size(); }
static void cardRect(int i, int& x, int& y, int& w, int& h) {
  const int m = 10, top = TITLE_H + 8;
  const int bottom = VH() - (VW() > VH() ? 10 : 24);  // hochkant unten runde Ecken
  w = (VW() - 2 * m - (CARD_COLS - 1) * CARD_GAP) / CARD_COLS;
  h = (bottom - top - (CARD_ROWS - 1) * CARD_GAP) / CARD_ROWS;
  x = m + (i % CARD_COLS) * (w + CARD_GAP);
  y = top + (i / CARD_COLS) * (h + CARD_GAP);
}

static String cardSub(int i) {
  if (i == 0) return web::active() ? "Wi-Fi on" : "QR code";
  const String t = g_cats[i - 1].title;
  const Settings& s = S();
  if (t == "Look") return LK().name;
  if (t == "Image & Print") {
    String r = settings::formatName(s.format, s.orient);
    if (s.exposure) {
      r += " · ";
      r += settings::exposureText(s.exposure);
      r += " EV";
    }
    if (printer::densityAdjustable()) {
      r += " · density ";
      r += String(s.density);
    }
    return r;
  }
  if (t == "Camera") return String(settings::orientName(s.orient)) + " · " + String(s.camMhz) + " MHz";
  if (t == "SD card") return storage::stateText();
  if (t == "Printer") {
    const printer::Status st = printer::status();
    return st.name[0] ? String(st.name) + " · " + printerStateName() : String(printerStateName());
  }
  return "";
}

// Text kürzen: hinten Teile " · …" weglassen, bis er passt
static String fitParts(String t, int maxW) {
  int cut;
  while (canvas.textWidth(t.c_str()) > maxW && (cut = t.lastIndexOf(" · ")) > 0) t = t.substring(0, cut);
  return t;
}

static void drawMenu() {
  canvas.fillScreen(C_BG);
  for (int i = 0; i < cardCount(); ++i) {
    int x, y, w, h;
    cardRect(i, x, y, w, h);
    canvas.fillRoundRect(x, y, w, h, 12, C_BAR);
    const int cx = x + w / 2;
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setFont(F_MED);
    canvas.setTextColor(i == 0 ? C_ACCENT : C_TEXT);
    canvas.drawString(i == 0 ? "Phone" : g_cats[i - 1].title, cx, y + h / 2 - 9);
    canvas.setFont(F_SMALL);
    canvas.setTextColor(i == 0 && web::active() ? C_ACCENT : C_DIM);
    canvas.setClipRect(x + 4, y, w - 8, h);
    canvas.drawString(fitParts(cardSub(i), w - 12).c_str(), cx, y + h / 2 + 11);
    canvas.clearClipRect();
  }
  drawTitle("Menu");
}

static void menuTap(int x, int y) {
  if (titleBackHit(x, y)) {
    goCamera();
    return;
  }
  for (int i = 0; i < cardCount(); ++i) {
    int cx, cy, w, h;
    cardRect(i, cx, cy, w, h);
    if (x < cx - CARD_GAP / 2 || x >= cx + w + CARD_GAP / 2 || y < cy - CARD_GAP / 2 ||
        y >= cy + h + CARD_GAP / 2)
      continue;
    if (i == 0) {
      openRemote();
    } else {
      g_cat = i - 1;
      g_menuScroll = 0;
      g_screen = Screen::List;
    }
    g_dirty = true;
    return;
  }
}

// ---- Liste einer Kategorie ----
static void drawList() {
  canvas.fillScreen(C_BG);
  const Cat& c = curCat();
  int y = TITLE_H + 4 - g_menuScroll;
  for (int i = c.first; i < c.end; ++i, y += ROW_H) {
    const MenuItem& it = g_items[i];
    if (y + ROW_H <= TITLE_H || y >= VH()) continue;
    canvas.fillRoundRect(14, y + 3, VW() - 28, ROW_H - 6, 10, C_BAR);
    canvas.setFont(F_MED);
    canvas.setTextDatum(lgfx::textdatum_t::middle_left);
    const bool off = locked(it);
    canvas.setTextColor(off ? C_DIM : it.kind == Kind::Action ? C_ACCENT : C_TEXT);
    canvas.drawString(it.label, 26, y + ROW_H / 2);
    if (it.value) {
      canvas.setTextDatum(lgfx::textdatum_t::middle_right);
      canvas.setTextColor(off || (it.kind == Kind::Toggle && it.value() == "Off") ? C_DIM : C_ACCENT);
      canvas.drawString(it.value().c_str(), VW() - 26, y + ROW_H / 2);
    } else {
      chevron(VW() - 32, y + ROW_H / 2, +1, 5, C_DIM);
    }
  }
  drawTitle(c.title);
}

static void listTap(int x, int y) {
  if (titleBackHit(x, y)) {
    openMenu();
    return;
  }
  if (y < TITLE_H) return;
  const Cat& c = curCat();
  const int i = c.first + (y - (TITLE_H + 4 - g_menuScroll)) / ROW_H;
  if (y < TITLE_H + 4 - g_menuScroll || i >= c.end) return;
  MenuItem& it = g_items[i];
  if (locked(it)) {
    if (it.lockedMsg) toast("%s", it.lockedMsg);
    g_dirty = true;
    return;
  }
  switch (it.kind) {
    case Kind::Header: break;
    case Kind::Action: it.change(0); break;
    case Kind::Toggle:
      it.change(0);
      settings::markDirty();
      break;
    case Kind::Value:
    case Kind::Choice:
      g_editIdx = i;
      g_screen = Screen::Edit;
      break;
  }
  g_dirty = true;
}

// ------------------------------------------------- Wert ändern (− / +) ----
// quer flachere Knöpfe, damit über ihnen zwei Zeilen Erklärung Platz haben
static int editBtnH() { return VW() > VH() ? 46 : 64; }
static int editBtnY() { return VH() - 70 - editBtnH(); }  // hochkant 150, quer 124
static int editDoneY() { return VH() - 50; }

// ---- Auswahl aus einer Liste (Text-Werte): Eintrag antippen wählt ihn ----
static constexpr int CH_TOP = TITLE_H + 6;
static int choiceRowH(int n) { return std::max(30, std::min(44, (VH() - 6 - CH_TOP) / std::max(1, n))); }

static void drawChoice(const MenuItem& it) {
  const int n = it.nOpts, rh = choiceRowH(n), cur = it.sel();
  for (int i = 0; i < n; ++i) {
    const int y = CH_TOP + i * rh;
    const bool on = i == cur;
    canvas.fillRoundRect(14, y + 2, VW() - 28, rh - 4, 10, on ? C_BAR2 : C_BAR);
    canvas.setFont(F_MED);
    canvas.setTextDatum(lgfx::textdatum_t::middle_left);
    canvas.setTextColor(on ? C_ACCENT : C_TEXT);
    canvas.drawString(it.opt(i).c_str(), 28, y + rh / 2);
    if (on) {  // Haken
      const int hx = VW() - 40, hy = y + rh / 2;
      for (int d = 0; d < 3; ++d) {
        canvas.drawLine(hx - 6, hy + d - 1, hx - 2, hy + 3 + d, C_ACCENT);
        canvas.drawLine(hx - 2, hy + 3 + d, hx + 6, hy - 5 + d, C_ACCENT);
      }
    }
  }
  // Erklärung darunter, wenn Platz ist (hochkant)
  if (const char* h = hintFor(it.label)) {
    const int y0 = CH_TOP + n * rh + 10;
    if (y0 + 34 <= VH() - 8) {
      canvas.setFont(F_SMALL);
      canvas.setTextColor(C_DIM);
      canvas.setTextDatum(lgfx::textdatum_t::top_center);
      const char* nl = strchr(h, '\n');
      if (!nl) {
        canvas.drawString(h, VW() / 2, y0);
      } else {
        canvas.drawString(String(h).substring(0, nl - h).c_str(), VW() / 2, y0);
        canvas.drawString(nl + 1, VW() / 2, y0 + 16);
      }
    }
  }
  drawTitle(it.label);
}

static void choiceTap(MenuItem& it, int y) {
  if (y < CH_TOP) return;
  const int i = (y - CH_TOP) / choiceRowH(it.nOpts);
  if (i < 0 || i >= it.nOpts) return;
  it.change(i);
  settings::markDirty();
  g_dirty = true;
}

// Look-Werte (Brightness, Contrast, Gamma, Sharpness): Hinter dem Regler läuft das
// Sucherbild weiter, die Wirkung ist sofort zu sehen. Unten ein schmales Feld mit − Wert +.
static bool liveEdit() {
  if (g_screen != Screen::Edit || !g_cameraOk || g_editIdx < 0 || g_editIdx >= (int)g_items.size())
    return false;
  const MenuItem& it = g_items[g_editIdx];
  return it.look && it.kind == Kind::Value;
}
static constexpr int LIVE_H = 64, LIVE_BTN_W = 64;
static int liveY() { return VH() - LIVE_H - 12; }

static void drawLiveEditOverlay() {
  const MenuItem& it = g_items[g_editIdx];
  drawTitle(it.label);
  const int x = 14, w = VW() - 28, y = liveY(), cx = VW() / 2;
  canvas.fillRoundRect(x, y, w, LIVE_H, 18, C_BAR);
  canvas.fillRoundRect(x + 6, y + 6, LIVE_BTN_W, LIVE_H - 12, 14, C_BAR2);
  canvas.fillRoundRect(x + w - 6 - LIVE_BTN_W, y + 6, LIVE_BTN_W, LIVE_H - 12, 14, C_BAR2);
  plusMinus(x + 6 + LIVE_BTN_W / 2, y + LIVE_H / 2, false, C_TEXT);
  plusMinus(x + w - 6 - LIVE_BTN_W / 2, y + LIVE_H / 2, true, C_TEXT);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.setFont(F_BIG);
  canvas.setTextColor(C_ACCENT);
  canvas.drawString(it.value().c_str(), cx, y + 25);
  canvas.setFont(F_SMALL);
  canvas.setTextColor(C_DIM);
  canvas.drawString(LK().name, cx, y + LIVE_H - 12);
}

static void drawEdit() {
  canvas.fillScreen(C_BG);
  if (g_editIdx < 0 || g_editIdx >= (int)g_items.size()) return;
  const MenuItem& it = g_items[g_editIdx];
  if (it.kind == Kind::Choice) {
    drawChoice(it);
    return;
  }
  const int cx = VW() / 2, by = editBtnY(), dy = editDoneY();
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  // Wert groß
  const bool sub = it.look || hintFor(it.label);
  const int vy = TITLE_H + (by - TITLE_H) / 2 - (sub ? (it.look ? 8 : 18) : 0);
  const int lh = by - vy > 70 ? 18 : 16;  // Zeilenabstand der Erklärung
  canvas.setFont(F_BIG);
  canvas.setTextColor(C_ACCENT);
  canvas.drawString(it.value().c_str(), cx, vy);
  if (it.look) {
    canvas.setFont(F_SMALL);
    canvas.setTextColor(C_DIM);
    char line[40];
    snprintf(line, sizeof line, "in look \"%s\"", LK().name);
    canvas.drawString(line, cx, vy + 26);
  } else if (const char* h = hintFor(it.label)) {
    canvas.setFont(F_SMALL);
    canvas.setTextColor(C_DIM);
    const char* nl = strchr(h, '\n');
    if (!nl) {
      canvas.drawString(h, cx, vy + 10 + lh);
    } else {
      canvas.drawString(String(h).substring(0, nl - h).c_str(), cx, vy + 10 + lh);
      canvas.drawString(nl + 1, cx, vy + 10 + 2 * lh);
    }
  }
  // − und +
  const int bh = editBtnH();
  canvas.fillRoundRect(cx - 96, by, 92, bh, 14, C_BAR);
  canvas.fillRoundRect(cx + 4, by, 92, bh, 14, C_BAR);
  plusMinus(cx - 50, by + bh / 2, false, C_TEXT);
  plusMinus(cx + 50, by + bh / 2, true, C_TEXT);
  // Fertig
  pill(cx - 60, dy, 120, 34, C_ACCENT);
  canvas.setFont(F_MED);
  canvas.setTextColor(C_BG);
  canvas.drawString("Done", cx, dy + 17);
  drawTitle(it.label);
}

static void editTap(int x, int y) {
  const int cx = VW() / 2, by = editBtnY();
  if (liveEdit()) {
    if (titleBackHit(x, y)) {
      g_screen = Screen::List;
      settings::markDirty();
      g_dirty = true;
    } else if (y >= liveY() - 10 && (x < cx - 30 || x > cx + 30)) {
      g_items[g_editIdx].change(x < cx ? -1 : +1);
      settings::markDirty();
    }
    return;
  }
  const bool isChoice = g_editIdx >= 0 && g_editIdx < (int)g_items.size() &&
                        g_items[g_editIdx].kind == Kind::Choice;
  if (isChoice && !titleBackHit(x, y)) {
    choiceTap(g_items[g_editIdx], y);
    return;
  }
  if (titleBackHit(x, y) || (y >= editDoneY() - 6 && x > cx - 80 && x < cx + 80)) {
    g_screen = Screen::List;
    settings::markDirty();
    g_dirty = true;
    return;
  }
  if (g_editIdx < 0 || g_editIdx >= (int)g_items.size()) return;
  if (y >= by - 10 && y < by + editBtnH() + 10 && x > cx - 106 && x < cx + 106) {
    g_items[g_editIdx].change(x < cx ? -1 : +1);
    settings::markDirty();
    g_dirty = true;
  }
}

// ------------------------------------------------------- Druckerauswahl ----
static printer::Found g_found[16];
static int g_foundN = 0;
static constexpr int PR_TOP = TITLE_H + 26, PR_ROW = 40;
static int prBtnY() { return VH() - 46; }
static int prRows() { return (prBtnY() - 4 - PR_TOP) / PR_ROW; }  // hochkant 4, quer 3

static void drawPrinters() {
  canvas.fillScreen(C_BG);
  const bool running = printer::scanRunning();
  g_foundN = printer::scanResults(g_found, 16);
  canvas.setFont(F_SMALL);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.setTextColor(C_DIM);
  canvas.drawString(running ? "Searching ... (5 s)" : "Tap to connect", VW() / 2,
                    TITLE_H + 13);
  const int rows = prRows(), btnY = prBtnY();
  for (int i = 0; i < g_foundN && i < rows; ++i) {
    const int y = PR_TOP + i * PR_ROW;
    const printer::Found& f = g_found[i];
    canvas.fillRoundRect(14, y, VW() - 28, PR_ROW - 6, 10, C_BAR);
    canvas.setFont(F_MED);
    canvas.setTextDatum(lgfx::textdatum_t::middle_left);
    canvas.setTextColor(f.likely ? C_TEXT : C_DIM);
    canvas.drawString(f.name[0] ? f.name : f.addr, 26, y + (PR_ROW - 6) / 2);
    canvas.setFont(F_SMALL);
    canvas.setTextDatum(lgfx::textdatum_t::middle_right);
    canvas.setTextColor(f.likely ? C_OK : C_DIM);
    char sub[16];
    snprintf(sub, sizeof sub, "%s%d", f.likely ? "✓ " : "", f.rssi);
    canvas.drawString(sub, VW() - 26, y + (PR_ROW - 6) / 2);
  }
  if (!running && g_foundN == 0) {
    canvas.setFont(F_MED);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setTextColor(C_TEXT);
    canvas.drawString("Nothing found.", VW() / 2, (TITLE_H + btnY) / 2 - 12);
    canvas.setFont(F_SMALL);
    canvas.setTextColor(C_DIM);
    canvas.drawString("Printer on? Fun Print app closed?", VW() / 2, (TITLE_H + btnY) / 2 + 12);
  }
  pill(VW() / 2 - 70, btnY, 140, 34, running ? C_BAR : C_ACCENT);
  canvas.setFont(F_MED);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.setTextColor(running ? C_DIM : C_BG);
  canvas.drawString("Search again", VW() / 2, btnY + 17);
  drawTitle("Printer");
}

static void printersTap(int x, int y) {
  if (titleBackHit(x, y)) {
    if (g_printersBack == Screen::Camera) goCamera();
    else g_screen = g_printersBack;
    g_dirty = true;
    return;
  }
  if (y >= prBtnY() - 6) {
    if (!printer::scanRunning()) printer::startScan();
    return;
  }
  const int idx = (y - PR_TOP) / PR_ROW;
  if (y >= PR_TOP && idx < g_foundN && idx < prRows()) {
    printer::choose(g_found[idx]);
    toast("Connecting to %s", g_found[idx].name);
    goCamera();
  }
}

// ------------------------------------------------------ Handy-Verbindung ----
// Hochkant: QR-Code oben, Text darunter, Knöpfe unten nebeneinander.
// Quer: QR-Code links, Text und Knöpfe (untereinander) rechts daneben.
static constexpr int RM_BTN_H = 34;
struct RemoteLayout {
  int qx, qy, q;     // QR-Code
  int tx, ty;        // Textmitte (oben)
  bool narrow;       // Text in schmaler Spalte (quer)
  int b1x, b1y, b2x, b2y, bw;  // Knöpfe "Camera" und "Wi-Fi off"
};
static RemoteLayout remoteLayout() {
  RemoteLayout l;
  if (VW() > VH()) {
    l.q = 150;
    l.qx = 16;
    l.qy = TITLE_H + 6;
    l.narrow = true;
    l.tx = (l.qx + l.q + VW() - 12) / 2;
    l.ty = TITLE_H + 6;
    l.bw = 92;
    l.b1x = l.b2x = l.tx - l.bw / 2;
    l.b2y = VH() - 48;
    l.b1y = l.b2y - RM_BTN_H - 8;
  } else {
    l.q = 150;
    l.qx = (VW() - l.q) / 2;
    l.qy = TITLE_H + 2;
    l.narrow = false;
    l.tx = VW() / 2;
    l.ty = TITLE_H + l.q + 6;
    l.bw = 82;
    l.b1y = l.b2y = VH() - 46;
    l.b1x = VW() / 2 - 2 - l.bw;
    l.b2x = VW() / 2 + 2;
  }
  return l;
}

static void drawRemote() {
  canvas.fillScreen(C_BG);
  canvas.setTextDatum(lgfx::textdatum_t::top_center);
  const RemoteLayout l = remoteLayout();
  if (!web::active()) {
    canvas.setFont(F_MED);
    canvas.setTextColor(web::failed() ? C_ERR : C_DIM);
    canvas.drawString(web::failed() ? "Wi-Fi error" : "Wi-Fi starting ...", VW() / 2, VH() / 2 - 40);
  } else {
    // Schritt 1: WLAN-QR (Handy-Kamera verbindet direkt). Schritt 2: Adresse der Seite.
    const bool joined = web::clients() > 0;
    char qr[96];
    if (joined) snprintf(qr, sizeof qr, "%s", web::url());
    else snprintf(qr, sizeof qr, "WIFI:T:WPA;S:%s;P:%s;;", web::ssid(), web::password());
    canvas.qrcode(qr, l.qx, l.qy, l.q, 1, true);
    canvas.setFont(F_SMALL);
    int y = l.ty;
    auto line = [&](const char* t, uint16_t c) {
      canvas.setTextColor(c);
      canvas.drawString(t, l.tx, y);
      y += 15;
    };
    if (l.narrow) {  // schmale Spalte rechts vom Code
      canvas.setFont(F_MED);
      canvas.setTextColor(C_TEXT);
      canvas.drawString(joined ? "2. Page" : "1. Wi-Fi", l.tx, y);
      y += 22;
      canvas.setFont(F_SMALL);
      line("scan with", C_TEXT);
      line("phone camera", C_TEXT);
      y += 4;
      if (joined) {
        line("192.168.4.1", C_DIM);
      } else {
        line(web::ssid(), C_DIM);
        line(web::password(), C_DIM);
      }
    } else if (!joined) {
      line("1. Wi-Fi: scan with phone camera", C_TEXT);
      char t[64];
      snprintf(t, sizeof t, "%s · %s", web::ssid(), web::password());
      line(t, C_DIM);
    } else {
      line("2. Now scan this code", C_TEXT);
      line("http://192.168.4.1", C_DIM);
    }
  }
  // Zur Kamera | WLAN aus
  pill(l.b1x, l.b1y, l.bw, RM_BTN_H, C_BAR);
  pill(l.b2x, l.b2y, l.bw, RM_BTN_H, C_BAR);
  canvas.setFont(F_MED);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.setTextColor(C_TEXT);
  canvas.drawString("Camera", l.b1x + l.bw / 2, l.b1y + RM_BTN_H / 2);
  canvas.drawString("Wi-Fi off", l.b2x + l.bw / 2, l.b2y + RM_BTN_H / 2);
  drawTitle("Phone");
}

static void remoteTap(int x, int y) {
  if (titleBackHit(x, y)) {
    openMenu();
    return;
  }
  const RemoteLayout l = remoteLayout();
  auto hit = [&](int bx, int by) {
    return x >= bx - 6 && x < bx + l.bw + 6 && y >= by - 8 && y < by + RM_BTN_H + 8;
  };
  if (hit(l.b1x, l.b1y)) {
    goCamera();  // WLAN bleibt an
  } else if (hit(l.b2x, l.b2y)) {
    web::stop();
    toast("Wi-Fi off");
    openMenu();
  }
}

// Befehle und Bilder vom Handy (Web-Task) ausführen
static void serviceWeb() {
  for (web::Cmd c; (c = web::takeCommand()) != web::Cmd::None;) {
    switch (c) {
      case web::Cmd::Shoot:
        if (g_screen != Screen::Camera) {
          g_screen = Screen::Camera;
          applyLightSetting();
        }
        g_shootRequest = true;
        g_shotRemote = true;
        break;
      case web::Cmd::TestPrint: testPrint(); break;
      case web::Cmd::Feed: feedPaper(); break;
      case web::Cmd::PowerOff: shutdown(); break;
      default: break;
    }
  }
  uint8_t* gray;
  int w, h;
  if (web::takeUpload(gray, w, h)) {
    const Settings& s = settings::get();
    uint8_t lo = 0, hi = 255;
    if (settings::look(s).autoLevel) img::findLevels(gray, (size_t)w * h, lo, hi);
    printer::Job* j = newJob(gray, w, h);
    j->proc = settings::procParams(s, lo, hi);
    submitOrDrop(j, "Phone image -> print");
  }
  // Seite wurde auf dem Handy geöffnet -> zurück zur Live-Vorschau
  if (g_screen == Screen::Remote && web::pageViews() != g_remoteViews0) {
    g_screen = Screen::Camera;
    applyLightSetting();
    toast("Phone connected");
  }
  // Meldungen der SD-Karte (voll, Schreibfehler) als Hinweis
  static uint32_t lastSdMsg = 0;
  uint32_t sdAt = 0;
  const char* sdMsg = storage::message(sdAt);
  if (sdAt != lastSdMsg) {
    lastSdMsg = sdAt;
    if (sdMsg[0]) toast("%s", sdMsg);
  }
  // Kameratakt geändert (Menü oder Handy): Kamera neu starten. Hier wird gerade kein
  // Kamerabild gehalten.
  static uint8_t lastMhz = settings::get().camMhz;
  if (settings::get().camMhz != lastMhz) {
    lastMhz = settings::get().camMhz;
    g_cameraOk = cam::restart(lastMhz);
    if (g_cameraOk) toast("Camera: %d MHz", lastMhz);
    else toast("Camera error");
  }
  // Vom Handy geänderte Einstellungen, die Hardware betreffen (I2C nur aus diesem Task)
  static uint8_t lastLcd = 0;
  static Light lastLight = Light::COUNT;
  const Settings& s = settings::get();
  if (s.lcdLevel != lastLcd) {
    lastLcd = s.lcdLevel;
    board::setBacklight(lastLcd);
  }
  if (s.light != lastLight) {
    lastLight = s.light;
    applyLightSetting();
  }
}

// ------------------------------------------------------- Kamera-Ansicht ----
// Bedienelemente (eingeblendet), quer (Standard):
//      [☰]    ● MX06    [−][+]     − / + = Belichtungskorrektur
//                         +1       (Wert nur, wenn nicht 0)
//
//      [‹]     ••• Preset 1      [›]
// Hochkant steht der Druckerstatus in der zweiten Zeile links.
static constexpr int CB_R = 22;  // Radius der runden Knöpfe
static constexpr int CB_L = 46, CB_TOP = 40;
static constexpr int CB_HIT = 32;  // großzügige Touch-Fläche
static int cbRX() { return VW() - 46; }
static int cbBot() { return VH() - 40; }
static bool landscape() { return VW() > VH(); }

// Belichtung: eine Kapsel [− ☀ +], damit − / + nicht nach Zoom aussehen
static constexpr int EV_R = 20, EV_HIT = 22, EV_W = 100;
static int evX0() { return VW() - 14 - EV_W; }
static int evMinusX() { return evX0() + 22; }
static int evSunX() { return evX0() + EV_W / 2; }
static int evPlusX() { return evX0() + EV_W - 22; }

// kleine Sonne (Belichtungssymbol)
static void sunIcon(int cx, int cy, uint16_t c) {
  canvas.fillCircle(cx, cy, 4, c);
  static const int8_t d[8][2] = {{0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}};
  for (int i = 0; i < 8; ++i) {
    const int k0 = i % 2 ? 5 : 7, k1 = i % 2 ? 7 : 10;  // diagonale Strahlen kürzer
    canvas.drawLine(cx + d[i][0] * k0, cy + d[i][1] * k0, cx + d[i][0] * k1, cy + d[i][1] * k1, c);
  }
}

// Platz für den Druckerstatus
struct StatusArea {
  int x0, x1, y;
  bool center;
};
static constexpr int HEAD_H = 22, HEAD_W = 112, HEAD_GAP = 6;
static StatusArea statusArea() {
  // quer: beide Pillen zusammen mittig auf Höhe von Menüknopf und Belichtung
  if (landscape()) return {CB_L + CB_R + 8, evX0() - 8, CB_TOP - (2 * HEAD_H + HEAD_GAP) / 2, true};
  return {24, 140, CB_TOP + CB_R + 8, false};
}
// Druckerstatus und Zoom-Hinweis darunter: zwei gleich große Pillen in fester Größe, damit
// sie bei langem Text (Verbinde, Warteschlange, Akku) nicht über die Knöpfe wachsen.
static int headPillW() { return std::min(HEAD_W, statusArea().x1 - statusArea().x0); }
static int headPillX() {
  const StatusArea a = statusArea();
  return a.center ? (a.x0 + a.x1 - headPillW()) / 2 : a.x0;
}
static StatusArea zoomArea() {
  StatusArea a = statusArea();
  a.y += HEAD_H + HEAD_GAP;
  return a;
}

static void changeExposure(int d) {
  clampAdd(S().exposure, d, EV_MIN, EV_MAX);
  settings::markDirty();
}

// Taste lange halten = ausschalten
static constexpr uint32_t HOLD_HINT_MS = 400;  // ab hier Hinweis; das Foto wird verworfen
static bool g_btnNoShot = false;  // Druck hat nur das Menü verlassen (kein Foto)

// Akku-Symbol, 16 x 9 Pixel: Füllstand (wenn bekannt), rot wenn schwach, grün mit Blitz
// beim Laden. Drucker: V5X meldet Prozent, V5G nur "Akku schwach".
static constexpr int BAT_W = 16;
static bool hasBattery(const printer::Status& st) { return st.battery >= 0 || st.batteryLow; }
static void batteryIcon(int x, int cy, int percent, bool low, bool charging) {
  const uint16_t col = charging ? C_OK : low ? C_ERR : C_TEXT;
  const int y = cy - 4;
  canvas.drawRect(x, y, BAT_W - 2, 9, col);
  canvas.fillRect(x + BAT_W - 2, y + 3, 2, 3, col);
  int fill = 0;
  if (percent >= 0) fill = std::max(percent > 0 ? 1 : 0, (BAT_W - 6) * std::min(100, percent) / 100);
  else if (low) fill = 2;
  if (fill > 0) canvas.fillRect(x + 2, y + 2, std::max(1, fill), 5, col);
  if (charging) {  // Blitz, dunkel umrandet, damit er auf jedem Füllstand lesbar bleibt
    const int bx = x + 6;
    for (int dx = -1; dx <= 1; ++dx) {
      canvas.fillTriangle(bx + 2 + dx, y - 1, bx - 2 + dx, y + 5, bx + 1 + dx, y + 4, C_BAR);
      canvas.fillTriangle(bx + 1 + dx, y + 3, bx + 4 + dx, y + 3, bx - 1 + dx, y + 10, C_BAR);
    }
    canvas.fillTriangle(bx + 2, y, bx - 1, y + 5, bx + 1, y + 4, C_ACCENT);
    canvas.fillTriangle(bx + 1, y + 4, bx + 3, y + 4, bx, y + 9, C_ACCENT);
  }
}
static void batteryIcon(int x, int cy, const printer::Status& st) {
  batteryIcon(x, cy, st.battery, st.batteryLow, false);
}
// Kamera-Akku: kleines Kamera-Symbol davor, damit er nicht mit dem Drucker-Akku verwechselt wird
static constexpr int CAM_BAT_W = 13 + BAT_W;
static void batteryIcon(int x, int cy, const board::Battery& b) {
  const uint16_t col = C_DIM;
  canvas.fillRect(x + 3, cy - 4, 4, 2, col);         // Sucher-Buckel
  canvas.fillRoundRect(x, cy - 3, 10, 7, 1, col);    // Gehäuse
  canvas.fillCircle(x + 5, cy, 2, C_BAR);            // Objektiv
  batteryIcon(x + 13, cy, b.percent, b.percent >= 0 && b.percent < 15, b.charging);
}

static void zoomHint();

static void drawControls() {
  const printer::Status st = printer::status();
  const Settings& s = settings::get();

  // oben: Menü, Status, Belichtung − / +
  roundButton(CB_L, CB_TOP, CB_R);
  menuIcon(CB_L, CB_TOP, web::active() ? C_ACCENT : C_TEXT);
  const int ev = s.exposure, mx = evMinusX(), px = evPlusX();
  canvas.fillRoundRect(evX0(), CB_TOP - EV_R, EV_W, 2 * EV_R, EV_R, C_BAR);
  canvas.drawRoundRect(evX0(), CB_TOP - EV_R, EV_W, 2 * EV_R, EV_R, C_BAR2);
  sunIcon(evSunX(), CB_TOP, ev ? C_ACCENT : C_TEXT);
  const uint16_t cm = ev > EV_MIN ? C_TEXT : C_DIM, cp = ev < EV_MAX ? C_TEXT : C_DIM;
  canvas.fillRoundRect(mx - 8, CB_TOP - 2, 16, 4, 2, cm);
  canvas.fillRoundRect(px - 8, CB_TOP - 2, 16, 4, 2, cp);
  canvas.fillRoundRect(px - 2, CB_TOP - 8, 4, 16, 2, cp);
  if (ev) {  // aktuelle Korrektur unter den Knöpfen
    const int bx = evSunX(), by = CB_TOP + EV_R + 13;
    canvas.fillRoundRect(bx - 18, by - 10, 36, 20, 10, C_BAR);
    canvas.drawRoundRect(bx - 18, by - 10, 36, 20, 10, C_ACCENT);
    canvas.setFont(F_SMALL);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setTextColor(C_ACCENT);
    canvas.drawString(settings::exposureText(ev).c_str(), bx, by + 1);
  }

  uint16_t dot = C_WARN;
  char txt[32];
  switch (st.state) {
    case printer::State::Ready:
      dot = C_OK;
      snprintf(txt, sizeof txt, "%s", st.name);
      break;
    case printer::State::Printing:
      dot = C_BLUE;
      snprintf(txt, sizeof txt, "%d%%", std::max(0, st.progress));
      break;
    case printer::State::Connecting: snprintf(txt, sizeof txt, "Connecting"); break;
    default: snprintf(txt, sizeof txt, "Searching"); break;
  }
  canvas.setFont(F_SMALL);
  const int qw = st.queued > 0 ? 18 : 0;  // Warteschlange als kleine Zahl im Kreis
  const bool bat = st.state == printer::State::Ready && hasBattery(st);
  const int bw = bat ? BAT_W + 8 : 0;
  const StatusArea sa = statusArea();
  const int sw = headPillW(), sx = headPillX();
  const int sy = sa.y, cy = sy + HEAD_H / 2;
  pill(sx, sy, sw, HEAD_H, C_BAR);
  canvas.fillCircle(sx + 12, cy, 4, dot);
  // Passt der Text nicht (Querformat mit Warteschlange/Akku), bleibt nur der farbige Punkt
  if ((int)canvas.textWidth(txt) <= sw - 24 - qw - bw) {
    canvas.setTextDatum(lgfx::textdatum_t::middle_left);
    canvas.setTextColor(C_TEXT);
    canvas.drawString(txt, sx + 21, cy);
  }
  if (bat) batteryIcon(sx + sw - 8 - qw - BAT_W, cy, st);
  if (qw) {
    canvas.fillCircle(sx + sw - 14, cy, 8, C_BLUE);
    canvas.setTextColor(C_TEXT);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.drawString(String(std::min<int>(st.queued, 9)).c_str(), sx + sw - 14, cy);
  }

  // unten: Look wechseln
  const int bot = cbBot(), rx = cbRX();
  roundButton(CB_L, bot, CB_R);
  chevron(CB_L - 2, bot, -1, 8, C_ACCENT);
  roundButton(rx, bot, CB_R);
  chevron(rx + 2, bot, +1, 8, C_ACCENT);

  const int lx = CB_L + CB_R + 6, lw = rx - CB_R - 6 - lx;  // Platz zwischen den Pfeilen
  pill(lx, bot - 19, lw, 38, C_BAR);
  for (int i = 0; i < kLooks; ++i)
    canvas.fillCircle(VW() / 2 - (kLooks - 1) * 4 + i * 8, bot - 9, 2, i == s.preset % kLooks ? C_ACCENT : C_DIM);
  canvas.setFont(F_MED);
  canvas.setClipRect(lx + 6, bot - 19, lw - 12, 38);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.setTextColor(C_TEXT);
  canvas.drawString(settings::look(s).name, VW() / 2, bot + 7);
  canvas.clearClipRect();

  zoomHint();
}

// Lupe, 12 x 12 Pixel um (cx, cy)
static void magnifier(int cx, int cy, uint16_t c) {
  canvas.drawCircle(cx - 2, cy - 2, 4, c);
  canvas.drawCircle(cx - 2, cy - 2, 3, c);
  canvas.drawLine(cx + 1, cy + 2, cx + 4, cy + 5, c);
  canvas.drawLine(cx + 2, cy + 1, cx + 5, cy + 4, c);
}

// Zoom-Pille in der Kopfzeile: aus = "tap 2x" (Hinweis), an = "Zoom 2x" (orange).
// Nur mit eingeblendeten Bedienelementen; im Vollbild sieht man den Zoom am Bild.
// Zweite Pille: Zoom und rechts der Akku der Kamera (nur mit Akku-Messchip)
static void zoomHint() {
  const bool on = S().zoom;
  const StatusArea a = zoomArea();
  const int w = headPillW(), x = headPillX(), cy = a.y + HEAD_H / 2;
  const board::Battery b = board::battery();
  const int bw = b.present ? CAM_BAT_W + 8 : 0;
  pill(x, a.y, w, HEAD_H, C_BAR);
  if (on) canvas.drawRoundRect(x, a.y, w, HEAD_H, HEAD_H / 2, C_ACCENT);
  magnifier(x + 14, cy, on ? C_ACCENT : C_DIM);
  canvas.setFont(F_SMALL);
  const char* txt = on ? "Zoom 2x" : "tap 2x";
  if ((int)canvas.textWidth(txt) <= w - 25 - 6 - bw) {  // sonst nur die Lupe
    canvas.setTextDatum(lgfx::textdatum_t::middle_left);
    canvas.setTextColor(on ? C_ACCENT : C_DIM);
    canvas.drawString(txt, x + 25, cy);
  }
  if (b.present) batteryIcon(x + w - 8 - CAM_BAT_W, cy, b);
}

// Taste wird gehalten: "Power off" mit Fortschritt
static void drawPowerHold() {
  if (!g_btnLast || !g_btnArmed) return;
  const uint32_t held = millis() - g_btnDownAt;
  if (held < HOLD_HINT_MS) return;
  const float f = std::min(1.0f, (float)(held - HOLD_HINT_MS) / (cfg::POWER_OFF_HOLD_MS - HOLD_HINT_MS));
  const int w = 176, h = 70, x = (VW() - w) / 2, y = (VH() - h) / 2;
  canvas.fillRoundRect(x, y, w, h, 16, C_BAR);
  canvas.drawRoundRect(x, y, w, h, 16, C_BAR2);
  canvas.setFont(F_MED);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.setTextColor(C_TEXT);
  canvas.drawString("Powering off …", VW() / 2, y + 22);
  canvas.fillRoundRect(x + 20, y + 44, w - 40, 8, 4, C_BAR2);
  canvas.fillRoundRect(x + 20, y + 44, std::max(8, (int)((w - 40) * f)), 8, 4, C_ERR);
}

static void drawToast() {
  // Look-Wechsel: groß in der Mitte
  if (millis() - g_lookToastAt < 900) {
    const Look& l = settings::look(settings::get());
    canvas.setFont(F_BIG);
    const int w = std::min(VW() - 30, (int)canvas.textWidth(l.name) + 40);
    const int y = VH() / 2 - 26;
    canvas.fillRoundRect((VW() - w) / 2, y, w, 52, 14, C_BAR);
    canvas.setTextColor(C_ACCENT);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.drawString(l.name, VW() / 2, y + 26);
  }
  const printer::Status st = printer::status();
  const char* msg = nullptr;
  uint32_t at = 0;
  if (millis() - g_toastAt < 1600) {
    msg = g_toast;
    at = g_toastAt;
  }
  if (st.messageAt && millis() - st.messageAt < 2500 && st.messageAt > at) msg = st.message;
  if (!msg || !msg[0]) return;
  canvas.setFont(F_MED);
  if (canvas.textWidth(msg) > VW() - 64) canvas.setFont(F_SMALL);  // lange Meldung
  const int w = std::min(VW() - 40, (int)canvas.textWidth(msg) + 24);
  const int y = VH() - 100;
  canvas.fillRoundRect((VW() - w) / 2, y, w, 30, 15, C_BAR);
  canvas.setTextColor(C_TEXT);
  canvas.setTextDatum(lgfx::textdatum_t::middle_center);
  canvas.drawString(msg, VW() / 2, y + 15);
}

// Zeitmessung der Vorschau (Mittelwerte im seriellen Monitor alle 5 s)
static uint32_t g_tWait, g_tProc, g_tPush, g_tN;
static uint32_t g_lastFrameUs = 0;  // Ruckler erkennen (Abstand der Vorschaubilder)
static const char* printerStateName() {
  switch (printer::status().state) {
    case printer::State::Searching: return "searching";
    case printer::State::Connecting: return "connecting";
    case printer::State::Ready: return "ready";
    case printer::State::Printing: return "printing";
    default: return "off";
  }
}

static void renderCameraFrame(camera_fb_t* fb) {
  const Settings& s = settings::get();
  if (!fb) {
    canvas.fillScreen(C_BG);
    canvas.setFont(F_MED);
    canvas.setTextColor(C_ERR);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.drawString(g_cameraOk ? "No camera image" : "Camera error", VW() / 2,
                      VH() / 2);
    return;
  }
  const uint32_t t = micros();
  const View v = viewFor(s.format, s.zoom, fb->width, fb->height);
  if (v.w < cfg::LCD_W || v.h < cfg::LCD_H) canvas.fillScreen(C_BG);  // Rand sichtbar

  // Tonwert mit den Auto-Levels der letzten Bilder (geglättet, kein Flackern)
  img::ProcParams pp = settings::procParams(s, (uint8_t)g_lo, (uint8_t)g_hi);
  uint8_t lut[256];
  img::buildLut(pp.tone, lut);
  const uint8_t sharp = pp.sharpen ? (uint8_t)std::max(1, pp.sharpen - 1) : 0;  // Vorschau ist kleiner
  const img::PreviewParams p{fb->buf, (int)fb->width, (int)fb->height, v.src, v.w, v.h,
                             s.mirror, s.flip, lut, sharp, pp.dither};

  // Untere Hälfte auf Core 0, obere hier; ohne Helfer alles hier
  uint32_t hist[256] = {0};
  const bool split = g_helper && g_scratch[0];
  const int mid = split ? v.h / 2 : v.h;
  if (split) {
    g_work.p = p;
    g_work.v = v;
    g_work.y0 = mid;
    g_work.y1 = v.h;
    xTaskNotifyGive(g_helper);
  }
  uint8_t* sc = g_scratch[0] ? g_scratch[0] : g_scratch[1];
  if (sc) img::previewRows(p, 0, mid, 0, sc, hist, emitRow, (void*)&v);
  if (split) {
    xSemaphoreTake(g_helperDone, portMAX_DELAY);
    for (int i = 0; i < 256; ++i) hist[i] += g_work.hist[i];
  }
  uint8_t lo, hi;
  img::levelsFromHist(hist, (size_t)v.w * v.h, lo, hi);
  g_lo = g_lo * 0.7f + lo * 0.3f;
  g_hi = g_hi * 0.7f + hi * 0.3f;
  g_tProc += micros() - t;
}

static void shoot(camera_fb_t*& fb) {
  const Settings& s = settings::get();
  static bool firstShot = true;
  if (firstShot) {
    firstShot = false;
    Serial.printf("[boot] erstes Foto nach %lu ms\n", (unsigned long)millis());
  }
  if (s.light == Light::Flash) {
    cam::release(fb);
    board::setLight(true);
    delay(220);                 // Belichtung anpassen lassen
    cam::release(cam::grab());  // altes Bild verwerfen
    fb = cam::grab();
    board::setLight(false);
  }
  if (s.shutterSound) {
    board::setSpeaker(true);  // wird in loop() wieder stumm geschaltet
    g_speakerOn = true;
    sound::shutter();
  }
  Shot sh;
  if (fb && captureFrom(fb, sh)) {
    // Taste noch gedrückt: erst beim Loslassen drucken (langes Halten = Ausschalten)
    if (g_shotFromButton && g_btnLast) {
      dropShot(g_pending);
      g_pending = sh;
    } else {
      commitShot(sh);
    }
  }
  g_shotFromButton = false;
  // Fernauslöser: nach der Aufnahme kurz blitzen, damit man vor der Kamera sieht, dass
  // ausgelöst wurde (beim Blitz-Modus hat es ohnehin geblitzt)
  if (g_shotRemote && s.light != Light::Flash) {
    const bool on = s.light == Light::On;
    board::setLight(!on);
    delay(120);
    board::setLight(on);
  }
  g_shotRemote = false;
  g_freezeUntil = millis() + 350;
  g_flashUntil = millis() + 90;
}

static void toggleZoom() {
  S().zoom = !S().zoom;
  toast(S().zoom ? "Zoom 2x" : "Zoom off");
}

// Doppeltippen aufs Bild = Zoom. Der erste Tipp blendet die Bedienelemente schon ein/aus;
// kommt schnell ein zweiter, wird das rückgängig gemacht und stattdessen gezoomt.
// Gemessen wird zwischen dem Aufsetzen der Finger (nicht der Auswertung, die erst nach dem
// Sucherbild kommt).
static constexpr uint32_t DOUBLE_TAP_MS = 400;
static uint32_t g_freeTapAt = 0;
static bool g_freeTapControls = false;  // Zustand vor dem ersten Tipp

static void freeTap(uint32_t downAt) {
  if (g_freeTapAt && downAt - g_freeTapAt < DOUBLE_TAP_MS) {
    g_freeTapAt = 0;
    g_controls = g_freeTapControls;
    toggleZoom();
    return;
  }
  g_freeTapAt = downAt ? downAt : 1;
  g_freeTapControls = g_controls;
  g_controls = !g_controls;  // freie Fläche: ein-/ausblenden
}

static void cameraTap(int x, int y, uint32_t downAt = millis()) {
  const int rx = cbRX(), bot = cbBot();
  const StatusArea sa = statusArea();
  const StatusArea za = zoomArea();
  if (!g_controls) {  // ausgeblendet: jeder Tipp blendet ein (zweimal schnell = Zoom)
    freeTap(downAt);
    return;
  }
  if (hitCircle(x, y, CB_L, CB_TOP, CB_HIT)) {
    openMenu();
  } else if (hitCircle(x, y, evMinusX(), CB_TOP, EV_HIT)) {
    changeExposure(-1);
  } else if (hitCircle(x, y, evPlusX(), CB_TOP, EV_HIT)) {
    changeExposure(+1);
  } else if (y >= za.y - 4 && y < za.y + HEAD_H + 6 && x >= headPillX() - 6 &&
             x < headPillX() + headPillW() + 6) {
    toggleZoom();  // Zoom-Pille
  } else if (hitCircle(x, y, CB_L, bot, CB_HIT)) {
    switchLook(-1);
  } else if (hitCircle(x, y, rx, bot, CB_HIT)) {
    switchLook(+1);
  } else if (y > bot - 26 && x > CB_L + CB_R && x < rx - CB_R) {
    switchLook(+1);  // Look-Anzeige
  } else if (y >= sa.y - 6 && y < sa.y + HEAD_H + 2 && x >= headPillX() - 6 &&
             x < headPillX() + headPillW() + 6) {
    g_printersBack = Screen::Camera;
    g_screen = Screen::Printers;  // Status antippen -> Drucker
    printer::startScan();
    applyLightSetting();
  } else {
    freeTap(downAt);
  }
}

static void cameraSwipe(int dx, int dy) {
  if (abs(dx) > abs(dy)) {
    switchLook(dx < 0 ? 1 : -1);
  } else {
    changeExposure(dy < 0 ? 1 : -1);  // hoch = heller
    toast("Exposure %s", settings::exposureText(S().exposure).c_str());
  }
}

// ------------------------------------------------------------ Eingaben ----
// Der Touch wird mehrmals pro Sucherbild abgefragt (sampleTouch), sonst ginge bei 5–10
// Bildern pro Sekunde die kurze Pause zwischen zwei Tipps verloren. Fertige Tipps und
// Wischer landen in einer kleinen Warteschlange und werden erst in handleInput()
// ausgeführt (nicht mitten im Zeichnen des Sucherbilds).
struct TouchEvent {
  bool swipe;
  int x, y, dx, dy;
  uint32_t downAt;  // wann der Finger aufgesetzt hat
};
// ------------------------------------------------------------ Auto-Aus ----
// Ohne Bedienung schaltet die Kamera nach S().autoOffMin Minuten ab (sonst leert ein
// versehentlicher Klick in der Tasche über Nacht den Akku). 15 s vorher wird das Display
// dunkel; jede Berührung oder Taste hält sie an. Drucken, Auslöseton, Änderungen und
// Seitenaufrufe vom Handy zählen auch als Bedienung.
static uint32_t g_activityAt = 0;
static bool g_autoOffDim = false;
static constexpr uint32_t AUTO_OFF_WARN_MS = 15000;

static void noteActivity() { g_activityAt = millis(); }

static void autoOffTick() {
  static uint32_t lastChanges = 0, lastViews = 0;
  const uint32_t ch = settings::changeCount(), pv = web::pageViews();
  const printer::Status st = printer::status();
  if (ch != lastChanges || pv != lastViews || st.state == printer::State::Printing || st.queued > 0 ||
      sound::busy()) {
    lastChanges = ch;
    lastViews = pv;
    noteActivity();
  }
  const uint32_t limit = S().autoOffMin * 60000u;
  const uint32_t idle = millis() - g_activityAt;
  if (limit && idle >= limit) {
    Serial.printf("[ui] Auto-Aus nach %u min ohne Bedienung\n", (unsigned)S().autoOffMin);
    shutdown();
  } else if (limit && idle >= limit - AUTO_OFF_WARN_MS) {
    if (!g_autoOffDim) {
      g_autoOffDim = true;
      board::setBacklight(1);
      toast("Turning off – tap to stay on");
    }
  } else if (g_autoOffDim) {
    g_autoOffDim = false;
    board::setBacklight(S().lcdLevel);
  }
}

static TouchEvent g_touchEv[4];
static int g_touchEvN = 0;
static uint32_t g_touchDownAt = 0;

static void sampleTouch() {
  int x, y;
  const bool down = board::readTouch(x, y);
  if (down != g_touchDown) noteActivity();  // nur Wechsel (Druck in der Tasche hält nicht wach)
  if (down) toView(x, y);  // ab hier alles in Koordinaten der (gedrehten) Ansicht
  if (down && !g_touchDown) {
    g_touchDown = true;
    g_dragging = false;
    g_tx0 = g_tx = x;
    g_ty0 = g_ty = y;
    g_touchDownAt = millis();
    g_menuScrollStart = g_menuScroll;
  } else if (down) {
    g_tx = x;
    g_ty = y;
    if (abs(g_tx - g_tx0) > 12 || abs(g_ty - g_ty0) > 12) g_dragging = true;
    if (g_dragging && g_screen == Screen::List) {
      g_menuScroll = std::max(0, std::min(menuMaxScroll(), g_menuScrollStart - (g_ty - g_ty0)));
      g_dirty = true;
    }
  } else if (g_touchDown) {
    g_touchDown = false;
    if (g_touchEvN < 4)
      g_touchEv[g_touchEvN++] = {g_dragging, g_tx0, g_ty0, g_tx - g_tx0, g_ty - g_ty0, g_touchDownAt};
  }
}

static void handleTouchEvents() {
  sampleTouch();
  const int n = g_touchEvN;
  g_touchEvN = 0;
  for (int i = 0; i < n; ++i) {
    const TouchEvent e = g_touchEv[i];
    g_dirty = true;
    if (g_screen == Screen::Camera) {
      g_controlsAt = millis();
      if (!e.swipe) cameraTap(e.x, e.y, e.downAt);
      else if (abs(e.dx) > 30 || abs(e.dy) > 30) cameraSwipe(e.dx, e.dy);
      applyLightSetting();
    } else if (!e.swipe) {
      switch (g_screen) {
        case Screen::Menu: menuTap(e.x, e.y); break;
        case Screen::List: listTap(e.x, e.y); break;
        case Screen::Edit: editTap(e.x, e.y); break;
        case Screen::Printers: printersTap(e.x, e.y); break;
        case Screen::Remote: remoteTap(e.x, e.y); break;
        default: break;
      }
      applyLightSetting();
    }
  }
}

static void handleInput() {
  // Hardware-Auslöser (GPIO0, optional GPIO44 an der UART-Buchse): nimmt sofort beim Drücken
  // auf, gedruckt und gespeichert wird beim Loslassen. Lange halten = ausschalten (das Foto
  // wird dann verworfen).
  const bool btn = board::shutterDown();
  if (btn != g_btnLast && millis() - g_btnChange > 40) {
    noteActivity();  // nur Wechsel: eine dauerhaft gedrückte Taste hält die Kamera nicht wach
    g_btnChange = millis();
    g_btnLast = btn;
    if (btn && g_btnArmed) {
      g_btnDownAt = millis();
      if (g_screen != Screen::Camera) {
        goCamera();  // aus dem Menü: nur zurück zum Sucher, noch kein Foto
        g_btnNoShot = true;
      } else {
        g_btnNoShot = false;
        g_shootRequest = true;
        g_shotFromButton = true;
      }
    } else if (!btn) {
      if (!g_btnArmed) {
        g_btnArmed = true;  // Einschalt-Druck ist vorbei
      } else if (g_btnNoShot) {
        g_btnNoShot = false;
      } else if (millis() - g_btnDownAt < HOLD_HINT_MS) {
        commitShot(g_pending);
      } else if (g_pending.job) {
        dropShot(g_pending);
        toast("Photo discarded");
      }
    }
  }
  if (g_btnLast && g_btnArmed && millis() - g_btnDownAt >= cfg::POWER_OFF_HOLD_MS) shutdown();

  handleTouchEvents();
}

// ----------------------------------------------------------- Öffentlich ----
void begin(bool cameraOk) {
  g_cameraOk = cameraOk;
  C_PAPER = rgb(238, 234, 224);
  C_INK = rgb(28, 28, 34);
  C_BG = rgb(18, 18, 20);
  C_BAR = rgb(40, 41, 46);
  C_BAR2 = rgb(70, 72, 80);
  C_TEXT = rgb(235, 235, 235);
  C_DIM = rgb(140, 142, 150);
  C_ACCENT = rgb(255, 176, 0);
  C_OK = rgb(60, 200, 90);
  C_WARN = rgb(240, 180, 40);
  C_ERR = rgb(240, 70, 60);
  C_BLUE = rgb(70, 150, 255);
  S_PAPER = swapped(C_PAPER);
  S_INK = swapped(C_INK);
  S_PAPER_DIM = swapped(rgb(92, 90, 86));
  S_INK_DIM = swapped(rgb(20, 20, 24));

  canvas.setPsram(true);
  canvas.setColorDepth(16);
  canvas.createSprite(cfg::LCD_W, cfg::LCD_H);
  canvas.setRotation(viewRotation());
  initPreview();
  buildMenu();
  // Taste beim Start gedrückt (= Einschalten aus dem Tiefschlaf): erst nach dem
  // Loslassen wieder als Auslöser werten
  g_btnLast = board::shutterDown();
  g_btnArmed = !g_btnLast;
  g_btnChange = millis();
  noteActivity();
  applyLightSetting();
}

void loop() {
  // Ausrichtung kann sich jederzeit ändern (Menü, Handy). Gilt für Zeichnen und Touch.
  if (canvas.getRotation() != viewRotation()) {
    canvas.setRotation(viewRotation());
    g_dirty = true;
  }
  handleInput();
  serviceWeb();
  feedTestStrips();  // Dichte-Streifen des Testdrucks nachschieben

  if (g_screen == Screen::Camera) {
    uint32_t t0 = micros();
    camera_fb_t* fb = g_cameraOk ? cam::grab() : nullptr;
    const uint32_t wait = micros() - t0;
    sampleTouch();
    g_tWait += wait;
    // Der Abstand zum letzten Bild enthält die Wartezeit des *vorigen* Durchlaufs
    static uint32_t prevWait = 0;
    if (g_lastFrameUs && t0 - g_lastFrameUs > 250000 && !g_shootRequest && millis() > g_freezeUntil + 300)
      Serial.printf("[ui] Ruckler bei %lu s: %lu ms seit dem letzten Bild, davon %lu ms auf ein "
                    "gültiges Kamerabild gewartet (Drucker: %s)\n",
                    (unsigned long)(millis() / 1000), (unsigned long)((t0 - g_lastFrameUs) / 1000),
                    (unsigned long)(prevWait / 1000), printerStateName());
    prevWait = wait;
    g_lastFrameUs = t0;
    const bool frozen = millis() < g_freezeUntil;
    // Bedienelemente nach 2 s ohne Berührung ausblenden (Vollbild)
    if (g_controls && !g_touchDown && millis() - g_controlsAt > CONTROLS_HIDE_MS) g_controls = false;
    if (g_shootRequest && fb) {
      g_shootRequest = false;
      shoot(fb);
    } else if (g_shootRequest && !g_cameraOk) {
      g_shootRequest = false;
      g_shotFromButton = false;
      g_shotRemote = false;
      toast("No camera");
    }
    if (!frozen) renderCameraFrame(fb);
    cam::release(fb);
    sampleTouch();

    if (millis() < g_flashUntil) canvas.fillScreen(C_PAPER);
    if (g_controls) drawControls();
    drawToast();
    drawPowerHold();
    t0 = micros();
    pushCanvas();
    g_tPush += micros() - t0;
    static bool firstFrame = true;
    if (firstFrame && fb) {
      firstFrame = false;
      Serial.printf("[boot] erstes Sucherbild nach %lu ms\n", (unsigned long)millis());
    }
    ++g_tN;
    sampleTouch();

    ++g_fpsFrames;
    if (millis() - g_fpsT0 > 5000) {
      g_fps = g_fpsFrames / 5;
      g_fpsFrames = 0;
      g_fpsT0 = millis();
      Serial.printf("[ui] %d fps, Chip %.0f °C, PSRAM frei %u KB, intern %u KB\n", g_fps,
                    temperatureRead(),
                    (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                    (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
      if (const uint32_t bad = cam::takeBadFrames())
        Serial.printf("[ui] Kamera: %u unvollständige Bilder verworfen (Drucker: %s)\n",
                      (unsigned)bad, printerStateName());
      if (g_tN) {  // wo die Zeit pro Bild bleibt (ms)
        const float n = g_tN * 1000.0f;
        Serial.printf("[ui] pro Bild: Kamera warten %.1f | Bild berechnen %.1f | Display %.1f ms "
                      "(%s, %d MHz)\n",
                      g_tWait / n, g_tProc / n, g_tPush / n,
                      g_helper ? "2 Kerne" : "1 Kern", settings::get().camMhz);
        g_tWait = g_tProc = g_tPush = g_tN = 0;
      }
    }
  } else if (liveEdit()) {
    // Look-Wert einstellen: Sucherbild mit dem geänderten Look dahinter
    g_lastFrameUs = 0;
    camera_fb_t* fb = cam::grab();
    sampleTouch();
    renderCameraFrame(fb);
    cam::release(fb);
    sampleTouch();
    drawLiveEditOverlay();
    drawToast();
    pushCanvas();
    sampleTouch();
    g_dirty = false;
  } else {
    // Menüs: nur neu zeichnen, wenn nötig (Druckerliste/QR regelmäßig)
    g_lastFrameUs = 0;
    static uint32_t lastDraw = 0;
    const uint32_t every = g_screen == Screen::Printers ? 300
                           : g_screen == Screen::Remote ? 400
                           : web::active()              ? 600  // Änderungen vom Handy zeigen
                                                        : 0;
    if (g_dirty || (every && millis() - lastDraw > every) || millis() - g_toastAt < 1700 ||
        millis() - g_lookToastAt < 1000) {
      g_dirty = false;
      lastDraw = millis();
      switch (g_screen) {
        case Screen::Menu: drawMenu(); break;
        case Screen::List: drawList(); break;
        case Screen::Edit: drawEdit(); break;
        case Screen::Remote: drawRemote(); break;
        default: drawPrinters(); break;
      }
      drawToast();
      pushCanvas();
    }
    delay(15);
  }

  // Auslöseton am Handy geändert: neu vorberechnen (nicht während er spielt)
  if (sound::selected() != S().shutterSound && !sound::busy()) sound::select(S().shutterSound);
  // Verstärker nach dem Auslöseton wieder stumm (I2C nur aus diesem Task)
  if (g_speakerOn && !sound::busy()) {
    board::setSpeaker(false);
    g_speakerOn = false;
  }

  // Status-LED: blau beim Drucken
  static printer::State lastState = printer::State::Idle;
  const printer::State st = printer::status().state;
  if (st != lastState) {
    lastState = st;
    if (st == printer::State::Printing) board::setRgb(0, 0, 40);
    else board::setRgb(0, 0, 0);
  }
  autoOffTick();
  settings::loop();
}

}  // namespace ui
