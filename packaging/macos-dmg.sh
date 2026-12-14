#!/bin/sh
# Build the eta-bae disk image:  sh packaging/macos-dmg.sh [outdir]
# Inside: "Install eta-bae.pkg" (BAE Player, the BAE driver, baed and its launchd job, as
# `make install` puts them) and a read-me. Apple Silicon, macOS 14.2 and later, like the build.
# Ad-hoc signed, not notarized: macOS asks you to allow the installer (System Settings > Privacy &
# Security > Open Anyway), as for ETA's. Modelled on ETA's packaging/macos-pkg.sh.
# TODO(release): with an Apple Developer ID, sign with productsign and notarize (pkg and dmg).
# SPDX-License-Identifier: MPL-2.0
set -eu
cd "$(dirname "$0")/.."
ver=$(sed -n 's/^VERSION *:= *//p' Makefile)
out=$(mkdir -p "${1:-dist}" && cd "${1:-dist}" && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
r="$stage/root"
name=eta-bae-$ver-macOS

make driver daemon app >/dev/null
S="$r/Library/Application Support/BAE"
mkdir -p "$S" "$r/Library/LaunchDaemons" "$r/Library/Audio/Plug-Ins/HAL" "$r/Applications"
cp build/baed installer/uninstall.sh "$S/"
cp daemon/com.etaaudio.baed.plist "$r/Library/LaunchDaemons/"
cp -R build/BAE.driver "$r/Library/Audio/Plug-Ins/HAL/"
cp -R "build/BAE Player.app" "$r/Applications/"

# The bundles must land where they are, not wherever an older copy was moved to, so uninstall.sh finds them.
pkgbuild --analyze --root "$r" "$stage/comp.plist" >/dev/null
i=0
while plutil -extract "$i" raw "$stage/comp.plist" >/dev/null 2>&1; do
    plutil -replace "$i.BundleIsRelocatable" -bool NO "$stage/comp.plist"; i=$((i + 1))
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
mkdir -p "$stage/dmg"
productbuild --distribution "$stage/dist.xml" --package-path "$stage" "$stage/dmg/Install eta-bae.pkg" >/dev/null
cat > "$stage/dmg/Read Me.txt" <<TXT
eta-bae $ver: BAE's sound for ETA

1. Open "Install eta-bae.pkg". macOS may say it can't check it: open System Settings >
   Privacy & Security and choose Open Anyway. The installer asks for your password once.
2. In Sound settings, choose "BAE" as the output (choose "ETA: <your DAC>" for bit-perfect ETA).
3. Open BAE Player from Applications for the effects and the output rate.
4. If your receiver already has a sender paired, pair BAE on the receiver: press p in eta-tui.

Needs an Apple Silicon Mac with macOS 14.2 or later, and an ETA receiver.
To remove it: sudo sh "/Library/Application Support/BAE/uninstall.sh"
TXT
rm -f "$out/$name.dmg"
hdiutil create -volname "eta-bae $ver" -srcfolder "$stage/dmg" -fs HFS+ -format UDZO -ov "$out/$name.dmg" >/dev/null
echo "$out/$name.dmg"
