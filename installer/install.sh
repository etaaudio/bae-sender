#!/bin/sh
# Install or update BAE's system parts from a folder that holds them: the BAE driver, baed and its
# launchd job, and uninstall.sh. BAE Player carries that folder (Contents/Resources/Install) and runs
# this with an administrator's password on first launch or after an update; the .pkg's postinstall
# and `sudo make install` run it too. SPDX-License-Identifier: MPL-2.0
#   sudo sh install.sh "<folder>"          DESTDIR=<dir> only puts the files there: no root, nothing started (tests)
set -eu
src=${1:?usage: sudo sh install.sh <folder with BAE.driver, baed, com.etaaudio.baed.plist, uninstall.sh>}
D=${DESTDIR:-}
[ -n "$D" ] || [ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
SUPPORT="$D/Library/Application Support/BAE"
DATA=$SUPPORT/data
PLIST=$D/Library/LaunchDaemons/com.etaaudio.baed.plist
DRIVER=$D/Library/Audio/Plug-Ins/HAL/BAE.driver
for f in BAE.driver baed com.etaaudio.baed.plist uninstall.sh build; do [ -e "$src/$f" ] || { echo "missing $src/$f"; exit 1; }; done
# The parts must be the ones BAE Player was sealed with. Checked before the old service is stopped.
app=${src%/Contents/Resources/Install}
codesign --verify "$app" 2>/dev/null || { echo "BAE Player is damaged or was changed, so nothing was installed. Download BAE Sender again." >&2; exit 1; }

# 1. Stop baed, and wait: bootout returns before the job is gone.
[ -n "$D" ] || launchctl bootout system/com.etaaudio.baed 2>/dev/null || true
[ -n "$D" ] || for _ in 1 2 3 4 5 6 7 8 9 10; do launchctl print system/com.etaaudio.baed >/dev/null 2>&1 || break; sleep 0.5; done

# 2. The parts. What baed saves (settings, DEVICE_ID) stays, in a folder of its own that is nobody's, as baed runs.
# The rest is root's: root runs uninstall.sh from here. Up to 1.1.0 it was all nobody's, so first of all that ends.
# macOS marks what a browser downloads (com.apple.quarantine), cp copies the mark, and launchd refuses a marked
# job. By now macOS has had the user allow BAE Player, an administrator has agreed to this, and the seal is
# checked: so the mark comes off these installed copies, and only these. BAE Player keeps its own.
# The old copies go first: cp onto a marked file keeps that file's mark.
mkdir -p "$SUPPORT" "${PLIST%/*}" "${DRIVER%/*}"
[ -n "$D" ] || { chown -h root:wheel "$SUPPORT"; chmod 755 "$SUPPORT"; }
new=
if [ -L "$DATA" ] || [ ! -d "$DATA" ]; then rm -f "$DATA"; mkdir "$DATA"; new=1; fi
as_nobody=
[ -n "$D" ] || { chown -h nobody:wheel "$DATA"; chmod 755 "$DATA"; as_nobody="sudo -u nobody"; }
# Copied once, so going back to 1.1.0 or before finds them; and all again if that version has saved since. As
# nobody: a link among them gives nothing nobody couldn't read.
if [ -n "$new" ] || [ "$SUPPORT/state" -nt "$DATA/state" ]; then
    for f in state state-0.3.5 ir device_id group known cycle_us dsd sender_mode auto_switch; do
        $as_nobody rm -f "$DATA/$f"
        [ ! -f "$SUPPORT/$f" ] || $as_nobody cp -p "$SUPPORT/$f" "$DATA/$f" || echo "not carried over: $f" >&2
    done
fi
rm -rf "$SUPPORT/baed" "$SUPPORT/uninstall.sh" "$SUPPORT/build" "$PLIST" "$DRIVER"
cp "$src/baed" "$src/uninstall.sh" "$src/build" "$SUPPORT/"
cp "$src/com.etaaudio.baed.plist" "$PLIST"
cp -R "$src/BAE.driver" "$DRIVER"
xattr -dr com.apple.quarantine "$SUPPORT/baed" "$SUPPORT/uninstall.sh" "$SUPPORT/build" "$PLIST" "$DRIVER"
[ -z "$D" ] || exit 0

# 3. Owners: the program by root; logs by nobody, as baed runs.
chown root:wheel "$SUPPORT/baed" "$SUPPORT/uninstall.sh" "$PLIST"
chmod 755 "$SUPPORT/baed" "$SUPPORT/uninstall.sh"
chmod 644 "$PLIST"
install -d -o nobody -g wheel -m 0755 /Library/Logs/BAE
chown -R root:wheel "$DRIVER"
find "$DRIVER" -type d -exec chmod 755 {} +
find "$DRIVER" -type f -exec chmod 644 {} +
find "$DRIVER/Contents/MacOS" -type f -exec chmod 755 {} +

# 4. Core Audio first, so no driver from before attaches to the new baed; the new one attaches within 1 s.
killall coreaudiod 2>/dev/null || true
launchctl bootstrap system "$PLIST" || {
    echo "BAE's files are in place, but macOS didn't start its background service. Restart the Mac. If BAE Player still says the service isn't running, install the .pkg from github.com/etaaudio/bae-sender/releases." >&2; exit 1; }
echo "ok: BAE installed. Choose \"BAE\" in Sound settings; open BAE Player for its settings."
