#!/bin/bash
# android_deploy.sh [--saves] [--clean]: copy the game data to a connected
# Android device for the org.tw2005 app (bash: Git Bash, Linux or macOS; adb
# on PATH, e.g. via D:\android-toolchain\env.ps1).
#
#   <data root>/game_data/   the extracted disc, minus every file a mod replaces
#   <data root>/mods/        loose-file mods (src/runtime/vfs_io.cpp)
#   <data root>/assets/      the PlayStation button-prompt pack (prompts_ps/)
#   <data root>/saves/       only with --saves: UDATA/TDATA etc. and
#                            Partition0.img; the other Partition*.img files and
#                            the importer's/re-signer's backup folders stay here
#
# A mod file stands in for the disc file at the same path, so the original is
# not copied. Files already on the device with the same size are skipped
# (one remote listing, not a query per file). --clean also removes device
# copies of disc files a mod now replaces.
#
# <data root> is /sdcard/Android/data/org.tw2005/files (no storage permission
# needed). adb-pushed files belong to the shell user, so they are made
# readable and writable for the app afterwards.
set -euo pipefail
export MSYS_NO_PATHCONV=1
cd "$(dirname "$0")/.."
ROOT=/sdcard/Android/data/org.tw2005/files
SAVES=0; CLEAN=0
for a in "$@"; do
    case "$a" in --saves) SAVES=1 ;; --clean) CLEAN=1 ;; *) echo "unknown option $a" >&2; exit 2 ;; esac
done

adb get-state >/dev/null
adb shell mkdir -p "$ROOT/game_data" "$ROOT/mods" "$ROOT/assets" "$ROOT/saves"

# Sizes of everything already on the device, by path under $ROOT.
declare -A REMOTE
while IFS=' ' read -r size path; do
    [ -n "$path" ] && REMOTE["${path#./}"]=$size
done < <(adb shell "cd '$ROOT' && find . -type f -exec stat -c '%s %n' {} +" </dev/null | tr -d '\r')

pushed=0; same=0
push_file() {   # local path (relative to the repo root, same under $ROOT)
    local want; want=$(stat -c %s "$1")
    if [ "${REMOTE[$1]:-}" = "$want" ]; then same=$((same + 1)); return; fi
    adb shell mkdir -p "'$ROOT/$(dirname "$1")'" </dev/null
    adb push "$1" "$ROOT/$1" </dev/null | tail -1
    pushed=$((pushed + 1))
}

modded=0
while IFS= read -r -d '' f; do
    rel=${f#game_data/}
    if [ -e "mods/$rel" ]; then
        modded=$((modded + 1))
        [ "$CLEAN" = 1 ] && adb shell rm -f "'$ROOT/game_data/$rel'" </dev/null
        continue
    fi
    push_file "$f"
done < <(find game_data -type f -print0)
echo "game_data: $modded file(s) left to mods/"

[ -d mods ] && while IFS= read -r -d '' f; do push_file "$f"; done < <(find mods -type f -print0)
[ -d assets/prompts_ps ] && while IFS= read -r -d '' f; do push_file "$f"; done \
    < <(find assets/prompts_ps -type f -print0)
if [ "$SAVES" = 1 ]; then
    while IFS= read -r -d '' f; do push_file "$f"; done < <(
        find saves \( -path saves/import_backup -o -path saves/resign_backup \) -prune -o \
            -type f ! -name 'Partition*.img' -print0
        find saves -maxdepth 1 -name Partition0.img -print0)
fi
echo "pushed $pushed file(s), $same already on the device"

adb shell chmod -R a+rwX "$ROOT" 2>/dev/null || true
adb shell du -sh "$ROOT/game_data" "$ROOT/mods" "$ROOT/assets" "$ROOT/saves"
