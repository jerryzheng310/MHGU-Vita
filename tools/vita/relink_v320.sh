#!/bin/sh
# Reproduce the layout of the emulator-tested v320 incremental build.
# Only use objects produced by the clean archive + production link.
set -eu
if [ "$#" -ne 2 ]; then
    echo "usage: sh tools/vita/relink_v320.sh BUILD_ROOT NEW_DIR" >&2
    exit 2
fi
root=$(realpath -e "$1")
sdk=${VITASDK:-/usr/local/vitasdk}
lib="$sdk/arm-vita-eabi/lib"
mkdir "$2"
out=$(realpath -e "$2")
archive="$out/libmhgugame.a"
elf="$out/mhgugame-native.elf"
cp "$root/archive/libmhgugame.a" "$archive"
"$sdk/bin/arm-vita-eabi-ar" m "$archive" lz4.o
"$sdk/bin/arm-vita-eabi-gcc" -march=armv7-a -mtune=cortex-a9 -mthumb \
    -mfpu=neon -mfloat-abi=hard -Wl,-q -Wl,--no-gc-sections \
    "-Wl,-Map,$out/mhgugame-native.map" -o "$elf" "$root/production/obj/aot_main.o" \
    -Wl,--whole-archive "$archive" -Wl,--no-whole-archive \
    -Wl,-u,pthread_cancel -Wl,-u,pthread_getspecific -Wl,-u,pthread_key_create \
    -Wl,-u,pthread_mutex_init -Wl,-u,pthread_mutex_lock -Wl,-u,pthread_mutex_unlock \
    -Wl,-u,pthread_once -Wl,-u,pthread_setspecific -Wl,--start-group \
    "$lib/libpthread.a" "$lib/libSceSysmem_stub.a" "$lib/libSceLibKernel_stub.a" \
    "$lib/libSceGxm_stub.a" "$lib/libSceKernelThreadMgr_stub.a" "$lib/libSceIofilemgr_stub.a" \
    "$lib/libSceRtc_stub.a" "$lib/libSceAppUtil_stub.a" "$lib/libSceCtrl_stub.a" \
    "$lib/libSceVideodec_stub.a" "$lib/libSceDisplay_stub.a" "$lib/libSceAudiodec_stub.a" \
    "$lib/libSceAudio_stub.a" "$lib/libSceCommonDialog_stub.a" -lc -lm -lgcc -Wl,--end-group
printf '%s  %s\n' d1717d8d321bf36e5aeb844f12f7eabc6ca4f64d9e234f8834ff17f24a9eade0 "$elf" | sha256sum -c -
