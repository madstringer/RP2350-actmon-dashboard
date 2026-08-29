#!/usr/bin/env python3
"""Mac <-> RP2350 Activity Monitor dashboard bridge.

Polls system stats (CPU/RAM/disk usage, disk and network throughput, and
the process with the highest energy-impact score) every DEFAULT_INTERVAL_S
seconds and sends them as one line of text over USB CDC serial to the
actmon-dash firmware. Also listens for one-line "button pressed" messages
the board sends back and, in response, brings Activity Monitor to the
front on the matching tab.

See build_line() below for the full line protocol, and the comments on
DISK_USAGE_PATH, top_power_rows(), and switch_activity_monitor_tab() for
the design decisions behind each (why /System/Volumes/Data, why
`top -o power` instead of `powermetrics`, why `defaults write` instead
of AppleScript/System Events).
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import time
import traceback

import psutil
import serial
import serial.tools.list_ports

BAUD = 115200
DEFAULT_INTERVAL_S = 5.0

# VID/PID come from the Pico SDK's default USB descriptors (Raspberry
# Pi's vendor ID, actmon-dash's own product ID) and are enough on their
# own to find the board if it's the only Pico-family device plugged in.
#
# BOARD_SERIAL narrows that match to one specific chip, for setups with
# more than one RP2040/RP2350 board plugged in at once -- each chip's
# unique ID is exposed automatically as the USB iSerialNumber string
# (stable across reflashes, guaranteed unique per physical chip). Leave
# it unset to match on VID/PID alone; set the ACTMON_BOARD_SERIAL
# environment variable to your own board's ID to pin it to one device
# (find it with `picotool info -a` while the board is in BOOTSEL mode,
# or by inspecting p.serial_number from serial.tools.list_ports while
# it's running this firmware).
BOARD_VID = 0x2E8A
BOARD_PID = 0x0009
BOARD_SERIAL = os.environ.get("ACTMON_BOARD_SERIAL")

# Modern macOS (Catalina+) splits "/" into a small, mostly-read-only
# sealed System volume and a separate Data volume that holds everything
# else -- `psutil.disk_usage("/")` reports usage against the sealed
# System volume alone, which reads as ~2-3% full on a normal Mac and has
# nothing to do with how full the disk actually is. The Data volume
# reports usage against the *shared container's* total capacity, which
# matches what Finder / About This Mac / Activity Monitor's Storage tab
# actually show.
DISK_USAGE_PATH = "/System/Volumes/Data"

# Activity Monitor's tab order, from its own preferences domain (see
# switch_activity_monitor_tab). Both disk buttons land on the same tab
# since Activity Monitor doesn't split disk capacity from disk I/O the
# way this dashboard does.
TAB_INDEX = {
    "CPU": 0,
    "RAM": 1,
    "ENERGY": 2,
    "DISK": 3,
    "DISKIO": 3,
    "NET": 4,
    "MEMPRESSURE": 1,  # same tab as RAM -- Activity Monitor doesn't split these
}

# Bit positions in the "alertbits" protocol field -- must match the
# firmware's wedge enum order exactly (ui_dashboard.c's W_* values),
# since the board applies bit i directly to wedge i with no name lookup.
ALERT_BIT_CPU = 0
ALERT_BIT_RAM = 1
ALERT_BIT_MEMPRESSURE = 2
ALERT_BIT_DISK = 3
ALERT_BIT_DISKIO = 4
ALERT_BIT_NET = 5
ALERT_BIT_ENERGY = 6

# Alert thresholds, in the same raw units the values are computed in
# (percent, bytes/sec, top's power score) -- checked before formatting
# to the display strings the board actually shows.
THRESH_CPU_PCT = 75
THRESH_RAM_PCT = 75
THRESH_MEMPRESSURE_PCT = 50
THRESH_DISK_PCT = 85
THRESH_DISKIO_BPS = 30 * 1024 * 1024      # 30 MB/s
THRESH_NET_BPS = 100_000 * 1024           # 100,000 KB/s
THRESH_ENERGY_SCORE = 50


def log(msg):
    print(f"[activity-bridge] {msg}", file=sys.stderr, flush=True)


def find_port():
    """Returns this board's serial device path, or None.

    Matches on BOARD_VID/BOARD_PID, not just "any usbmodem" -- a plain
    glob could just as easily pick an unrelated device. Also requires an
    exact BOARD_SERIAL match when one is configured (see its comment
    above), for setups with more than one matching board plugged in.
    """
    for p in serial.tools.list_ports.comports():
        if p.vid != BOARD_VID or p.pid != BOARD_PID:
            continue
        if BOARD_SERIAL and p.serial_number != BOARD_SERIAL:
            continue
        return p.device
    return None


def human_rate(bytes_per_sec):
    """Compact human-readable byte rate, e.g. "12.3MB/s", "850KB/s", "0B/s".

    Matches the actmon-dash firmware's SL_FIELD_MAX (20 bytes) with
    plenty of room -- this never exceeds ~9 characters.
    """
    for factor, suffix in ((1024 ** 3, "GB/s"), (1024 ** 2, "MB/s"), (1024, "KB/s")):
        if bytes_per_sec >= factor:
            return f"{bytes_per_sec / factor:.1f}{suffix}"
    return f"{int(bytes_per_sec)}B/s"


def top_power_rows():
    """Runs `top -o power` and returns (pid, command, power) rows, highest first.

    Two samples (-l 2) are taken and only the second is used: a single
    sample's POWER column is dominated by transient one-time costs (e.g.
    top's own startup), which reliably makes `top` itself look like the
    top energy consumer on an otherwise-idle machine. This needs no sudo
    -- true Energy Impact (as Activity Monitor computes it) requires
    `powermetrics`, which does, and this daemon is meant to run
    unattended.

    -n 2 (not 15): top_energy_app() below only ever uses the highest
    non-"top" row, and at most one row can be `top` itself (this is the
    only invocation of it running), so two rows are always enough --
    fewer rows means less formatting work for `top` and less parsing here.
    """
    out = subprocess.run(
        ["top", "-l", "2", "-s", "1", "-o", "power", "-n", "2",
         "-stats", "pid,command,power"],
        capture_output=True, text=True, timeout=10,
    ).stdout

    blocks = [b for b in out.split("\n\n") if b.strip()]
    if not blocks:
        return []
    lines = blocks[-1].splitlines()

    try:
        start = next(i for i, l in enumerate(lines) if l.strip().startswith("PID"))
    except StopIteration:
        return []

    rows = []
    for line in lines[start + 1:]:
        parts = line.split()
        if len(parts) < 3:
            continue
        pid_str, power_str = parts[0], parts[-1]
        command = " ".join(parts[1:-1])
        try:
            rows.append((int(pid_str), command, float(power_str)))
        except ValueError:
            continue
    rows.sort(key=lambda r: r[2], reverse=True)
    return rows


def top_energy_app():
    """Returns (app_name, energy_score_str) for the highest-power process.

    Excludes `top` itself (see top_power_rows). Prefers psutil's clean
    process name over top's COMMAND column, which truncates to a fixed
    width (e.g. "Discord Helper (").
    """
    rows = [r for r in top_power_rows() if r[1].lower() != "top"]
    if not rows:
        return "—", "0.0"  # em dash

    pid, command, power = rows[0]
    name = command
    try:
        name = psutil.Process(pid).name()
    except (psutil.NoSuchProcess, psutil.AccessDenied):
        pass

    # Defensive: the wire format uses '|' as a field separator and '\n'
    # as the line terminator -- neither should ever appear in a process
    # name, but don't trust that.
    name = name.replace("|", "/").replace("\n", " ").strip()
    if len(name) > 18:
        name = name[:17] + "…"  # ellipsis

    return name, f"{power:.1f}"


def mem_pressure_val():
    """Returns the system memory-pressure percentage as an int, e.g. 8.

    `memory_pressure -Q` (a few ms, no sudo) reports the inverse --
    system-wide *free* memory percentage -- so this subtracts it from
    100 to get a number that behaves like every other percentage tile
    here: higher means more strained, not more free.
    """
    try:
        out = subprocess.run(["memory_pressure", "-Q"], capture_output=True, text=True, timeout=5).stdout
        m = re.search(r"free percentage:\s*(\d+)%", out)
        if m:
            return 100 - int(m.group(1))
    except Exception:
        pass
    return 0


class StatsSource:
    """Tracks the previous disk/network counters to compute per-second rates."""

    def __init__(self):
        psutil.cpu_percent(interval=None)  # first call always returns 0/garbage; prime it
        self._disk_prev = psutil.disk_io_counters()
        self._net_prev = psutil.net_io_counters()
        self._t_prev = time.monotonic()

    def sample(self):
        now = time.monotonic()
        dt = max(now - self._t_prev, 1e-3)

        disk_now = psutil.disk_io_counters()
        net_now = psutil.net_io_counters()

        dread = (disk_now.read_bytes - self._disk_prev.read_bytes) / dt
        dwrite = (disk_now.write_bytes - self._disk_prev.write_bytes) / dt
        nread = (net_now.bytes_recv - self._net_prev.bytes_recv) / dt
        nwrite = (net_now.bytes_sent - self._net_prev.bytes_sent) / dt

        self._disk_prev, self._net_prev, self._t_prev = disk_now, net_now, now

        # top_energy_app() is the expensive part of a sample -- dominated by
        # the `top` subprocess (~1-2s) -- so it's kicked off on its own
        # thread first; the psutil/memory_pressure calls below (a few tens
        # of ms combined) then run during that same window instead of
        # waiting for it to finish first.
        with concurrent.futures.ThreadPoolExecutor(max_workers=1) as executor:
            energy_future = executor.submit(top_energy_app)

            cpu_val = psutil.cpu_percent(interval=None)
            ram_val = psutil.virtual_memory().percent
            disk_val = psutil.disk_usage(DISK_USAGE_PATH).percent
            mempressure_val = mem_pressure_val()

            app, energy = energy_future.result()
        energy_val = float(energy)

        alert_bits = 0
        if cpu_val >= THRESH_CPU_PCT:
            alert_bits |= 1 << ALERT_BIT_CPU
        if ram_val >= THRESH_RAM_PCT:
            alert_bits |= 1 << ALERT_BIT_RAM
        if mempressure_val >= THRESH_MEMPRESSURE_PCT:
            alert_bits |= 1 << ALERT_BIT_MEMPRESSURE
        if disk_val >= THRESH_DISK_PCT:
            alert_bits |= 1 << ALERT_BIT_DISK
        if dread >= THRESH_DISKIO_BPS or dwrite >= THRESH_DISKIO_BPS:
            alert_bits |= 1 << ALERT_BIT_DISKIO
        if nread >= THRESH_NET_BPS or nwrite >= THRESH_NET_BPS:
            alert_bits |= 1 << ALERT_BIT_NET
        if energy_val >= THRESH_ENERGY_SCORE:
            alert_bits |= 1 << ALERT_BIT_ENERGY

        return {
            "cpu": f"{cpu_val:.0f}",
            "ram": f"{ram_val:.0f}",
            "disk": f"{disk_val:.0f}",
            "dread": human_rate(dread),
            "dwrite": human_rate(dwrite),
            "nread": human_rate(nread),
            "nwrite": human_rate(nwrite),
            "app": app,
            "energy": energy,
            "mempressure": str(mempressure_val),
            "alertbits": str(alert_bits),
        }


def build_line(s):
    fields = [s["cpu"], s["ram"], s["disk"], s["dread"], s["dwrite"],
              s["nread"], s["nwrite"], s["app"], s["energy"], s["mempressure"],
              s["alertbits"]]
    return "S|" + "|".join(fields) + "\n"


def switch_activity_monitor_tab(tab_index):
    """Brings Activity Monitor to the front, open on the given tab.

    Deliberately does NOT use AppleScript "System Events" UI scripting
    (clicking the View menu or the tab bar) -- that requires Accessibility
    permission (System Settings -> Privacy & Security -> Accessibility)
    for whatever process runs this script, a permission prompt this
    unattended daemon can't answer itself.

    Instead: Activity Monitor persists which tab was last shown in its
    own preferences domain (`defaults read com.apple.ActivityMonitor
    SelectedTab`) and restores it at launch. So: quit it if running (a
    plain `tell application ... to quit` implicitly launches an app that
    isn't running yet, so this is guarded), set the preference, then
    relaunch. The visible effect is the same as clicking the tab, just
    via a brief quit/relaunch instead of an in-place switch.
    """
    # Every call below is bounded by a timeout: this runs inline on run()'s
    # single thread, which also owns the serial link to the board -- an
    # unbounded subprocess call here would stall stats/board I/O for as
    # long as it hangs, and since the process itself would never exit,
    # launchd's KeepAlive (this daemon's whole crash-recovery model, see
    # main()'s comment below) would never get a chance to restart it.
    try:
        subprocess.run(
            ["osascript", "-e",
             'if application "Activity Monitor" is running then '
             'tell application "Activity Monitor" to quit'],
            capture_output=True, timeout=5,
        )
        time.sleep(0.4)
        subprocess.run(
            ["defaults", "write", "com.apple.ActivityMonitor", "SelectedTab", "-int", str(tab_index)],
            check=True, capture_output=True, timeout=5,
        )
        subprocess.run(["open", "-a", "Activity Monitor"], check=True, capture_output=True, timeout=5)
    except subprocess.TimeoutExpired as e:
        log(f"timed out switching Activity Monitor tab: {e}")
    except subprocess.CalledProcessError as e:
        log(f"failed to switch Activity Monitor tab: {e}")


def handle_incoming_line(line):
    line = line.strip()
    if not line or not line.startswith("B|"):
        return
    code = line[2:].strip()
    tab = TAB_INDEX.get(code)
    if tab is None:
        log(f"unknown button code from board: {code!r}")
        return
    log(f"{code} pressed -> Activity Monitor tab {tab}")
    switch_activity_monitor_tab(tab)


def run(port, interval_s):
    log(f"connecting to {port} @ {BAUD}")
    ser = serial.Serial(port, BAUD, timeout=0)
    stats = StatsSource()

    last_send = 0.0
    rx_buf = b""

    while True:
        now = time.monotonic()

        try:
            chunk = ser.read(4096)
        except (serial.SerialException, OSError) as e:
            log(f"serial read error: {e} -- board disconnected, shutting down")
            sys.exit(1)

        if chunk:
            rx_buf += chunk
            while b"\n" in rx_buf:
                raw_line, rx_buf = rx_buf.split(b"\n", 1)
                try:
                    handle_incoming_line(raw_line.decode("utf-8", "replace"))
                except Exception:
                    traceback.print_exc()

        if now - last_send >= interval_s:
            last_send = now
            try:
                ser.write(build_line(stats.sample()).encode("ascii", "replace"))
            except (serial.SerialException, OSError) as e:
                log(f"serial write error: {e} -- board disconnected, shutting down")
                sys.exit(1)
            except Exception:
                traceback.print_exc()

        time.sleep(0.02)


def main():
    # This process exits (rather than looping/retrying internally)
    # both here and in run()'s serial-error handlers whenever this
    # specific board isn't reachable. That's deliberate, not a missing
    # retry loop: under the LaunchAgent the installer generates (see
    # sd-card-installer/install.command), launchd's KeepAlive relaunches
    # it after a short throttle delay, which naturally reconnects once
    # the board reappears without this process spinning or holding a
    # stale handle to a port that no longer exists in the meantime. Run
    # manually (not via launchd), the effect is just a clean exit.
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Serial device (default: auto-detect the board)")
    parser.add_argument("--interval", type=float, default=DEFAULT_INTERVAL_S,
                         help=f"Seconds between stats updates (default: {DEFAULT_INTERVAL_S})")
    args = parser.parse_args()

    port = args.port or find_port()
    if not port:
        log("board not found -- plug it in, or pass --port explicitly")
        sys.exit(1)

    try:
        run(port, args.interval)
    except KeyboardInterrupt:
        log("stopped")


if __name__ == "__main__":
    main()
