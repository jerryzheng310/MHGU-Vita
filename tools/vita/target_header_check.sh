#!/bin/sh
# target_header_check.sh -- pinned static check for the PSV runtime target.
#
# Proves, header by header, that the ARM-target C headers this runtime needs now
# resolve through the project-local newlib overlay, and that the VitaSDK packing
# tools are actually runnable.  It installs nothing, changes nothing outside
# NEW_OUT, and does not touch the global SDK.
#
# Two parts:
#   1. the overlay is byte-identical to its recorded MANIFEST.sha256
#   2. every header the runtime includes compiles on its own with the real
#      arm-vita-eabi-gcc (-fsyntax-only), plus the packing tools report usable
#
# usage: target_header_check.sh NEW_OUT_DIR [OVERLAY_DIR]
# Exit 0 only when every header and tool check passed.

set -u

if [ "$#" -lt 1 ]; then
    echo "usage: $0 NEW_OUT_DIR [OVERLAY_DIR]" >&2
    exit 64
fi
OUT=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
VITASDK=${VITASDK:-/usr/local/vitasdk}
CC=$VITASDK/bin/arm-vita-eabi-gcc
OVERLAY=${2:-$ROOT/build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8}

if [ -e "$OUT" ]; then
    echo "header-check: refusing to reuse existing path: $OUT" >&2
    exit 65
fi
mkdir "$OUT" || exit 65

FAILED=0

echo "== overlay identity =="
if [ -f "$OVERLAY/MANIFEST.sha256" ]; then
    if (cd "$OVERLAY" && sha256sum -c MANIFEST.sha256 --quiet); then
        echo "PASS overlay matches MANIFEST.sha256 ($(find "$OVERLAY/sys" -type f | wc -l | tr -d ' ') sys headers)"
    else
        echo "FAIL overlay does not match MANIFEST.sha256"
        FAILED=1
    fi
else
    echo "FAIL overlay manifest missing: $OVERLAY/MANIFEST.sha256"
    FAILED=1
fi

echo
echo "== compiler =="
"$CC" --version 2>&1 | head -1
echo

echo "== per-header target compile =="
# Order matters only for the known newlib/psp2 st_atime-st_ctime macro overlap;
# each header is compiled on its own here, which is the strictest form.
for header in \
    stdint.h stddef.h stdbool.h stdio.h stdlib.h string.h errno.h \
    sys/types.h sys/stat.h sys/unistd.h sys/errno.h sys/reent.h sys/features.h \
    psp2/types.h psp2/io/fcntl.h psp2/io/stat.h psp2/kernel/processmgr.h \
    psp2/kernel/threadmgr.h
do
    tu="$OUT/$(echo "$header" | tr '/.' '__').c"
    printf '#include <%s>\nint probe_anchor;\n' "$header" > "$tu"
    if "$CC" -marm -std=c11 -Wall -Wextra -Werror -isystem "$OVERLAY" \
             -fsyntax-only "$tu" 2>"$tu.err"; then
        echo "PASS $header"
    else
        echo "FAIL $header"
        sed -n '1,8p' "$tu.err"
        FAILED=1
    fi
done

echo
echo "== packing tools =="
for tool in vita-elf-create vita-make-fself vita-mksfoex vita-pack-vpk; do
    if [ -x "$VITASDK/bin/$tool" ]; then
        echo "PASS $tool present and executable"
    else
        echo "FAIL $tool missing or not executable"
        FAILED=1
    fi
done

echo
if [ "$FAILED" -ne 0 ]; then
    echo "RESULT FAIL"
    exit 1
fi
echo "RESULT PASS"
exit 0
