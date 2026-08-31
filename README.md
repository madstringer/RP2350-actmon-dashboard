# RP2350 Activity Monitor Dashboard

Turns a [Waveshare RP2350 Touch AMOLED-1.75](https://www.waveshare.com/rp2350-touch-amoled-1.75.htm)
(466x466 round touchscreen, CO5300 display driver, CST9217 touch
controller) into a real-time Mac Activity Monitor dashboard — CPU, RAM,
memory pressure, disk usage, disk I/O, network throughput, and the
highest-energy-impact app, all on one glanceable round display.

## What it does

The board renders seven pie-wedge tiles covering the full circular
display, each showing one live stat with a rotated title near the rim.
Tapping a wedge brings Activity Monitor to the front on the matching tab
(CPU/Memory/Disk/Network/Energy). A ring around the edge continuously
cycles color while data is flowing, flashes green on a tap, flashes white
on every stats update, and turns solid red (with the crossed wedge
flashing too) when a metric crosses its alert threshold.

All of this is driven by a small companion program running on the Mac —
the board has no idea what CPU load or network throughput actually are;
it just renders whatever numbers arrive over its USB serial link.

## Demo

![Activity monitor dashboard](media/sysmon.jpg)

🎥 [Watch the demo video](https://github.com/madstringer/RP2350-actmon-dashboard/releases/download/demo-video-v1/SysMon.Video.MOV)

## How it's put together

```
rp2350-actmon-dashboard/
├── actmon-dash/       Firmware (C, Pico SDK 2.x, LVGL, TinyUSB)
└── mac-companion/     macOS companion daemon (Python)
```

**Firmware** (`actmon-dash/`) runs on the RP2350 itself. It draws the UI
with [LVGL](https://lvgl.io/), reads touch input, and talks to the Mac
over a hand-rolled composite USB device exposing three things at once:

- A **CDC serial port** carrying the stats/button-press protocol (see
  `serial_link.c`)
- A **USB Mass Storage** interface that presents the board's onboard
  microSD card as a read-only drive, so the Mac companion installer
  travels with the board itself — plug it into any Mac and the installer
  is right there, no separate file transfer needed (see `msc_disk.c`,
  `lib/SDCard/sd_diskio.c`)
- A **vendor reset interface** so `picotool` (or a plain 1200-baud touch
  on the serial port) can reboot the board into BOOTSEL mode over USB,
  without needing to hold the physical button for every firmware update
  (see `usb/usb_descriptors.c`)

**Companion daemon** (`mac-companion/activity_bridge.py`) runs on the
Mac. It polls system stats via `psutil` (plus `top -o power` for energy
impact and `memory_pressure` for memory pressure), sends them to the
board over serial, and listens for button-press messages to switch
Activity Monitor's visible tab — using `defaults write` + a quit/relaunch
instead of AppleScript UI scripting, so it never needs Accessibility
permissions.

## Building and flashing the firmware

Requires the [Pico SDK](https://github.com/raspberrypi/pico-sdk) (2.x),
an `arm-none-eabi` toolchain, CMake, Ninja, and
[picotool](https://github.com/raspberrypi/picotool).

```bash
cd actmon-dash
export PICO_SDK_PATH=/path/to/pico-sdk
cmake -G Ninja -B build -S .
cmake --build build
```

Put the board in BOOTSEL mode (hold the BOOTSEL button while plugging in
the USB-C cable) and flash:

```bash
picotool load build/actmon_dash.uf2 -f
picotool reboot
```

After the first flash, the board's vendor reset interface means future
updates don't need the physical button — `picotool reboot -f -u` will
put it back in BOOTSEL mode over USB on its own.

## Setting up the Mac companion

**Option A — from the board itself.** Once flashed, the board's microSD
card mounts as a USB drive containing an installer. Open it and run
`install.command` (right-click → Open the first time, since it's an
unsigned script). It sets up an isolated Python environment, installs
its two dependencies (`psutil`, `pyserial`), and registers a
`launchd` LaunchAgent so the companion starts automatically at login and
only runs while a matching board is connected.

**Option B — manually**, from this repo:

```bash
cd mac-companion
python3 -m venv .venv
.venv/bin/pip install psutil pyserial
.venv/bin/python3 activity_bridge.py
```

### Configuration

- `--port <device>` — skip auto-detection and use a specific serial
  device.
- `--interval <seconds>` — how often to poll and send stats (default:
  5.0). Each poll shells out to `top` for the energy-impact stat, so
  very short intervals mean near-continuous `top` invocations.
- `ACTMON_BOARD_SERIAL` (environment variable) — pins matching to one
  specific board's chip ID, for setups with more than one RP2350 plugged
  in at once. Find a board's ID with `picotool info -a` while it's in
  BOOTSEL mode, or by inspecting `serial_number` from
  `serial.tools.list_ports` while it's running this firmware. Without
  it, the companion matches any board presenting the same USB
  vendor/product ID.

## Protocol

The board and companion talk a simple, one-line-per-message text
protocol over the CDC serial port:

```
S|<cpu>|<ram>|<disk>|<dread>|<dwrite>|<nread>|<nwrite>|<app>|<energy>|<mempressure>|<alertbits>
B|<BUTTON_CODE>
```

`S|...` lines flow from the Mac to the board with the current stats;
`B|...` lines flow from the board to the Mac when a wedge is tapped. See
`serial_link.c` (firmware side) and `build_line()`/`handle_incoming_line()`
in `activity_bridge.py` (Mac side) for the exact field layout.

## License

[MIT](LICENSE)
