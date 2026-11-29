# Diamond Button Layout: draws the HUD's A/B/X/Y cluster in the Steam Controller / Xbox diamond
# (game-linked: hooks dMeter2Draw_c::draw and J2DScreen::draw). No shaders, no webgpu. The mod SDK
# is configured once by the top-level CMakeLists.
add_mod(button_layout
    FEATURES game
    SOURCES  src/mod.cpp
    MOD_JSON mod.json
)
