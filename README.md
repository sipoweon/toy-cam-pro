# ThermoCam – a "ToyCamera PRO" for thermal cat printers

Firmware that turns the **Elecrow AI Camera Module** (ESP32-S3, 2 MP camera, 1.83" touch
display) into a fast little camera that prints over Bluetooth on cheap **thermal "cat
printers"** (58 mm paper, the kind sold with kids' instant cameras).

The idea: thermal printers are great creative tools, but the toy cameras around them are slow
and give you almost no control. ThermoCam keeps the fun and adds what a photographer wants –
a viewfinder that shows the real print, proper dithering, exposure control and no shutter lag.
The camera stays small; the printer can sit in your bag.

> **Status:** first public version. It works well with the two printers I own (see
> [Supported printers](#supported-printers)). Feedback, printer reports and ideas are very
> welcome – please open an issue.

**▶ [Watch the 2-minute demo video](https://www.reddit.com/r/ThermalPrintCameras/comments/1yhixka/working_on_a_toycamera_pro/)** ·
[Flash it from your browser](https://sipoweon.github.io/toy-cam-pro/) ·
[Latest release](https://github.com/sipoweon/toy-cam-pro/releases/latest) ·
[3D-printable enclosure](hardware/README.md)

<!-- TODO: photo of the camera and some real prints -->

```
 ┌──────────────── Elecrow AI Camera ───────────────┐        BLE        ┌──────────────┐
 │ GC2145 ─► dithered viewfinder ─► shutter         │  ───────────────► │  cat printer │
 │                 core 1                 │         │   0xAE30 service  │  (V5G / V5X) │
 │                                        ▼         │                   │              │
 │      core 0: print queue ─► dither 384 px ─► V5G/V5X protocol        │  384 dots    │
 └──────────────────────────────────────────────────┘                   └──────────────┘
```

## Features

- **What you see is what you print.** The live image runs through the same pipeline as the
  print and is shown in paper/ink colors, full screen. Controls appear on tap and hide again
  after 2 s.
- **Four looks = four dithering algorithms:** Atkinson (punchy), Stucki (smooth gradients),
  Blue Noise (even grain, no patterns), Halftone (round newspaper dots). Brightness,
  contrast, gamma and sharpness per look, adjusted **with a live preview** behind the slider.
- **Fast.** About 0.7 s from power-on to viewfinder (at 20 MHz camera clock), no shutter
  lag – the photo is the frame you are looking at. Up to **4 photos queue up** while the
  printer works, so you can keep shooting. Dithering and Bluetooth run on the second core,
  the viewfinder doesn't stutter.
- **Camera-like controls:** exposure compensation ±3 EV right in the viewfinder, 2× zoom by
  double tap, landscape or portrait UI, one button on/off (click = on, hold 1 s = off).
- **Print formats:** **Full** (exactly the viewfinder, 384×454 dots), **Square** (384×384) and
  **Wide** – two frames side by side as a long panorama strip (384×908).
- **Tuned for thermal paper:** auto contrast from the histogram, gamma to compensate dot gain,
  a head-warming bar in the test print, adjustable tear-off margin in mm.
- **Printer handling:** finds compatible printers, connects, remembers the printer,
  reconnects after a drop, detects the protocol (V5G/V5X), shows the printer's battery.
- **Phone as remote, no app:** the camera opens its own Wi-Fi and shows a QR code. The phone
  page changes every setting (the camera preview shows the effect live), triggers the
  shutter remotely and **prints photos from the phone**.
- **microSD:** every shot is saved as a color JPG, optionally also the printed black & white
  image as BMP – in the background, without slowing down the shutter.
- **Extras:** five synthesized shutter sounds (Click, SLR, Rangefinder, Instant, Wind-on),
  flash or steady light via the extra LED, "print last image", optional big external
  shutter button, optional camera battery gauge.

## What you need

| Part | Notes |
|---|---|
| [Elecrow AI Camera Module](https://www.elecrow.com/wiki/AI-Camera-Development-Board-Vision-Sensor-Board-Powered-By-ESP32.html) | ESP32-S3R8 (16 MB flash, 8 MB PSRAM), GC2145 camera, ST7789 240×284 touch display, speaker, microSD. Has a LiPo charger on board (charges over USB-C). |
| LiPo battery | Mine is an **LP803450** (fits the enclosure). The module takes a JST SH 1.0 mm 2-pin plug; check polarity against the **+** mark on the board. |
| Bluetooth thermal printer | A 58 mm "cat printer" that works with the *Fun Print*, *iPrint* or *Tiny Print* app – see [Supported printers](#supported-printers). |
| microSD card (optional) | FAT32, for saving photos. |
| Push button (optional) | Big external shutter, wired to the UART socket – see [External shutter button](#external-shutter-button). |
| 3D-printed enclosure (optional) | Two printed parts and 6 × M3 × 8 screws – see [hardware/](hardware/README.md). |
| MAX17048 breakout (optional) | Battery level for the camera – see [Camera battery gauge](#camera-battery-gauge). |

## Supported printers

| Printer | Reports as | Protocol | Status |
|---|---|---|---|
| C15 toy instant printer | `MX06` | V5G | tested – prints a portrait photo in about 2.7 s |
| SC03h | `SC03h-xxxx` | V5G ("tiny" family) | tested |

Other printers of the same families should work: classic cat printers (GB01, GT01, MX05,
MX06, MX10 …), V5X devices (MXW01, C17, X1/X2, many kids' cameras) and the "tiny" family
(SC03h, FC02, X2H, GB0x …). The firmware detects the protocol on connect. If your printer
works – or doesn't – please open an issue with its name and the serial log.

**Print density** only works on V5X printers. The two V5G printers above ignore every heat
command (tested with a 10-strip diagnosis print), so the setting is locked for them.

## Install from the browser (no tools needed)

**[sipoweon.github.io/toy-cam-pro](https://sipoweon.github.io/toy-cam-pro/)** – plug the
camera in, click *Connect & install*, done. Works in Chrome or Edge on a computer (or Chrome on
Android with an OTG adapter). On a first install tick *Erase device*; for updates leave it
unticked to keep your settings. On macOS you may need the CH340 driver first (see
[If the board isn't detected](#if-the-board-isnt-detected)).

Firmware files for esptool are attached to every
[release](https://github.com/sipoweon/toy-cam-pro/releases).

## Build and flash

The `ThermoCam/` folder is a normal Arduino sketch (`ThermoCam.ino` + `src/`). It builds with
**PlatformIO** (what I use and test with) or with the **Arduino IDE**.

### PlatformIO (recommended)

`platformio.ini` uses the **pioarduino** platform (Arduino-ESP32 3.x), 16 MB flash, OPI PSRAM,
LovyanGFX 1.2.36 and NimBLE-Arduino 2.5.2. pioarduino needs a Python **with the `lzma`
module** – the Python bundled with the VS Code extension lacks it on some Macs.

```bash
pio run -t upload
```

```bash
pio device monitor
```

Optional: copy `platformio_local.example.ini` to **`platformio_local.ini`** and put your USB
port in it (`ls /dev/cu.*`). Git ignores that file. After that, `./update.sh` pulls the latest
version, builds, flashes and opens the serial monitor (`./update.sh --no-pull` skips the pull).

### Arduino IDE

1. Install [Arduino IDE 2](https://www.arduino.cc/en/software).
2. Boards Manager: install **"esp32 by Espressif Systems"** version **3.3.x**.
3. Library Manager: install **LovyanGFX** (lovyan03) and **NimBLE-Arduino** (h2zero, 2.x).
4. Open `ThermoCam/ThermoCam.ino`.
5. Tools menu:

   | Setting | Value |
   |---|---|
   | Board | ESP32S3 Dev Module |
   | USB CDC On Boot | Disabled |
   | CPU Frequency | 240 MHz |
   | Flash Mode | QIO 80 MHz |
   | Flash Size | 16 MB (128 Mb) |
   | Partition Scheme | **Custom** |
   | PSRAM | OPI PSRAM |
   | Upload Speed | 921600 |

   The firmware is about 3.6 MB – bigger than every built-in partition scheme for this board.
   With **Custom**, the IDE uses `ThermoCam/partitions.csv` (6.25 MB per app slot).
6. Upload, then open the serial monitor at 115200 baud.

### If the board isn't detected

Hold the AI button (= BOOT/GPIO0), tap Reset, release, upload again.

**macOS:** the USB-serial chip is a **WCH CH340** (USB ID `1a86:7522`) and needs the WCH
driver ("CH34XSER_MAC" from wch-ic.com): move `CH34xVCPDriver.app` to *Applications*, open
it, *Install*, allow it under *System Settings → General → Login Items & Extensions → Driver
Extensions*, reboot. The board then shows up as `/dev/cu.wchusbserial…`. A `/dev/cu.usbmodem…`
is **not** the board.

### Releases and the web flasher

A GitHub Actions workflow (`.github/workflows/firmware.yml`) runs the PC tests and builds the
firmware on every push to `main` and every pull request. Pushes to `main` also update the web
flasher (`flasher/index.html` plus the firmware, packed by `tools/make_flasher.sh`). A version
tag creates a release with the firmware images:

```bash
git tag v0.1.0
```

```bash
git push origin v0.1.0
```

The version shows up in the first line of the serial log (`[ThermoCam] v0.1.0, Start …`);
local builds say `dev`.

### Tests on the PC

Protocol, image processing and settings migration are platform-independent and tested on the
PC; the packets are checked against the byte sequences of the reverse-engineering projects:

```bash
./test/host/run.sh
```

## First start

1. Switch the printer on and close its phone app (the printer accepts only one connection).
2. Start ThermoCam. It scans for printers offering the `0xAE30`/`0xAF30` service or a known
   name and remembers the first one. If nothing is found: tap the status at the top center
   → list of all BLE devices → tap your printer (entries with ✓ look compatible).
3. **Menu → Printer → Test print.** A black bar (warms up the head), then gray steps, solid
   black, hairlines and small text – always Stucki with a neutral curve, independent of the
   look. On V5X printers you get five strips with **density 1 to 5**; pick the lowest one
   where black is solid without the dark steps filling in.
4. The serial monitor shows the detected protocol, e.g.
   `verbunden mit MX06, MTU 248, Protokoll V5G` (log messages are German for now).

## Using the camera

Default orientation is **landscape** (camera rotated counter-clockwise):

```
   [☰]    ● MX06    [− ☀ +]     ← exposure compensation
        🔍 tap 2x       +1      ← zoom hint / current correction (only if not 0)

   [‹]    •••• Atkinson      [›]
```

| Action | Result |
|---|---|
| **AI button** click | take a photo and print it (printed on release) |
| **AI button** hold 1 s | power off (the photo of this press is discarded) |
| **AI button** while off | power on (one click) |
| Shutter while in a menu | back to the viewfinder (no photo) |
| Tap the viewfinder | show / hide controls (they hide by themselves after 2 s) |
| **‹ / ›** or swipe left/right | previous / next **look** |
| **− ☀ +** or swipe up/down | exposure, one stop per tap (−3 … +3) |
| Double tap the image | 2× zoom on/off |
| Status at the top | find / choose printer |
| **☰** | menu |

Status dot: green = connected, yellow = searching/connecting, blue = printing; a blue number
is the number of queued photos. The ☰ icon turns orange while Wi-Fi is on.

**Menu:** six cards – **Phone** (QR code), **Look**, **Image & Print** (Exposure, Format,
Print density, Print speed, Tear-off margin 0–30 mm, Zoom 2x, Mirror, Upside down), **Camera**
(Orientation, Shutter sound, Light, Display brightness, Camera clock, Auto power-off, Power off), **SD card**
and **Printer** (Test print, Feed paper, Print last image, Find printer, Protocol, Forget
printer). Numbers open a page with big − / + buttons; for the look values the live viewfinder
keeps running behind a slim − value + bar. Choices (look, format, sound …) open a list.

### Looks

| Look | Character |
|---|---|
| Atkinson | passes on only 6/8 of the error: punchy, lights and darks snap to white/black – the classic Mac look |
| Stucki | full error spread over 12 neighbors: accurate grays, smoothest gradients, slightly softer |
| Blue Noise | even, pattern-free grain, like film grain |
| Halftone | round dots on a 45° screen (~36 lpi), like a newspaper – retro |

Blue Noise and Halftone use threshold matrices generated by `tools/gen_dither_tables.py`.
"Reset look" (menu or phone page, tap twice) restores the factory tone settings of the
current look.

### Exposure, zoom and formats

- **Exposure** applies to all looks and starts at 0 after power-on. It works like a longer or
  shorter exposure ("+" lifts the midtones and lets highlights clip), unlike *Brightness* in
  the look, which shifts everything evenly. The look is the style; exposure adapts to the
  light of the moment.
- **Zoom 2x** prints the center, half as wide and high, scaled up – slightly softer, hardly
  visible after dithering. Off after every power-on.
- **Wide** prints a strip twice as long as a full frame (about 11 cm) from a narrow part of the
  sensor image (about 200×480 px), so it is a bit softer.
- **Orientation:** landscape by default, portrait in Menu → Camera. Prints always run across
  the paper width; photos on the SD card are stored upright.

### Phone page

1. **☰ → Phone** – the display shows a QR code.
2. Scan it with the phone camera → join the `ThermoCam-xxxx` Wi-Fi.
3. The display then shows a **second QR code** – scan that too; the page opens in the normal
   browser (or type `http://192.168.4.1`).

Four tabs: **Camera** (status, look, exposure, big shutter, print last / feed / test print),
**Looks**, **From phone** (print a photo from the phone, optionally rotated lengthwise) and
**Settings**. On Android the page goes full screen on first tap; on iPhone use
Share → *Add to Home Screen*.

Why two codes? A page that opens by itself (like a hotel login) runs in a mini window that
can't pick photos, so the camera tells the phone "internet OK" and you open the page in the
real browser. The Wi-Fi password is random per device and stays the same. Wi-Fi turns off via
the page, the camera menu or after 10 minutes without a phone. Wi-Fi and Bluetooth share the
antenna, so prints may take a bit longer meanwhile.

### microSD card

```
ThermoCam/IMG_0001.jpg        color photo, crop of the chosen format at camera resolution
ThermoCam/IMG_0001_druck.bmp  exactly the printed black & white image (384 dots wide, 203 dpi)
```

Menu → **SD card → Save**: *Off*, *Photo* (JPG only) or *Photo+print* (default). Numbering
continues after the highest existing file. Photos printed from the phone aren't saved.

### Shutter sounds

Off, **Click** (default), **SLR** (mirror up, shutter, mirror down), **Rangefinder** (quiet
leaf shutter), **Instant** (click, then the motor whirs the print out) and **Wind-on** (click,
then film advance with ratchet). The sounds are synthesized on the device; the amplifier is
only on while a sound plays.

### Power

Hold the button 1 s to power off ("Powering off …" appears after 0.4 s; releasing cancels).
Display, Wi-Fi and Bluetooth go off and the ESP32 enters light sleep (~0.25 mA). A click on
the AI button or the external button powers it on again – the camera restarts on release
(GPIO0 is the boot pin; pressed during reset, the ESP32 would stay in flash mode).

**Auto power-off:** without use the camera turns itself off after 5 minutes (Menu → Camera →
Auto power-off: never / 2 / 5 / 10 / 30 min). 15 s before, the display dims; a touch or a
button press keeps it on. Printing and the phone page count as use. A button that stays pressed
(e.g. squeezed in a bag) neither keeps the camera on nor wakes it: when off, a press only counts
if it is released within 3 s.

**Empty battery:** when the supply is too weak to start (brownout, or three aborted starts in a
row), the camera stays off without display and camera instead of restarting over and over.
Charge it, then click the AI button.

The battery charges over USB-C whether the camera is on or off (the charger chip does this on
its own). With USB plugged in, the camera runs from USB and the battery gets the full charge
current of about 500 mA (set by R45 = 2 kΩ on the TP4059): a 1500 mAh battery is full after about
4 hours, whatever the charger's wattage. The red power LED is wired to the always-on 3.3 V rail and draws about 0.3 mA even
when off; desolder D6 or its resistor R43 (5.1 kΩ) to save that.

## Hardware mods

### External shutter button

The AI button is tiny. A big push button can go on the 4-pin UART socket **J5** (HY2.0,
2.0 mm pitch):

| J5 | Signal | Button |
|---|---|---|
| Pin 1 | GND | contact 1 |
| Pin 2 | 5 V input (charges the battery) | **do not connect** |
| Pin 3 | RX → level shifter → GPIO44 | contact 2 |
| Pin 4 | TX | **do not connect** |

![Button wires on the UART socket: black to GND, red to RX](hardware/uart-mod.png)

For the [enclosure](hardware/README.md), solder the wires straight to the pins as in the photo. Pin 1 beeps against the metal of the USB-C socket with a continuity tester. Nothing to
configure – the button works exactly like the AI button, including power on/off.

- GPIO44 can't wake the ESP32 from deep sleep, which is why "off" is light sleep. If the radio
  hangs on power-off (e.g. mid-print), the camera falls back to deep sleep; then only the AI
  button or Reset wakes it.
- RX is shared with the CH340 USB-serial chip. Short presses with USB plugged in are fine; just
  don't press while flashing.

### Camera battery gauge

The Elecrow board can't measure its battery: the charger (TP4059) only drives the two-color
LED, and the battery voltage isn't routed to any ESP32 pin. A **MAX17048** (or MAX17049) fuel
gauge, e.g. Adafruit product 5580, adds a battery icon with charging indicator. The firmware
finds it automatically (I2C 0x36).

| Gauge | Camera (pads P1–P4, 1.5 mm, board edge) |
|---|---|
| GND | P2 (GND) |
| VIN (I2C pull-up supply) | P1 (3.3 V) |
| SDA | P3 (GPIO16) |
| SCL | P4 (GPIO15) |
| Battery + / − | in parallel with the battery |

The module's I2C lines must only be pulled up to 3.3 V – remove pull-ups that go to the battery
voltage.

## How the printers work

These printers don't speak ESC/POS but their own BLE protocol. **Common:** service `0xAE30`
(sometimes `0xAF30`), write to `0xAE01`, notifications on `0xAE02`. Frame:
`prefix(2) | cmd | 00 | length(LE, 2) | payload | CRC-8 | FF`, CRC-8 polynomial 0x07, init 0,
over the payload only. Image rows are 384 dots = 48 bytes, **LSB first**, 1 = black.

**V5G** (prefix `51 78`, classic cat printers):
`A3` status → `A4` blackening (0x31–0x35) → `A6` lattice start → `AF` energy → `BE 00` image
mode → `BD` motor speed → one `A2` packet per row → `BD` → `A1` → `A6` lattice end → `A3`.
Flow control: notification `AE 10` = pause, `AE 00` = resume. Status byte: 0x01/0x09 no paper,
0x04 overheated, 0x08 battery low.

**V5X** (prefix `22 21`, newer devices like MXW01, C17):
- Connect: `B1` (firmware info; the last digit is the head type).
- The printer may send a **signature challenge `B3`** (10 bytes); the answer is an HMAC-SHA256
  with a time-dependent key (implemented in `protocol.cpp`).
- Print: `A2` density (0x58…0x62) → `A9` start (height, 0x30 = 48 bytes/row, mode; **without**
  CRC/FF) → printer answers `A9 00` (OK) or `A9 01` (busy, retry) → **the whole raster in one
  go over `0xAE03`** → `AD` finish. During printing the printer sends `A1` status.
- `A3` with the `22 21` prefix feeds paper on V5X – don't use it as a status query.

**Tiny** (SC03h, FC02, X2H …): same packets as V5G, but no `F2`, no `A3`/`A6` lattice at the
start and `AF` 20000. Detected by Bluetooth name.

On connect the firmware first tries the harmless V5X info query (`B1`), then the V5G status
query (`A3`), and uses whichever answers. Menu → Printer → *Protocol* can force one.

A cold print head prints the first millimeters noticeably lighter after a pause, which is why
the test print starts with a black warm-up bar.

## Hardware reference (Elecrow AI Camera)

| Function | Connection |
|---|---|
| Display ST7789 240×284 | SPI: SCK 14, MOSI 13, DC 9, CS 10 |
| Touch CST816S (0x15) | I2C: SDA 16, SCL 15, INT 11 |
| IO expander AW9523 (0x5A) | same I2C bus |
| ↳ power hold | AW P1_0 (pin 8) – **must be on at start**, otherwise the device turns off on battery |
| ↳ extra light | AW P1_1 (pin 9) |
| ↳ display backlight | AW P1_3 (pin 11, PWM) |
| ↳ RGB LED | AW P0_4/5/6 (G/R/B, PWM) |
| ↳ speaker mute | AW P1_4 (pin 12) |
| Camera GC2145 | XCLK 39, SCL 40, SDA 41, D0–D7 20/18/17/19/21/47/38/46, VSYNC 42, HREF 45, PCLK 48 |
| AI button | GPIO0 (active low) |
| UART socket J5 (HY2.0) | 1 GND, 2 5 V in, 3 RX (GPIO44 via BSS138), 4 TX (GPIO43) |
| I2C pads P1–P4 | P1 3.3 V, P2 GND, P3 SDA (GPIO16), P4 SCL (GPIO15) |
| Charger TP4059 | status only on LED D2, battery voltage not on the ESP32 |
| microSD | SPI: SCK 7, MISO 6, MOSI 8, CS 10 (shared with the display) |
| Microphone (PDM) | CLK 1, DIN 2 (unused) |
| Speaker (I2S) | BCLK 5, WS 4, DOUT 3 |

All values live in `ThermoCam/src/config.h`. Module size: 56.05 × 44.5 × 18.6 mm; Elecrow
provides a STEP model in their repo.

## Troubleshooting

- **Touch is off:** adjust `TOUCH_FLIP_X` / `TOUCH_OFFSET_Y` in `ThermoCam/src/config.h`.
- **Image mirrored / upside down:** Menu → Image & Print → Mirror / Upside down.
- **Prints too dark or muddy:** raise gamma (1.3–1.6) or lower the density. Too light: raise
  the density (V5X only).
- **Printer not found:** close the phone app, switch the printer off and on, then
  *Find printer*. Connection attempts appear in the serial monitor.
- **Print stops / streaks:** lower the send rate in `ThermoCam/src/printer.cpp`
  (`writeStream(..., 15000)` for V5G, `6000` for V5X, bytes/s).
- **Paper slips (thick or sticker paper):** Print speed → *Slow* (more pulling force).
- **Phone page doesn't load:** scan the second QR code or type `http://192.168.4.1`. Android
  may ask "Wi-Fi has no internet – stay connected?" → yes. Still nothing: turn off mobile data
  briefly.
- **"Choose photo" does nothing:** the page is in the login mini window – close it and scan the
  second QR code.
- **SD card not detected:** format as FAT32 (cards up to 32 GB are safest), then Menu → SD card
  → *Check card*.
- **Viewfinder stutters:** Menu → Camera → **Camera clock** (8 / 10 / 16 / 20 MHz, default
  20). Higher = more frames per second (10 MHz ≈ 6 fps, 20 MHz ≈ 11 fps) and a faster start
  (first frame after 0.7 s at 20 MHz vs. 1.15 s at 10 MHz), but with fast bright-to-dark changes
  the camera driver may drop incomplete frames. Elecrow uses 10 MHz. The serial monitor logs
  where the time per frame goes every 5 s.
- **Camera turns on right after power-off:** it wakes when GPIO0 or GPIO44 was LOW for at least
  30 ms. An external button must switch to GND and must not pull to GND at rest.
- **Battery empty overnight:** usually the camera was switched on by accident in a bag and ran
  until empty; auto power-off (above) prevents that. Off, it draws well under 1 mA.
- **Display flickers / camera restarts over and over:** on battery, the battery is too weak to
  start. With USB plugged in the camera runs from USB (the battery only charges), so then the
  charger or cable can't deliver a steady supply – try another one. Either way the firmware gives
  up after three aborted starts and stays off (log: `Akku zu schwach`); click the AI button to try
  again.
- **Display stays dark after power-on:** holding the AI button (= BOOT) while plugging in USB
  or the battery starts the flash mode. Tap Reset.
- **Boot time:** the serial monitor prints `[boot] …` lines with milliseconds since start
  (display, camera, first viewfinder frame, Bluetooth, first photo).

## Project structure

```
ThermoCam/
  ThermoCam.ino   startup, task layout (setup/loop)
  partitions.csv  flash layout (6.25 MB app slots)
  src/
    config.h        pins and constants
    board.*         display (LovyanGFX), touch, IO expander, power
    camera.*        GC2145, crop/format, capture at print resolution
    imaging.*       tone curve, sharpening, dithering (platform-independent)
    protocol.*      V5G/V5X packets, CRC-8, signature (platform-independent)
    printer.*       BLE connection, detection, queue, sending (core 0)
    settings.*      settings in flash (NVS), migration of old versions
    sound.*         synthesized shutter sounds over I2S (core 0)
    storage.*       photos to microSD (core 0, background)
    ui.*            viewfinder, menus, printer list, QR screens
    web.*           Wi-Fi access point and web API (core 0, on demand)
    web_page.h      phone page (HTML/JS)
    dither_tables.h threshold matrices for Blue Noise and Halftone (generated)
hardware/         3D-printable enclosure (STL, 3MF, STEP), parts list, assembly
test/host/        PC tests and dithering demo
tools/            gen_dither_tables.py
flasher/          web flasher page (ESP Web Tools)
tools/make_flasher.sh  packs firmware + flasher page for GitHub Pages and releases
.github/workflows/     CI: tests, build, web flasher, releases
update.sh         git pull + build + flash + monitor
```

Code comments and serial log messages are still in German; translations are welcome.

## Ideas

- A 3D-printed case. Easiest path: keep the printer's own board (charging, BLE, motor and head
  driver) and only rearrange the mechanics – the firmware keeps working unchanged. Driving the
  print head directly from the ESP32 is possible but needs its own power electronics
  (7.4–8.4 V head supply, strobe timing by temperature).
- More printers – reports welcome.

## Credits

The printer protocol was reimplemented (no code copied) from the documentation and code of
these reverse-engineering projects and checked against their reference values in tests:

- [TiMini-Print](https://github.com/Dejniel/TiMini-Print) (Apache-2.0) – the most complete
  collection: Fun Print models, V5G/V5X, signature, flow control. Main source.
- [rbaron/catprinter](https://github.com/rbaron/catprinter) (MIT) – V5G commands, raster format.
- [NaitLee/Cat-Printer](https://github.com/NaitLee/Cat-Printer) – web/Python variant.
- [WerWolv: Thermal Printer BLE Protocol reverse engineering](https://werwolv.net/blog/cat_printer)
- [joepie91/cat-printer-protocol](https://codeberg.org/joepie91/cat-printer-protocol)
- [Elecrow AI Camera – GitHub](https://github.com/Elecrow-RD/AI_Camera_Development_Board_Vision_Sensor_Board_Powered_By_ESP32)
  and [wiki](https://www.elecrow.com/wiki/AI-Camera-Development-Board-Vision-Sensor-Board-Powered-By-ESP32.html)
  – pinout, display/touch setup, IO expander, STEP model.

Built with [LovyanGFX](https://github.com/lovyan03/LovyanGFX),
[NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino) and
[Arduino-ESP32](https://github.com/espressif/arduino-esp32).

## License

[MIT](LICENSE)
