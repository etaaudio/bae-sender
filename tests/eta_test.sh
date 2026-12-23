#!/bin/sh
# ETA's own tests on the ETA code BAE builds, the submodule in eta/:  sh tests/eta_test.sh
# 1. eta/ is at the release sender/eta_send.c is merged up to (sender/ETA_BASE).
# 2. ETA's unit tests for that code (proto against SPEC.md, timeline, clock, format, test signal, config),
#    under ASan and UBSan, as ETA's tests/run.sh does.
# SPDX-License-Identifier: MPL-2.0
set -eu
cd "$(dirname "$0")/.."
E=$(pwd)/eta B=$(pwd)/eta/common BASE=$(cat sender/ETA_BASE) fails=0
git -C "$E" rev-parse -q --verify "refs/tags/$BASE" > /dev/null || git -C "$E" fetch -q origin tag "$BASE" || true
if [ "$(git -C "$E" rev-parse HEAD)" = "$(git -C "$E" rev-parse -q --verify "$BASE^{commit}")" ]; then echo "ok: eta is ETA $BASE"
else echo "FAIL: eta isn't at ETA $BASE (sender/ETA_BASE)"; fails=1; fi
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
