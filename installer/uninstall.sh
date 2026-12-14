#!/bin/sh
# Remove eta-bae from this Mac:  sudo sh "/Library/Application Support/BAE/uninstall.sh" [<BAE Player.app>]
# Removes baed, the BAE driver, BAE's settings and DEVICE_ID (the receiver then needs pairing again
# if it's put back), and BAE Player: the one named, else the one in Applications. ETA is left as it
# is. BAE Player's "Uninstall BAE…" runs this. SPDX-License-Identifier: MPL-2.0
set -eu
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
app=${1:-"/Applications/BAE Player.app"}
case $app in *.app) ;; *) echo "not an app: $app"; exit 1 ;; esac
launchctl bootout system/com.etaaudio.baed 2>/dev/null || true
rm -rf "/Library/Application Support/BAE" /Library/Audio/Plug-Ins/HAL/BAE.driver /Library/Logs/BAE "$app"
rm -f /Library/LaunchDaemons/com.etaaudio.baed.plist
pkgutil --forget com.etaaudio.bae.pkg >/dev/null 2>&1 || true
killall coreaudiod 2>/dev/null || true
echo "removed eta-bae (baed, driver, BAE Player, settings)"
