#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Usage: $0 <game-directory> <wine-prefix>"
    exit 1
fi

GAME_DIR="$(realpath -e -- "$1")"
PREFIX="$(realpath -m -- "$2")"

command -v wine >/dev/null || {
    echo "Wine is not installed."
    exit 1
}

for file in gta_sa.exe coop.asi vorbisFile.dll coop/coop-server.exe; do
    if [[ ! -f "$GAME_DIR/$file" ]]; then
        echo "Missing required file: $file"
        exit 1
    fi
done

export WINEPREFIX="$PREFIX"
export WINEDLLOVERRIDES="vorbisfile=n,b"
export WINEDEBUG="${WINEDEBUG:--all}"

cd "$GAME_DIR"
exec wine ./gta_sa.exe
