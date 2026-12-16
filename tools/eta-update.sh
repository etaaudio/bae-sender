#!/bin/sh
# Update BAE's copy of ETA's sender to an ETA release. SPDX-License-Identifier: MPL-2.0
#   tools/eta-update.sh <ETA checkout> <tag>      e.g. tools/eta-update.sh ../aEther v0.4.3
# Three-way merges every copied file (sender/eta/*, eta_send.c, source_drv.h) from the release in
# sender/ETA_BASE to <tag>, so BAE's `eta-bae:` changes are kept. Conflicts are left marked in the
# files; fix them, then `make check`. sender/ETA_BASE moves to <tag>.
set -eu
[ $# -eq 2 ] || { sed -n 3p "$0"; exit 2; }
E=$1 NEW=$2
cd "$(dirname "$0")/.."
OLD=$(cat sender/ETA_BASE)
git -C "$E" fetch -q --tags origin 2>/dev/null || true
git -C "$E" rev-parse -q --verify "$NEW^{commit}" > /dev/null || { echo "no $NEW in $E"; exit 1; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
bad=0
for f in sender/eta/* sender/eta_send.c sender/source_drv.h; do
    b=${f##*/}
    case $b in
        LICENSE-ETA) src=LICENSE ;;
        eta_send.c) src=linux/eta-send/main.c ;;
        *) src=; for d in common linux/eta-send windows; do
               git -C "$E" cat-file -e "$NEW:$d/$b" 2>/dev/null && { src=$d/$b; break; }
           done ;;
    esac
    [ -n "$src" ] || { echo "?  $f: not in ETA $NEW"; bad=1; continue; }
    git -C "$E" show "$OLD:$src" > "$T/base" 2>/dev/null || : > "$T/base"
    git -C "$E" show "$NEW:$src" > "$T/new"
    if git merge-file -L BAE -L "$OLD" -L "$NEW" "$f" "$T/base" "$T/new"; then
        git diff --quiet -- "$f" || echo "M  $f"
    else
        echo "C  $f: conflicts to fix"; bad=1
    fi
done
echo "$NEW" > sender/ETA_BASE
[ $bad -eq 0 ] && echo "ETA $OLD -> $NEW merged; now: make check" || echo "ETA $OLD -> $NEW: fix the files above, then make check"
exit $bad
