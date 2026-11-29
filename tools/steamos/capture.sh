#!/bin/bash
# capture.sh <still|cycle|record> <mods-dir> <out-dir> <name> [stage "STAGE,ROOM,POINT,LAYER"]
#
# Runs the game headless in gamescope at 2560x1440 with a throwaway copy of the save and of your
# real config.json (nothing of yours is written), waits for the save to load, then:
#   still   grabs PNGs at DELAY s and DELAY+3 s after the load   -> <name>-a.png, <name>-b.png
#   cycle   grabs every ~2.5 s for CYCLE_TOTAL s (use with a mod's test cycle; see cycle.py)
#   record  records REC_DUR s at 15 fps, 1280x720, from REC_START s -> <name>-f0000.png ...
# Env: SLOT (save slot, 1), DELAY (25), CVARS ("key=value ..."), APP (another AppImage),
#      CYCLE_TOTAL (60), REC_START (3), REC_DUR (20).
# The stage spec takes no parentheses: "(F_SP103,...)" crashes v2.0.3.
set -u
here="$(cd "$(dirname "$0")" && pwd)"; source "$here/env.sh"
mode=$1; mods=$2; out=$3; name=$4; stage=${5:-}
if game_running; then echo "Dusklight is running; close it first (captures kill the game process)"; exit 1; fi
mkdir -p "$out"; logs="$out/logs-$name"; rm -rf "$logs"; mkdir -p "$logs"
user=$(mktemp -d); mkdir -p "$user/EUR/Card A"
cp "$SAVE_GCI" "$user/EUR/Card A/"; chmod u+w "$user/EUR/Card A/"*
cp "$USER_DIR/config.json" "$user/"; ln -s "$GAME_DIR/texture_replacements" "$user/texture_replacements"
args=(--user-dir "$user" --log-dir "$logs" --mods "$mods" --backend vulkan --load-save "${SLOT:-1}"
      --cvar game.pauseOnFocusLost=false --cvar game.enableControllerToasts=false
      --cvar video.rememberWindowSize=true --cvar video.lastWindowWidth=2560 --cvar video.lastWindowHeight=1440)
[ -n "$stage" ] && args+=(--stage "$stage")
for c in ${CVARS:-}; do args+=(--cvar "$c"); done
setsid gamescope --backend headless -w 2560 -h 1440 -W 2560 -H 1440 -- "$APP" "${args[@]}" "$DISC" > "$logs/console.txt" 2>&1 &
node=""; loaded=""
for i in $(seq 1 120); do
  node=$(grep -ao 'stream available on node ID: [0-9]*' "$logs/console.txt" | head -1 | grep -o '[0-9]*$')
  grep -aq 'Loaded Save From Slot' "$logs"/dusklight-*.log 2>/dev/null && { loaded=1; break; }
  ps -eo comm | grep -q '^gamescope' || break
  sleep 1
done
grab() { timeout 20 gst-launch-1.0 -q pipewiresrc path="$node" num-buffers=1 do-timestamp=true ! videoconvert ! pngenc ! filesink location="$1" > /dev/null 2>&1; }
if [ -n "$loaded" ] && [ -n "$node" ]; then
  case "$mode" in
    still)  sleep "${DELAY:-25}"; grab "$out/$name-a.png"; sleep 3; grab "$out/$name-b.png" ;;
    cycle)  n=0; end=$((SECONDS + ${CYCLE_TOTAL:-60}))
            while [ $SECONDS -lt $end ]; do grab "$out/$name-c$(printf %03d $n).png"; n=$((n+1)); sleep 1.5; done ;;
    record) sleep "${REC_START:-3}"
            timeout "${REC_DUR:-20}" gst-launch-1.0 -q pipewiresrc path="$node" do-timestamp=true ! videorate ! video/x-raw,framerate=15/1 ! videoconvert ! videoscale ! video/x-raw,width=1280,height=720 ! pngenc ! multifilesink location="$out/$name-f%04d.png" > /dev/null 2>&1 ;;
  esac
  echo "$name: $(ls "$out/$name"-*.png 2>/dev/null | wc -l) frames in $out"
else
  echo "$name: save did not load (node='$node'); see $logs"
fi
grep -ah 'mod(s) active\|did not resolve' "$logs"/dusklight-*.log 2>/dev/null | head -3
# TERM first so the game flushes its log, then KILL whatever is left.
for p in $(ps -eo pid,comm | awk '$2=="Main"{print $1}'); do kill -TERM "$p" 2>/dev/null; done; sleep 4
for p in $(ps -eo pid,comm | awk '$2=="Main"||$2~/^gamescope/{print $1}'); do kill -KILL "$p" 2>/dev/null; done
sleep 2; rm -rf "$user"
