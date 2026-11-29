# Shared paths for the SteamOS dev loop (docs/steamos-dev-loop.md). Source it; every value can be
# overridden from the environment.
: "${GAME_DIR:=/run/media/deck/ssd2/Games/Dusklight}"          # AppImage, disc, texture pack
: "${WORK_DIR:=$HOME/Projects/ssilvb-phase2}"                    # captures, downloads, backups, venv
: "${SAVE_GCI:=$WORK_DIR/save/01-RZDP-gczelda2.gci}"             # read-only copy of the memory card
: "${USER_DIR:=$HOME/.local/share/TwilitRealm/Dusklight}"        # the real config.json lives here
: "${SSGI_MODS:=$GAME_DIR/mods-ssgi}"                            # the "Dusklight SSGI" Steam entry
: "${GH_REPO:=skspade/dusklight-ssgi}"
: "${GH_TOKEN_FILE:=$HOME/.config/dusklight-mods/github-token}" # GitHub token (CI downloads; git push uses it too)
: "${PYTHON:=$WORK_DIR/venv/bin/python}"                         # venv with numpy, Pillow, wgpu
APP="${APP:-$GAME_DIR/Dusklight.AppImage}"
DISC="${DISC:-$(ls "$GAME_DIR"/*.wbfs "$GAME_DIR"/*.iso 2>/dev/null | head -1)}"
game_running() { ps -eo args | grep -q '[D]usklight.AppImage'; }
