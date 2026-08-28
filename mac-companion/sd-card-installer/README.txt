Activity Monitor Dashboard -- Mac Companion
============================================

This is the Mac-side half of the RP2350 Activity Monitor dashboard board
you found this file on. The board's touchscreen only displays numbers
and detects taps -- everything it shows (CPU/RAM/disk/network stats,
which app is using the most energy) comes from this small background
program running on a Mac, which reads your system stats and sends them
to the board over its USB-C cable.

To use this board on a new Mac, run the installer once:

    1. Double-click install.command (in this same folder).
       - If macOS blocks it as "unidentified developer": right-click
         (or Control-click) install.command instead and choose "Open"
         -- that only needs to happen the first time.
    2. A Terminal window opens and does everything automatically: sets
       up an isolated Python environment, installs its two small
       dependencies (psutil, pyserial), and registers it to start
       automatically at login.
    3. Plug the board in (if it isn't already). The dashboard should
       start updating within a couple of seconds.

The installer only needs to run once per Mac. After that, this
companion starts automatically every time you log in, and only does
anything while a board like this one is connected -- it won't interfere
with anything else on your Mac. If you have more than one of these
boards and want to pin this Mac to one specific one, set the
ACTMON_BOARD_SERIAL environment variable to that board's chip ID (see
the comment above BOARD_SERIAL in activity_bridge.py for how to find it).

Requires: macOS with python3 available (the installer will tell you if
it's missing, and how to get it via the free Xcode Command Line Tools --
no App Store account or restart needed).
