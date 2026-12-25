#!/bin/sh
# Install BAE for real, check it runs, remove it:  sudo sh tests/install_test.sh [<eta-bae .pkg>]
# With a .pkg, Installer puts BAE Player in Applications and its postinstall installs the rest; without,
# `make install` (after make all).
# For CI runners only: it ends with uninstall.sh, which deletes BAE's settings and DEVICE_ID, so on a
# Mac that already has BAE it refuses unless CI is set. Like ETA's tests/mac_install_test.sh. Checks:
# the parts are arm64, baed runs, Core Audio loads the driver and it attaches to baed,
# uninstall leaves nothing. SPDX-License-Identifier: MPL-2.0
set -u
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
SUPPORT="/Library/Application Support/BAE"
DRIVER=/Library/Audio/Plug-Ins/HAL/BAE.driver
LOG=/Library/Logs/BAE/baed.log
[ -e "$SUPPORT" ] && [ -z "${CI:-}" ] && { echo "BAE is installed here; this test would remove it (CI=1 to go ahead)"; exit 1; }
cd "$(dirname "$0")/.." || exit 1
fails=0
T_HOSTS=$(mktemp)
ok()   { echo "ok: $1"; }
fail() { echo "FAIL: $1"; fails=$((fails + 1)); }
wait_for() {   # wait_for <seconds> <command...>: true once the command succeeds
    n=$1; shift
    while [ "$n" -gt 0 ]; do "$@" >/dev/null 2>&1 && return 0; sleep 1; n=$((n - 1)); done
    return 1
}

if [ $# -gt 0 ]; then installer -pkg "$1" -target / || { echo "FAIL: installer"; exit 1; }
    if [ -x "/Applications/BAE Player.app/Contents/MacOS/BAE Player" ]; then ok "BAE Player in Applications"; else fail "no BAE Player in Applications"; fi
else make install || { echo "FAIL: make install"; exit 1; }; fi
for f in "$SUPPORT/baed" "$DRIVER/Contents/MacOS/BAE"; do
    a=$(lipo -archs "$f" 2>/dev/null)
    if [ "$a" = arm64 ]; then ok "$f is arm64"; else fail "$f is '$a'"; fi
done
own() { stat -f %Su:%Sp "$1"; }
if [ "$(own "$SUPPORT")" = root:drwxr-xr-x ] && [ "$(own "$SUPPORT/uninstall.sh")" = root:-rwxr-xr-x ] && [ "$(own "$SUPPORT/data")" = nobody:drwxr-xr-x ]; then ok "only data/ is nobody's"; else fail "owners: $(ls -la "$SUPPORT")"; fi
if wait_for 20 grep -q "baed: running" "$LOG"; then ok "baed runs"
else fail "baed didn't start within 20 s"; launchctl print system/com.etaaudio.baed | head -20; tail -20 "$LOG"; fi
# ponytail: no DEVICE_ID or sender check: a fresh install waits for BAE Player to choose the network.
# Something has to open Core Audio before it loads plug-ins.
if wait_for 30 sh -c 'system_profiler SPAudioDataType >/dev/null; pgrep -f "Core Audio Driver \(BAE.driver\)"'; then ok "Core Audio loaded the driver"
else fail "no Core Audio Driver (BAE.driver) within 30 s"; log show --last 2m --predicate 'process == "coreaudiod"' 2>/dev/null | grep -i BAE | tail -20; fi
if wait_for 10 grep -q "baed: driver attached" "$LOG"; then ok "the driver attached to baed"; else fail "the driver never attached to baed"; tail -20 "$LOG"; fi
if system_profiler SPAudioDataType 2>/dev/null | grep -q "BAE:"; then ok "BAE is a sound output"; else fail "no BAE output in Sound"; fi

# An update from a BAE Player that a browser downloaded, over parts that carry the mark too (0.3.0 left them so).
if [ $# -gt 0 ]; then
    app="/Applications/BAE Player.app" old=$(pgrep -x baed) mark="0083;00000000;Safari;"
    for f in "$app" "$SUPPORT/baed" /Library/LaunchDaemons/com.etaaudio.baed.plist "$DRIVER"; do xattr -wr com.apple.quarantine "$mark" "$f"; done
    # as 1.1.0 left it: everything nobody's, the saved files beside the program
    rm -rf "$SUPPORT/data"; echo 0123456789abcdef > "$SUPPORT/device_id"; chmod 600 "$SUPPORT/device_id"; chown nobody "$SUPPORT" "$SUPPORT/device_id"
    ln -s /etc/master.passwd "$SUPPORT/ir"; cp -p /etc/hosts "$T_HOSTS"; ln -s "$T_HOSTS" "$SUPPORT/state"
    if sh "$app/Contents/Resources/Install/install.sh" "$app/Contents/Resources/Install"; then ok "updated from a marked copy"; else fail "update from a marked copy"; fi
    if [ "$(cat "$SUPPORT/data/device_id")" = 0123456789abcdef ] && [ "$(own "$SUPPORT/data/device_id")" = nobody:-rw------- ] && [ "$(own "$SUPPORT")" = root:drwxr-xr-x ] && [ ! -e "$SUPPORT/data/ir" ] && [ "$(own "$T_HOSTS")" = root:-rw-r--r-- ]; then ok "the pairing came along, links gave nothing"; else fail "after 1.1.0: $(ls -la "$SUPPORT" "$SUPPORT/data")"; fi
    if wait_for 20 pgrep -x baed && [ "$(pgrep -x baed)" != "$old" ]; then ok "the new baed runs"; else fail "no new baed after an update from a marked copy"; fi
fi

sh "$SUPPORT/uninstall.sh" >/dev/null
left=""
for f in "$SUPPORT" "$DRIVER" "/Applications/BAE Player.app" /Library/Logs/BAE /Library/LaunchDaemons/com.etaaudio.baed.plist; do [ ! -e "$f" ] || left="$left $f"; done
if [ -z "$left" ]; then ok "uninstall removed everything"; else fail "uninstall left:$left"; fi
if launchctl print system/com.etaaudio.baed >/dev/null 2>&1; then fail "baed still loaded"; else ok "baed stopped"; fi

echo
if [ "$fails" = 0 ]; then echo "install_test: all passed"; else echo "install_test: $fails failed"; exit 1; fi
