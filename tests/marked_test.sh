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
mkdir -p "$to/Library/Application Support/BAE"; echo keep > "$to/Library/Application Support/BAE/state"
for how in "new" "over marked parts"; do
    inst || die "$how: install.sh"
    parts test -e || die "$how: a part is missing"
    ! parts xattr -r | grep quarantine || die "$how: an installed part carries the mark"
    codesign --verify "$to/Library/Application Support/BAE/baed" "$to/Library/Audio/Plug-Ins/HAL/BAE.driver" || die "$how: signature"
    echo "ok: $how"
    parts mark
done
xattr "$app" | grep -q quarantine || die "BAE Player lost its own mark"
[ "$(cat "$to/Library/Application Support/BAE/state")" = keep ] || die "settings changed"
echo x >> "$app/Contents/Resources/Install/com.etaaudio.baed.plist"
before=$(find "$to" -type f -exec stat -f '%i %m %N' {} +)
if inst 2>/dev/null; then die "a changed app was installed"; fi
[ "$before" = "$(find "$to" -type f -exec stat -f '%i %m %N' {} +)" ] || die "a changed app touched the installed parts"
echo "marked_test: all passed"
