#!/bin/sh
# Move BAE to an ETA release. SPDX-License-Identifier: MPL-2.0
#   tools/eta-update.sh <tag>      e.g. tools/eta-update.sh v0.5.1
# Checks out <tag> in the eta/ submodule and three-way merges the one file BAE keeps a changed copy of,
# sender/eta_send.c (ETA's linux/eta-send/main.c), so its `eta-bae:` changes are kept. Conflicts are left
# marked in it; fix them, then `make check`. sender/ETA_BASE moves to <tag>.
set -eu
[ $# -eq 1 ] || { sed -n 3p "$0"; exit 2; }
NEW=$1
cd "$(dirname "$0")/.."
OLD=$(cat sender/ETA_BASE)
git submodule update --init eta
for t in "$OLD" "$NEW"; do git -C eta fetch -q origin tag "$t"; done
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
git -C eta show "$OLD:linux/eta-send/main.c" > "$T/base"
git -C eta show "$NEW:linux/eta-send/main.c" > "$T/new"
bad=0
git merge-file -L BAE -L "$OLD" -L "$NEW" sender/eta_send.c "$T/base" "$T/new" || bad=1
git -C eta checkout -q "$NEW"
echo "$NEW" > sender/ETA_BASE
[ $bad -eq 0 ] && echo "ETA $OLD -> $NEW merged; now: make check" || echo "ETA $OLD -> $NEW: fix the conflicts in sender/eta_send.c, then make check"
exit $bad
