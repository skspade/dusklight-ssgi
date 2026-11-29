# Realtime Sun Shadows — game-linked (replays the game draw list into light-space shadow maps and
# hooks game functions). The mod SDK is configured once by the top-level CMakeLists.
add_mod(realtime_sun_shadows
    FEATURES game webgpu
    SOURCES  src/mod.cpp
    MOD_JSON mod.json
    RES_DIR  res
)

# Receiver normals come from the host's authored normal snapshot (common/gfx_normal_compat.h).
target_include_directories(realtime_sun_shadows PRIVATE ${CMAKE_SOURCE_DIR}/common)

# Optional: if the Celestial Orbit mod is loaded, follow the sun/moon path it retilts instead of
# the vanilla one (shared header carries the transform both sides apply).
target_include_directories(realtime_sun_shadows PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../celestial_orbit/include)
