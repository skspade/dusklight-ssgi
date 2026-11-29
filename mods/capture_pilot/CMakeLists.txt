# Capture Pilot - TEST-ONLY helper for headless captures. Deliberately NOT in the top-level
# CMakeLists: CI never builds it. Build it with tools/steamos/local_build.sh capture_pilot.
add_mod(capture_pilot
    FEATURES game
    SOURCES  src/mod.cpp
    MOD_JSON mod.json
)
