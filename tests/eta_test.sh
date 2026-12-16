#!/bin/sh
# ETA's own tests on BAE's copy of ETA's code:  sh tests/eta_test.sh <ETA checkout at sender/ETA_BASE>
# 1. Every copied file without an `eta-bae:` change is still byte for byte ETA's (no silent drift).
# 2. ETA's unit tests for that code (proto against SPEC.md, timeline, clock, format, test signal, config),
#    built from BAE's copy, under ASan and UBSan, as ETA's tests/run.sh does.
# SPDX-License-Identifier: MPL-2.0
set -eu
E=$(cd "${1:?usage: sh tests/eta_test.sh <ETA checkout>}" && pwd)
cd "$(dirname "$0")/.."
B=$(pwd)/sender/eta BASE=$(cat sender/ETA_BASE) fails=0
for f in sender/eta/*; do
    b=${f##*/}
    grep -q "eta-bae:" "$f" && continue
    case $b in LICENSE-ETA) src=LICENSE ;; net_tx*) src=linux/eta-send/$b ;; *) src=common/$b ;; esac
    if git -C "$E" show "$BASE:$src" | cmp -s - "$f"; then :; else echo "FAIL: $f differs from ETA $BASE $src"; fails=$((fails + 1)); fi
done
[ $fails -eq 0 ] && echo "ok: sender/eta matches ETA $BASE"
OUT=$(mktemp -d); trap 'rm -rf "$OUT"' EXIT
CC="cc -std=c11 -Wall -Wextra -Werror -I $B -fsanitize=address,undefined -fno-sanitize-recover=all -g"
cd "$E"   # test_proto reads docs/SPEC.md
for t in "proto:eta_proto" "timeline:eta_timeline" "clock:eta_clock" "format:eta_proto eta_format" \
         "testsignal:eta_proto eta_format eta_testsignal" "conf:eta_conf"; do
    n=${t%%:*} srcs=""
    for s in ${t#*:}; do srcs="$srcs $B/$s.c"; done
    # shellcheck disable=SC2086
    if $CC $srcs "tests/test_$n.c" -o "$OUT/test_$n" -lm && "$OUT/test_$n" > "$OUT/$n.log" 2>&1; then echo "ok: test_$n"
    else echo "FAIL: test_$n"; tail -20 "$OUT/$n.log" 2>/dev/null; fails=$((fails + 1)); fi
done
if [ $fails -eq 0 ]; then echo "eta_test: all passed"; else echo "eta_test: $fails failed"; exit 1; fi
