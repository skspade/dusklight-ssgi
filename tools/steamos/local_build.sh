#!/bin/bash
# local_build.sh <mod> [<mod>...] - build mods for linux-x86_64 on this machine, without CI.
#
# The SteamOS PC has no compiler, but it has rootless podman. This builds the named mods in a
# throwaway Ubuntu 24.04 container (CI's Linux leg: g++, CMake, RelWithDebInfo, the pinned SDK)
# from a copy of the committed tree (git archive HEAD), so uncommitted edits are NOT built.
# The result is a linux-x86_64-only .dusk per mod, enough to test on this machine; release builds
# still come from CI (all platforms, merged).
#
# Output: $LOCAL_BUILD_DIR/build/mods/<mod>.dusk (default dir: ~/Projects/ssilvb-phase2/local-build).
# The build dir and the fetched Dusklight tree are kept between runs, so rebuilds are quick.
set -euo pipefail
[ $# -ge 1 ] || { echo "usage: $0 <mod> [<mod>...]" >&2; exit 1; }
repo="$(cd "$(dirname "$0")/../.." && pwd)"
work="${LOCAL_BUILD_DIR:-$HOME/Projects/ssilvb-phase2/local-build}"
version=$(sed -n 's/.*set(DUSKLIGHT_VERSION "\([^"]*\)").*/\1/p' "$repo/CMakeLists.txt" | tail -1)

mkdir -p "$work/src"
rm -rf "$work/src/mods" "$work/src/common" "$work/src/cmake"
git -C "$repo" archive HEAD cmake common mods | tar -x -C "$work/src"
{
    echo 'cmake_minimum_required(VERSION 3.26)'
    echo 'set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type")'
    echo 'project(dusklight_mods CXX)'
    echo "set(DUSKLIGHT_VERSION \"$version\")"
    echo 'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchDusklight.cmake")'
    echo 'add_subdirectory("${DUSKLIGHT_DIR}/sdk" dusklight-sdk EXCLUDE_FROM_ALL)'
    for mod in "$@"; do echo "add_subdirectory(mods/$mod)"; done
} > "$work/src/CMakeLists.txt"

podman run --rm -v "$work/src:/src:Z" docker.io/library/ubuntu:24.04 bash -c '
    set -e
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq >/dev/null
    apt-get install -y -qq g++ cmake ninja-build git python3 ca-certificates >/dev/null 2>&1
    cd /src
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
    status=0
    cmake --build build > build/build.log 2>&1 || status=$?
    # The SDK macros emit a harmless no_sanitize warning per record; show everything else.
    grep -v -E "no_sanitize|in expansion of macro|^ +[0-9]* \||^In file included" build/build.log || true
    exit $status'
ls -l "$work/src/build/mods/"*.dusk
