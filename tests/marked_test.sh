#!/bin/sh
# install.sh with a BAE Player that a browser downloaded, into a temporary folder:  sh tests/marked_test.sh   (after make app)
# The installed parts carry no download mark, also over marked ones; a changed app installs nothing. No root, nothing is
# started: tests/install_test.sh does that. SPDX-License-Identifier: MPL-2.0
set -eu
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
app="$T/BAE Player.app" to="$T/to"
mark() { xattr -wr com.apple.quarantine "0083;00000000;Safari;" "$1"; }
parts() { for f in "Application Support/BAE/baed" "Application Support/BAE/build" "Application Support/BAE/uninstall.sh" LaunchDaemons/com.etaaudio.baed.plist Audio/Plug-Ins/HAL/BAE.driver; do "$@" "$to/Library/$f"; done; }
inst() { DESTDIR=$to sh "$app/Contents/Resources/Install/install.sh" "$app/Contents/Resources/Install"; }
die() { echo "FAIL: $1"; exit 1; }
cp -R "build/BAE Player.app" "$app"; mark "$app"
mkdir -p "$to/Library/Application Support/BAE"; S="$to/Library/Application Support/BAE"; echo keep > "$S/state"; echo id > "$S/device_id"; echo old > "$S/ir"; touch -t 202601010000 "$S/state" "$S/device_id" "$S/ir"
for how in "new" "over marked parts"; do
    inst || die "$how: install.sh"
    parts test -e || die "$how: a part is missing"
    ! parts xattr -r | grep quarantine || die "$how: an installed part carries the mark"
    codesign --verify "$to/Library/Application Support/BAE/baed" "$to/Library/Audio/Plug-Ins/HAL/BAE.driver" || die "$how: signature"
    echo "ok: $how"
    parts mark
done
xattr "$app" | grep -q quarantine || die "BAE Player lost its own mark"
# What baed saves: carried into data/ once, and left where 1.1.0 and before look for it.
is() { [ "$(cat "$S/$1" 2>/dev/null)" = "$2" ] || die "$3: $1"; }
for d in "" data/; do is "${d}state" keep "settings changed"; is "${d}device_id" id "pairing changed"; done
echo mine > "$S/data/state"; rm "$S/data/ir"; inst >/dev/null || die "update"
is data/state mine "an update put old settings back"; [ ! -e "$S/data/ir" ] || die "an update put a removed response back"
echo older > "$S/state"; touch -t 203001010000 "$S/state"; inst >/dev/null || die "back and forth"
is data/state older "settings saved by an older version were lost"
echo "ok: settings and pairing kept"
echo x >> "$app/Contents/Resources/Install/com.etaaudio.baed.plist"
before=$(find "$to" -type f -exec stat -f '%i %m %N' {} +)
if inst 2>/dev/null; then die "a changed app was installed"; fi
[ "$before" = "$(find "$to" -type f -exec stat -f '%i %m %N' {} +)" ] || die "a changed app touched the installed parts"
echo "marked_test: all passed"
