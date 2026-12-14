#!/bin/sh
# Remove eta-bae from this Mac: sudo sh "/Library/Application Support/BAE/uninstall.sh"
# Removes baed, the BAE driver, BAE Player and BAE's settings and DEVICE_ID (the receiver then
# needs pairing again if it's put back). ETA is left as it is. SPDX-License-Identifier: MPL-2.0
set -eu
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
launchctl bootout system/com.etaaudio.baed 2>/dev/null || true
rm -rf "/Library/Application Support/BAE" /Library/Audio/Plug-Ins/HAL/BAE.driver /Library/Logs/BAE "/Applications/BAE Player.app"
rm -f /Library/LaunchDaemons/com.etaaudio.baed.plist
pkgutil --forget com.etaaudio.bae.pkg >/dev/null 2>&1 || true
killall coreaudiod 2>/dev/null || true
echo "removed eta-bae (baed, driver, BAE Player, settings)"
