#!/bin/sh
# Pick a PS2 or Xbox save and import it (import_ps2_save.py).
# RecompLauncher's setup: import_save.sh --setup <saves folder> [<save>]
here=$(cd "$(dirname "$0")" && pwd)
if [ "$1" = "--setup" ]; then
    # Where the launcher keeps the saves, for the window later.
    printf '%s\n' "$2" > "$here/saves_dir.txt"
    [ -n "$3" ] || exit 0
    if ! command -v python3 >/dev/null 2>&1; then
        echo "wrong-input save Importing a save needs python3 - set up without it for now"
        exit 1
    fi
    echo "progress 0.5 Importing your save"
    python3 "$here/import_ps2_save.py" "$3" --saves "$2" && exit 0
    echo "wrong-input save That save could not be imported"
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "Importing a save needs python3 (and python3-tk for the window)." >&2
    exit 1
fi
exec python3 "$here/import_ps2_save.py" "$@"
