#!/bin/bash
# ci.sh [branch] - wait for the newest "Build" run of the branch (default: current branch) and
# download its mods-combined artifact to $WORK_DIR/dl/<sha>/combined/. Prints that directory.
# Needs GH_TOKEN_FILE: a file holding a GitHub token that can read this repo's Actions artifacts.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"; source "$here/env.sh"
branch=${1:-$(git -C "$here" rev-parse --abbrev-ref HEAD)}
[ -n "$GH_TOKEN_FILE" ] && [ -s "$GH_TOKEN_FILE" ] || { echo "set GH_TOKEN_FILE to a file with a GitHub token" >&2; exit 1; }
H="Authorization: Bearer $(cat "$GH_TOKEN_FILE")"; R="https://api.github.com/repos/$GH_REPO"
read -r id sha < <(curl -s -H "$H" "$R/actions/runs?branch=$branch&per_page=10" | python3 -I -c '
import sys, json
runs = [r for r in json.load(sys.stdin)["workflow_runs"] if r["name"] == "Build"]
print(runs[0]["id"], runs[0]["head_sha"][:7]) if runs else print("", "")')
[ -n "$id" ] || { echo "no Build run for $branch" >&2; exit 1; }
for i in $(seq 1 90); do
  status=$(curl -s -H "$H" "$R/actions/runs/$id" | python3 -I -c 'import sys,json;d=json.load(sys.stdin);print(d["status"], d["conclusion"])')
  case "$status" in completed*) break;; esac; sleep 20
done
echo "run $id ($sha): $status" >&2
[ "$status" = "completed success" ] || exit 1
dest="$WORK_DIR/dl/$sha"; mkdir -p "$dest"
aid=$(curl -s -H "$H" "$R/actions/runs/$id/artifacts" | python3 -I -c 'import sys,json;print([a["id"] for a in json.load(sys.stdin)["artifacts"] if a["name"]=="mods-combined"][0])')
curl -sL -H "$H" -o "$dest/combined.zip" "$R/actions/artifacts/$aid/zip"
rm -rf "$dest/combined"; unzip -o -q "$dest/combined.zip" -d "$dest/combined"
echo "$dest/combined"
