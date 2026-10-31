#!/bin/sh
# restore_newlib_target_headers.sh -- rebuild the project-local newlib TARGET
# header overlay that src/platform/vita/runtime needs.
#
# Why this exists: /usr/local/vitasdk/arm-vita-eabi/include/sys is EMPTY on this
# machine, so any ARM-target compile that includes <sys/types.h>, <errno.h> or
# even <stdio.h> fails at <sys/features.h>.  The global SDK is read-only and is
# NOT modified here.  Instead the missing headers are restored from the exact
# newlib commit the installed SDK records in its own version_info.txt, into a
# project-local overlay directory that the build adds with -isystem.
#
# Trust anchors (all recorded in PROVENANCE.txt next to the overlay):
#   * newlib commit  0da3cb1dbdb85932c65b2a0f628364ce0124ea01
#     (matches /usr/local/vitasdk/version_info.txt: newlib 0da3cb1...)
#   * tarball sha256 18b38928eac31f9536185981d89e2104c5541bab22ecab9cfba586d2e79e7c77
#   * cross-check: of the newlib top-level headers already installed in the SDK,
#     62 of 66 are byte-identical to this commit's tree.  The 4 that differ are
#     the configure-generated ones (newlib.h, _newlib_version.h) and the two
#     headers the VitaSDK deliberately replaces with pthread-embedded versions
#     (pthread.h, sched.h).  That is what pins the version match.
#
# usage: restore_newlib_target_headers.sh [DEST_DIR] [--force]
#   DEST_DIR defaults to build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8
#
# Read-only with respect to the SDK and to all existing evidence: it only writes
# inside DEST_DIR, and refuses to touch a DEST_DIR that already exists unless
# --force is given.  No keys, no assets, no installation, no system changes.

set -eu

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
NEWLIB_COMMIT=0da3cb1dbdb85932c65b2a0f628364ce0124ea01
NEWLIB_TGZ_SHA256=18b38928eac31f9536185981d89e2104c5541bab22ecab9cfba586d2e79e7c77
NEWLIB_URL="https://codeload.github.com/vitasdk/newlib/tar.gz/${NEWLIB_COMMIT}"
VITASDK=${VITASDK:-/usr/local/vitasdk}

DEST=${1:-$ROOT/build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8}
FORCE=0
for arg in "$@"; do
    [ "$arg" = "--force" ] && FORCE=1
done

if [ -e "$DEST" ] && [ "$FORCE" -ne 1 ]; then
    echo "error: $DEST already exists; pass --force to replace it" >&2
    exit 65
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

echo "fetching $NEWLIB_URL" >&2
curl -sSL -o "$WORK/newlib.tar.gz" "$NEWLIB_URL"
ACTUAL_SHA=$(sha256sum "$WORK/newlib.tar.gz" | cut -d' ' -f1)
if [ "$ACTUAL_SHA" != "$NEWLIB_TGZ_SHA256" ]; then
    echo "error: tarball sha256 mismatch" >&2
    echo "  expected $NEWLIB_TGZ_SHA256" >&2
    echo "  actual   $ACTUAL_SHA" >&2
    exit 1
fi
echo "tarball sha256 ok: $ACTUAL_SHA" >&2

tar xzf "$WORK/newlib.tar.gz" -C "$WORK"
SRC="$WORK/newlib-$NEWLIB_COMMIT/newlib/libc/include"

if [ ! -d "$SRC/sys" ]; then
    echo "error: expected $SRC/sys in the tarball" >&2
    exit 1
fi

mkdir -p "$DEST"
rm -rf "$DEST/sys"
cp -a "$SRC/sys" "$DEST/sys"

# Per-file digests so a later build can prove the overlay was not hand edited.
(cd "$DEST" && find sys -type f -exec sha256sum {} \; | sort -k2) > "$DEST/MANIFEST.sha256"

# Cross-check against the headers the installed SDK does still have.  This is
# the version-match evidence, printed as real numbers.
SAME=0
DIFFERENT=""
for header in "$SRC"/*.h; do
    base=$(basename "$header")
    installed="$VITASDK/arm-vita-eabi/include/$base"
    if [ -f "$installed" ]; then
        if cmp -s "$header" "$installed"; then
            SAME=$((SAME + 1))
        else
            DIFFERENT="$DIFFERENT $base"
        fi
    fi
done
echo "top-level newlib headers identical to installed SDK: $SAME" >&2
echo "differing (generated/replaced upstream):$DIFFERENT" >&2

SYS_COUNT=$(find "$DEST/sys" -type f | wc -l | tr -d ' ')
cat > "$DEST/PROVENANCE.txt" <<EOF
Project-local newlib ARM TARGET header overlay
==============================================

Why: \$VITASDK/arm-vita-eabi/include/sys is empty in the installed SDK, so any
ARM-target compile including <sys/types.h> / <errno.h> / <stdio.h> fails.
The global SDK is read-only and was NOT modified.

Upstream source (version-matched to the installed SDK)
  repository : https://github.com/vitasdk/newlib
  commit     : $NEWLIB_COMMIT
  version match: \$VITASDK/version_info.txt records newlib $NEWLIB_COMMIT
  download   : $NEWLIB_URL
  tarball    : $NEWLIB_TGZ_SHA256  (sha256, verified on download)

What was restored
  only newlib/libc/include/sys/  -> $SYS_COUNT files
  per-file digests: MANIFEST.sha256

Overlap cross-check against headers already installed in the SDK
  identical: $SAME top-level newlib headers
  differing:$DIFFERENT
  (the differing ones are configure-generated or replaced by
   pthread-embedded in the VitaSDK build, i.e. expected)

Deliberately NOT restored (they are present in the SDK already):
  machine/*.h, any top-level header, psp2/*, libs

Use (build recipe adds it with -isystem, after the SDK include dirs):
  make -C src/platform/vita/runtime OUT=... \\
       OVERLAY=$DEST
EOF

echo "overlay ready: $DEST ($SYS_COUNT sys headers)" >&2
