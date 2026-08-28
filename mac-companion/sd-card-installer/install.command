#!/bin/bash
# Installs the Activity Monitor dashboard companion daemon on this Mac:
# copies activity_bridge.py into a per-user support folder, creates an
# isolated venv for it (psutil + pyserial), and registers a LaunchAgent
# so it starts automatically at login and restarts itself whenever this
# specific RP2350 board is plugged back in. Safe to re-run -- it just
# overwrites its own previous install.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
INSTALL_DIR="$HOME/Library/Application Support/ActMonBridge"
PLIST_LABEL="com.actmon-bridge.agent"
PLIST_PATH="$HOME/Library/LaunchAgents/${PLIST_LABEL}.plist"

echo "Activity Monitor dashboard companion -- installer"
echo "=================================================="
echo

if ! command -v python3 >/dev/null 2>&1; then
    echo "python3 wasn't found on this Mac. Install the Xcode Command Line"
    echo "Tools first (this only needs to be done once per Mac):"
    echo
    echo "    xcode-select --install"
    echo
    read -r -p "Press Return to close this window..."
    exit 1
fi

echo "Installing to: $INSTALL_DIR"
mkdir -p "$INSTALL_DIR"
cp "$SCRIPT_DIR/activity_bridge.py" "$INSTALL_DIR/activity_bridge.py"

if [ ! -d "$INSTALL_DIR/.venv" ]; then
    echo "Creating a Python virtual environment (one-time)..."
    python3 -m venv "$INSTALL_DIR/.venv"
fi

echo "Installing dependencies (psutil, pyserial)..."
"$INSTALL_DIR/.venv/bin/pip" install --quiet --upgrade pip
"$INSTALL_DIR/.venv/bin/pip" install --quiet psutil pyserial

echo "Setting up auto-start..."
mkdir -p "$HOME/Library/LaunchAgents"
cat > "$PLIST_PATH" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>${PLIST_LABEL}</string>

	<key>ProgramArguments</key>
	<array>
		<string>${INSTALL_DIR}/.venv/bin/python3</string>
		<string>${INSTALL_DIR}/activity_bridge.py</string>
	</array>

	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<true/>
	<key>ThrottleInterval</key>
	<integer>15</integer>

	<key>StandardOutPath</key>
	<string>${INSTALL_DIR}/bridge.log</string>
	<key>StandardErrorPath</key>
	<string>${INSTALL_DIR}/bridge.log</string>
</dict>
</plist>
PLIST

launchctl bootout "gui/$(id -u)/${PLIST_LABEL}" >/dev/null 2>&1 || true
launchctl bootstrap "gui/$(id -u)" "$PLIST_PATH"

echo
echo "Done. The companion daemon is now running, and will start"
echo "automatically every time you log in. It stays quiet until this"
echo "specific RP2350 dashboard board is plugged into this Mac."
echo
echo "Log file: ${INSTALL_DIR}/bridge.log"
echo
read -r -p "Press Return to close this window..."
