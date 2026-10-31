#!/bin/sh
# target_header_repro.sh -- minimal ARM-target header repro for the PSV runtime target.
#
# Purpose: prove, with the real cross compiler, whether the *VitaSDK ARM target*
# C headers that src/platform/vita/runtime needs are usable.  It is a diagnostic:
# it never repairs anything, never touches the global SDK, and never installs.
#
# usage: target_header_repro.sh NEW_OUT_DIR [EXTRA_CFLAGS...]
#   NEW_OUT_DIR must not exist; the script creates it exclusively.
#
# Exit status is the cross compiler's own status (0 = headers fine).
# Diagnostics go to the inherited stdout/stderr so a caller such as
# tools/mhxx/evidence_run.py records the real bytes.

set -u

if [ "$#" -lt 1 ]; then
    echo "usage: $0 NEW_OUT_DIR [EXTRA_CFLAGS...]" >&2
    exit 64
fi

OUT=$1
shift

VITASDK=${VITASDK:-/usr/local/vitasdk}
CC=$VITASDK/bin/arm-vita-eabi-gcc

if [ -e "$OUT" ]; then
    echo "repro: refusing to reuse existing path: $OUT" >&2
    exit 65
fi
mkdir "$OUT" || exit 65

cat > "$OUT/repro.c" <<'EOF'
/* Header surface the PSV runtime target actually needs. */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/unistd.h>
#include <psp2/types.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>

uint32_t repro_types(off_t o, mode_t m, pid_t p)
{
    return (uint32_t)(o + (off_t)m + (off_t)p);
}

uint64_t repro_psp2(SceOff o, SceSize s, SceUID uid)
{
    return (uint64_t)o + (uint64_t)s + (uint64_t)(uint32_t)uid;
}
EOF

echo "repro: VITASDK=$VITASDK" >&2
echo "repro: CC=$CC" >&2
"$CC" --version >&2 2>&1 || {
    echo "repro: cross compiler `$CC` not runnable" >&2
    exit 66
}

# -nostdinc is deliberately NOT used: the point is to exercise the SDK's own
# target include search order exactly as a real build would.
"$CC" -marm -std=c11 -Wall -Wextra -c "$OUT/repro.c" -o "$OUT/repro.o" "$@" >&2
rc=$?
echo "repro: compile exit=$rc (out=$OUT)" >&2
exit "$rc"
