#!/bin/sh
# Install or update BAE's system parts from a folder that holds them: the BAE driver, baed and its
# launchd job, and uninstall.sh. BAE Player carries that folder (Contents/Resources/Install) and runs
# this with an administrator's password on first launch or after an update; the .pkg's postinstall
# and `sudo make install` run it too. SPDX-License-Identifier: MPL-2.0
#   sudo sh install.sh "<folder>"
set -eu
src=${1:?usage: sudo sh install.sh <folder with BAE.driver, baed, com.etaaudio.baed.plist, uninstall.sh>}
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
SUPPORT="/Library/Application Support/BAE"
PLIST=/Library/LaunchDaemons/com.etaaudio.baed.plist
DRIVER=/Library/Audio/Plug-Ins/HAL/BAE.driver
for f in BAE.driver baed com.etaaudio.baed.plist uninstall.sh build; do [ -e "$src/$f" ] || { echo "missing $src/$f"; exit 1; }; done

# 1. Stop baed, and wait: bootout returns before the job is gone.
launchctl bootout system/com.etaaudio.baed 2>/dev/null || true
for _ in 1 2 3 4 5 6 7 8 9 10; do launchctl print system/com.etaaudio.baed >/dev/null 2>&1 || break; sleep 0.5; done

# 2. The parts. State (settings, DEVICE_ID) stays: kept across updates.
mkdir -p "$SUPPORT"
cp "$src/baed" "$src/uninstall.sh" "$src/build" "$SUPPORT/"
cp "$src/com.etaaudio.baed.plist" "$PLIST"
rm -rf "$DRIVER"
cp -R "$src/BAE.driver" "$DRIVER"

# 3. Owners: the program by root; state and logs by nobody, as baed runs.
chown root:wheel "$SUPPORT/baed" "$SUPPORT/uninstall.sh" "$PLIST"
chmod 755 "$SUPPORT/baed" "$SUPPORT/uninstall.sh"
chmod 644 "$PLIST"
chown nobody "$SUPPORT"
[ ! -e "$SUPPORT/state" ] || chown nobody "$SUPPORT/state"
[ ! -e "$SUPPORT/device_id" ] || chown nobody "$SUPPORT/device_id"
install -d -o nobody -g wheel -m 0755 /Library/Logs/BAE
chown -R root:wheel "$DRIVER"
find "$DRIVER" -type d -exec chmod 755 {} +
find "$DRIVER" -type f -exec chmod 644 {} +
find "$DRIVER/Contents/MacOS" -type f -exec chmod 755 {} +

# 4. Core Audio first, so no driver from before attaches to the new baed; the new one attaches within 1 s.
killall coreaudiod 2>/dev/null || true
launchctl bootstrap system "$PLIST"
echo "ok: BAE installed. Choose \"BAE\" in Sound settings; open BAE Player for its settings."
