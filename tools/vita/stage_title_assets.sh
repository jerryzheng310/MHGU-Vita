#!/bin/sh
# Run from the repository root. Keep every stage's raw stdout/err and status.
set -eu
if [ "$#" -ne 2 ]; then
    echo "usage: sh tools/vita/stage_title_assets.sh GENERATED/manifest.json NEW_DIR" >&2
    exit 2
fi
generation=$(realpath -e "$1")
game=$(realpath -e references/repacks/switch_pack/updated)
rom="$game/romfs"
python=/usr/bin/python3
mkdir "$2"
dest=$(realpath -e "$2")
mkdir "$dest/evidence"
run_stage() {
    stage=$1
    shift
    "$python" -B tools/mhxx/evidence_run.py --out "$dest/evidence/$stage" -- "$@"
}

run_stage cpu "$python" -B -m tools.mhxx.native_cpu_resources \
    --input-root "$rom" --boot-streams \
    --archive nativeNX/sa/NX/root.arc \
    --archive nativeNX/eng/arc/warning_eng.arc \
    --archive nativeNX/eng/arc/title_eng.arc \
    --archive nativeNX/loc/arc/resident.arc \
    --archive nativeNX/loc/arc/title.arc \
    --archive nativeNX/eng/arc/resident_eng.arc \
    --archive nativeNX/arc/ui/equipMsgData.arc --out "$dest/cpu"
run_stage textures "$python" -B tools/mhxx/stage_title_textures.py \
    --romfs "$rom" --out "$dest/textures" --full-mips

intro="$dest/intro"
mkdir -p "$intro/nativeNX/movie"
for num in 00 06; do
    key="nativeNX/movie/movie$num.mp4"
    run_stage "remux$num" /usr/bin/ffmpeg -nostdin -n -hide_banner -loglevel warning \
        -i "$rom/$key" -map 0:v:0 -map 0:a:0 -c copy -map_metadata -1 \
        -movflags +faststart "$intro/$key"
    # movie00 uses the original as its timing source. movie06 uses the remux.
    if [ "$num" = 00 ]; then
        source="$rom/$key"
        work="$dest"
    else
        source="$intro/$key"
        work="$intro"
    fi
    run_stage "bake$num" "$python" -B tools/mhxx/vita_movie.py \
        --input "$source" --out "$work/bake"
    run_stage "stores$num" "$python" -B tools/mhxx/vita_movie_store_set.py \
        --clip "$work/bake" --resource-key "$key" --out "$work/stores"
    run_stage "media$num" "$python" -B tools/mhxx/vita_media_catalog.py \
        --stores "$work/stores" --out "$work/media"
done

base="$dest/MHGU-Vita-BootResources-v297.zip"
extra="$dest/MHGU-Vita-Creation-v319.zip"
run_stage bundle "$python" -B tools/mhxx/pack_v243_boot_resources.py \
    --game "$game" --generation "$generation" --cpu "$dest/cpu" --media "$dest/media" \
    --title-textures "$dest/textures" --intro "$intro" --title-player --out "$dest/staging.zip"
run_stage offline "$python" -B tools/vita/offline_boot.py "$dest/staging.zip" "$base"
run_stage creation "$python" -B tools/vita/pack_creation.py \
    "$rom/nativeNX/arc/player/com" "$extra" --boot "$base"
sha256sum "$base" "$extra"
