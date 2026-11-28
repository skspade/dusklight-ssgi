# Contact Shadows — Bend Studio's screen-space sun/moon shadows, split out of the unreleased
# Realtime Sun Shadows mod. Game-linked only to read the sun position (g_env_light) and the indoor
# flag; it installs no hooks. The mod SDK is configured once by the top-level CMakeLists.
add_mod(contact_shadows
    FEATURES game webgpu
    SOURCES  src/mod.cpp
    MOD_JSON mod.json
    RES_DIR  res
)

target_include_directories(contact_shadows PRIVATE ${CMAKE_SOURCE_DIR}/common)
