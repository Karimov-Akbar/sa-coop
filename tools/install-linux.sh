#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 || ! -d "$1" ]]; then
    printf 'usage: %s GAME_DIRECTORY\n' "$0" >&2
    exit 2
fi

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
game="$(cd -- "$1" && pwd)"
package="$root/dist/SA-COOP"

for path in "$game/gta_sa.exe" "$game/models/gta3.img" "$game/vorbisFile.dll" \
            "$package/coop.asi" "$package/coop/loader/vorbisFile.dll"; do
    if [[ ! -f "$path" ]]; then
        printf 'required file not found: %s\n' "$path" >&2
        exit 1
    fi
done

signature="$(od -An -tx1 -j $((0x42397C)) -N4 "$game/gta_sa.exe" | tr -d '[:space:]')"
if [[ "$signature" != bf940000 ]]; then
    printf 'unsupported gta_sa.exe; SA:COOP requires GTA SA 1.0 US (signature mismatch)\n' >&2
    exit 1
fi

if ! cmp -s "$game/vorbisFile.dll" "$game/coop/loader/vorbisFile.dll" &&
   grep -aFq 'vorbisfile.dll' "$game/vorbisFile.dll" &&
   [[ -e "$game/vorbisHooked.dll" ]]; then
    printf 'refusing to overwrite existing %s\n' "$game/vorbisHooked.dll" >&2
    exit 1
fi

cp -a "$package/." "$game/"

if cmp -s "$game/vorbisFile.dll" "$game/coop/loader/vorbisFile.dll"; then
    printf 'SA:COOP ASI loader is already installed.\n'
elif grep -aFq 'vorbisfile.dll' "$game/vorbisFile.dll"; then
    mv "$game/vorbisFile.dll" "$game/vorbisHooked.dll"
    if ! cp "$game/coop/loader/vorbisFile.dll" "$game/vorbisFile.dll"; then
        mv "$game/vorbisHooked.dll" "$game/vorbisFile.dll"
        exit 1
    fi
    printf 'Installed SA:COOP ASI loader; original Vorbis DLL saved as vorbisHooked.dll.\n'
else
    printf 'An existing ASI loader was detected; left vorbisFile.dll unchanged.\n'
fi
