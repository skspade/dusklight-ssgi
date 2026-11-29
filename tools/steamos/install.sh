#!/bin/bash
# install.sh <dir with .dusk files> <mod> [<mod> ...] - copy those mods (e.g. contact_shadows
# realtime_sun_shadows) into the "Dusklight SSGI" Steam entry's mods folder. Backs up the whole
# folder and config.json to $WORK_DIR/backups/<timestamp>/ first. Refuses while the game runs.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"; source "$here/env.sh"
src=$1; shift
if game_running; then echo "Dusklight is running; close it first"; exit 1; fi
backup="$WORK_DIR/backups/$(date +%Y%m%d-%H%M%S)"; mkdir -p "$backup"
cp "$SSGI_MODS"/*.dusk "$backup"/ 2>/dev/null || true; cp "$USER_DIR/config.json" "$backup"/
for m in "$@"; do
  cp "$src/$m.dusk" "$SSGI_MODS/"
  printf '%-24s %s\n' "$m" "$(unzip -p "$SSGI_MODS/$m.dusk" mod.json | python3 -I -c 'import sys,json;print(json.load(sys.stdin)["version"])')"
done
echo "backup: $backup"
