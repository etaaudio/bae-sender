#!/bin/sh
# Build eta-bae's downloads:  sh packaging/macos-dmg.sh [outdir]
#   eta-bae-<v>-macOS.dmg: drag BAE Player to Applications; on first launch it installs the BAE driver,
#     baed and its launchd job itself (installer/install.sh, with an administrator's password).
#   eta-bae-<v>-macOS.pkg: the same app, put in Applications by Installer, whose postinstall runs the
#     same install.sh: for people who prefer an installer, or installing without opening the app.
# Apple Silicon, macOS 14.2 and later, like the build. Ad-hoc signed, not notarized: macOS asks you to
# allow it (System Settings > Privacy & Security > Open Anyway). The .pkg is modelled on ETA's.
# TODO(release): with an Apple Developer ID, sign with productsign and notarize (pkg and dmg).
# SPDX-License-Identifier: MPL-2.0
set -eu
cd "$(dirname "$0")/.."
ver=$(cat VERSION)
out=$(mkdir -p "${1:-dist}" && cd "${1:-dist}" && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
r="$stage/root"
name=eta-bae-$ver-macOS

make app >/dev/null   # BAE Player, carrying the driver, baed and the scripts
if LC_ALL=C grep -rqaF "$HOME/" "build/BAE Player.app"; then echo "BAE Player.app holds paths from $HOME: not packaging it" >&2; exit 1; fi
drv=$(plutil -extract CFBundleShortVersionString raw "build/BAE Player.app/Contents/Resources/Install/BAE.driver/Contents/Info.plist")
LC_ALL=C grep -qaF "running; version $ver;" "build/BAE Player.app/Contents/Resources/Install/baed" || { echo "baed isn't $ver: not packaging it" >&2; exit 1; }
[ "$drv" = "$ver" ] || { echo "the driver says $drv, not $ver: not packaging it" >&2; exit 1; }
mkdir -p "$r/Applications"
cp -R "build/BAE Player.app" "$r/Applications/"

# The app must land in Applications, not wherever an older copy was moved to: postinstall runs it from there.
pkgbuild --analyze --root "$r" "$stage/comp.plist" >/dev/null
i=0
while plutil -extract "$i" raw "$stage/comp.plist" >/dev/null 2>&1; do
    plutil -replace "$i.BundleIsRelocatable" -bool NO "$stage/comp.plist"
    # Always put in what this .pkg carries: checking versions, Installer may take 1.1.1-beta.1 for newer than 1.1.1 and keep it, silently.
    plutil -replace "$i.BundleIsVersionChecked" -bool NO "$stage/comp.plist"; i=$((i + 1))
done
pkgbuild --root "$r" --component-plist "$stage/comp.plist" --scripts installer/scripts \
    --identifier com.etaaudio.bae.pkg --version "$ver" --ownership recommended --install-location / \
    "$stage/bae.pkg" >/dev/null

# A product archive around it, so Installer refuses Intel Macs and macOS before 14.2 with its own message.
cat > "$stage/dist.xml" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
    <title>eta-bae $ver</title>
    <allowed-os-versions><os-version min="14.2"/></allowed-os-versions>
    <options customize="never" hostArchitectures="arm64"/>
    <choices-outline><line choice="bae"/></choices-outline>
    <choice id="bae" visible="false"><pkg-ref id="com.etaaudio.bae.pkg"/></choice>
    <pkg-ref id="com.etaaudio.bae.pkg" version="$ver" onConclusion="none">bae.pkg</pkg-ref>
</installer-gui-script>
XML
rm -f "$out/$name.pkg"
productbuild --distribution "$stage/dist.xml" --package-path "$stage" "$out/$name.pkg" >/dev/null
python3 -I packaging/pkg-owner.py "$out/$name.pkg"   # its table of contents names the building user as the files' owner

# The disk image: BAE Player and a link to Applications, to drag it onto.
mkdir -p "$stage/dmg"
cp -R "build/BAE Player.app" "$stage/dmg/"
ln -s /Applications "$stage/dmg/Applications"
# The window: a background in BAE Player's palette (packaging/dmg-background.swift, 1x and 2x in one
# TIFF), BAE Player and Applications on its card with an arrow between them. Finder lays it out and stores it in the image's
# .DS_Store: the first run asks to let Terminal control Finder (System Settings > Privacy & Security >
# Automation). STYLE=0 skips it (a plain window, as in CI where no one is logged in).
vol="eta-bae $ver"
mkdir -p "$stage/dmg/.background"
swiftc -O packaging/dmg-background.swift -o "$stage/bg" 2>/dev/null
"$stage/bg" "$stage/bg.png" 1 "$ver" && "$stage/bg" "$stage/bg@2x.png" 2 "$ver"
tiffutil -cathidpicheck "$stage/bg.png" "$stage/bg@2x.png" -out "$stage/dmg/.background/background.tiff" >/dev/null 2>&1
rm -f "$out/$name.dmg"
hdiutil create -volname "$vol" -srcfolder "$stage/dmg" -fs HFS+ -format UDRW -ov "$stage/rw.dmg" >/dev/null 2>&1
if [ "${STYLE:-1}" != 0 ]; then
    [ ! -d "/Volumes/$vol" ] || hdiutil detach -quiet "/Volumes/$vol"   # an older copy open in Finder
    hdiutil attach -readwrite -noverify -noautoopen "$stage/rw.dmg" >/dev/null 2>&1
    osascript <<OSA
tell application "Finder"
    tell disk "$vol"
        open
        set current view of container window to icon view
        set toolbar visible of container window to false
        set statusbar visible of container window to false
        set the bounds of container window to {200, 120, 840, 548}   -- 640 x 400 of content under the title bar
        set opts to the icon view options of container window
        set arrangement of opts to not arranged
        set icon size of opts to 80
        set text size of opts to 12
        set background picture of opts to file ".background:background.tiff"
        set position of item "BAE Player.app" of container window to {170, 177}
        set position of item "Applications" of container window to {470, 177}
        close
        open
        update without registering applications
        delay 1
        close
    end tell
end tell
OSA
    sync
    rm -rf "/Volumes/$vol/.fseventsd"
    hdiutil detach -quiet "/Volumes/$vol"
fi
hdiutil convert "$stage/rw.dmg" -format UDZO -o "$out/$name.dmg" >/dev/null 2>&1
echo "$out/$name.dmg"
echo "$out/$name.pkg"
