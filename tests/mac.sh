#!/bin/sh
# BAE's Mac tests that install nothing and need no sudo:  sh tests/mac.sh   (from a clone with its submodules)
# ci.yml runs it, then the install test; ETA's packaging/mac-updates.sh runs it on the owner's Mac for updates.
# Everything it makes is in build/, bae-ffi/target/ and dist/ here, or in temporary folders: a BAE installed on this Mac is left alone.
# It needs Xcode's command-line tools and Rust with clippy; shellcheck if there is one (ci.yml installs it).
# SPDX-License-Identifier: MPL-2.0
set -eu
cd "$(dirname "$0")/.."
make all
make check   # unit tests (ASan, UBSan) and Rust tests
make lint
sh tests/marked_test.sh
if command -v shellcheck >/dev/null; then
    shellcheck -s sh installer/*.sh installer/scripts/postinstall packaging/macos-dmg.sh tests/*.sh
else echo "skipped: shellcheck isn't installed"; fi
STYLE=0 sh packaging/macos-dmg.sh dist
echo "mac.sh: all passed"
