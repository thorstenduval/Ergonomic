# Ergonomic

An emulator for the **3Com Audrey**, the 2000-era kitchen "Internet appliance"
with a touchscreen, a row of front buttons and a rotary knob. Ergonomic runs the
Audrey's real firmware on a Mac: you see its screen, tap it with the mouse, type
on your keyboard, and give it internet through your Mac's connection.

It is a hobby project made for fun and preservation. It is not affiliated with
3Com or Palm.

## What you need

- A Mac running macOS 11 or newer (the app is built for Intel; on Apple Silicon
  it runs through Rosetta).
- **An Audrey firmware image.** It is a 32 MB flash dump, usually called
  `ergo.cf`. It is 3Com's software, so it is not included here. The
  [sowbug/audrey](https://github.com/sowbug/audrey) project documents the
  device and its images, and it was the source of truth for much of what
  Ergonomic does; start there.

## Getting started

1. Download `Ergonomic-1.0-macOS.zip` from the Releases page and unzip it.
2. Right-click `Ergonomic.app` and choose **Open** (the app is not notarized by
   Apple, so a plain double-click is blocked the first time).
3. When asked, pick your firmware image. Ergonomic remembers it.
4. Wait about 30 seconds for the Audrey to boot. It shows the "ergo" logo, then
   the setup guide.

Everything the Audrey saves (settings, calibration, email setup) lives in
`~/Library/Application Support/Ergonomic/`. To start over with a blank Audrey,
use **Audrey ▸ Factory Reset**.

## First-time setup

The Audrey walks you through a setup wizard. A few notes:

- **Calibration:** tap the centre of each target as it moves around the screen.
  After the fifth tap, tap **"tap here to save calibration"** within 10 seconds
  or it starts over.
- **Credit card, email, ISP details:** you can leave these blank or enter dummy
  values. The original online services no longer exist. Never enter real card
  details or passwords.
- **Date and time:** the Audrey treats the emulated clock as UTC, so the time
  may look off by your timezone. Just type the right time.
- **Get online:** choose broadband and **dynamic (DHCP)**. The emulator hands the
  Audrey an address automatically (10.0.2.15).

## Using it

| You want to… | Do this |
|---|---|
| Tap the screen | Click with the mouse; drag works too |
| Type | Use your keyboard (capitals, symbols, Cmd+C / Cmd+V work) |
| Press a front button | Click the button on the console picture |
| Scroll with the knob | Mouse wheel over the window |

Front buttons (checked against the real device's behaviour):
**Datebook**, **Browser**, **Address Book**, **Actions Palette** and **Mail**
work. **On/Off** and the **Channel Selector** knob do not do anything yet.

The **Audrey** menu has the rest:

- **USB Ethernet Adapter** – plug or unplug the network adapter. The Audrey
  shares your Mac's connection (it never sees your home network directly).
- **Insert / Eject CompactFlash Card Image…** – use a disk image file as the
  Audrey's CompactFlash card.
- **Save Screenshot…**, **Restart Audrey**, **Factory Reset…**,
  **Choose Firmware Image…**

A small light on the console shows when the emulator is working hard.

## What works, what doesn't

**Works:** booting the real firmware, the full display, touch and calibration,
keyboard, the front buttons listed above, USB Ethernet with internet access,
CompactFlash image socket.

**Not yet / unverified:** the On/Off and Channel Selector buttons, the modem,
sound, and long real-world use of the network (it has been tested with a test
client and during setup, not extensively with web pages).

## Building from source

You need Xcode's command line tools, `cmake`, `ninja` and
[Capstone](https://www.capstone-engine.org) (for example
`sudo port install capstone`; on Homebrew set `CAPSTONE=/opt/homebrew`).

    sh third_party/build_unicorn.sh   # downloads Unicorn 2.1.4 and applies our patches
    make app                          # builds dist/Ergonomic.app
    make dist                         # also zips it for release

The emulator relies on two patches to the Unicorn CPU library
(`third_party/unicorn-ergo*.patch`). The second one makes it about twice as
fast, which is what makes the Audrey comfortable to use.

There is also a command-line version for testing (`make ergo`), which can run
the firmware without a window, press buttons and take screenshots:

    ./ergo ergo.cf --seconds 100 --screenshot out.png
    ./ergo ergo.cf --seconds 170 --tap 320,240,95 --type 120 "hello"

## How it works (short version)

The CPU is a Geode GX1 (an x86 chip), run by the Unicorn engine. Around it are
hand-written models of the Audrey's hardware: interrupt controller, timer,
flash, graphics (including its 2D blitter), the touchscreen chip, the
infrared keyboard link, and USB with a 3Com Ethernet adapter. Network traffic
goes through a small built-in router (DHCP, DNS, TCP, UDP) to the Mac's own
connection. The code is in `src/`; `src/app_mac.m` is the window.

## Licence

GPL-2.0, see `LICENSE` (Ergonomic includes patches to Unicorn, which is GPL-2.0).
