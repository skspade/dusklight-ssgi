// Diamond Button Layout: redraws the upper-right button cluster with A, B, X and Y in the
// positions they have on a Steam Controller, Steam Deck or Xbox-style pad (Y north, X west,
// B east, A south) instead of the GameCube arrangement (big A in the middle, B lower left,
// X right, Y top).
//
// Only positions change. Which button does what is untouched, and on these pads the letters
// already match: with Dusklight's default mapping for a Steam Controller (an "unknown" SDL pad),
// physical A/B/X/Y press GameCube A/B/X/Y (docs/research/steam-controller-glyphs.md).
//
// How it moves the buttons. The cluster lives in the HUD screen zelda_game_image.blo under the
// pane `cont_n`, and each button is several sibling panes there: the button itself, its item
// icon and its action label (pane tree read from the disc's main2D.arc). The game places those
// panes every frame through CPaneMgr::paneTrans, and several only when a tuning value changes, so
// a permanent move would either be overwritten or accumulate. Instead this mod shifts the panes
// for exactly one call, the HUD screen's J2DScreen::draw, and puts every translation back right
// after it:
//
//   - pre-hook on dMeter2Draw_c::draw: remember which J2DScreen is the HUD screen (this frame);
//   - pre-hook on J2DScreen::draw for that screen: save each pane's translation, add the offset;
//   - post-hook on J2DScreen::draw: restore the saved translations.
//
// The global matrices computed during that draw keep the moved positions, so what the game draws
// afterwards from them (item counts, the button sparkle) follows the moved buttons.
//
// Game-linked (hooks two game functions); coupled to the pinned build. Both targets and every
// header used here are identical in v2.0.0 and v2.0.3.

#include "global.h"

#include "JSystem/J2DGraph/J2DPane.h"
#include "JSystem/J2DGraph/J2DScreen.h"
#include "d/d_meter2_draw.h"
#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.h"
#include "mods/svc/ui.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_SERVICE(HookService, svc_hook);

namespace {

DEFINE_HOOK(&dMeter2Draw_c::draw, MeterDraw);
DEFINE_HOOK(&J2DScreen::draw, ScreenDraw);

// One button: the panes that move together and where the button pane sits in the authored layout
// (its translation under cont_n, centre-based, from zelda_game_image.blo).
struct ButtonGroup {
    const char* name;
    uint64_t tags[3];
    float homeX;
    float homeY;
};

enum Button { kA = 0, kB, kX, kY, kButtonCount };

const ButtonGroup kGroups[kButtonCount] = {
    {"A", {MULTI_CHAR('abtn_n'), MULTI_CHAR('a_text_n'), 0}, 4.0f, 10.0f},
    {"B", {MULTI_CHAR('bbtn_n'), MULTI_CHAR('item_b_n'), MULTI_CHAR('b_text_n')}, -20.0f, 38.0f},
    {"X", {MULTI_CHAR('xbtn_n'), MULTI_CHAR('item_x_n'), MULTI_CHAR('x_text_n')}, 41.0f, 7.0f},
    {"Y", {MULTI_CHAR('ybtn_n'), MULTI_CHAR('item_y_n'), MULTI_CHAR('y_text_n')}, -9.0f, -26.0f},
};

constexpr int kMaxPanes = kButtonCount * 3;

// Centre of the diamond: the centre of the ornamental ring (`uzu_n`) the GameCube layout wraps
// around A, so the four buttons sit evenly around it.
constexpr float kCenterX = 3.0f;
constexpr float kCenterY = 11.0f;

constexpr int kDefaultSpacing = 40;
constexpr int kMinSpacing = 25;
constexpr int kMaxSpacing = 60;

ConfigVarHandle g_cvarDiamond = 0;
ConfigVarHandle g_cvarSpacing = 0;

// Game thread only (mod_update and the hooks).
bool g_active = true;
float g_offsetX[kButtonCount] = {};
float g_offsetY[kButtonCount] = {};

J2DScreen* g_meterScreen = nullptr;  // set for the duration of dMeter2Draw_c::draw

// Panes looked up once per screen instance (the HUD screen is rebuilt on some scene loads).
J2DScreen* g_cachedScreen = nullptr;
J2DPane* g_panes[kMaxPanes] = {};
int g_paneButton[kMaxPanes] = {};
int g_paneCount = 0;
bool g_cacheValid = false;

// Translations saved by the pre-hook and restored by the post-hook.
J2DScreen* g_appliedScreen = nullptr;
float g_savedX[kMaxPanes] = {};
float g_savedY[kMaxPanes] = {};

bool g_loggedLayout = false;

bool get_bool_option(ConfigVarHandle handle, bool fallback) {
    bool value = fallback;
    if (handle == 0 || svc_config->get_bool(mod_ctx, handle, &value) != MOD_OK) {
        return fallback;
    }
    return value;
}

int get_int_option(ConfigVarHandle handle, int fallback) {
    int64_t value = fallback;
    if (handle == 0 || svc_config->get_int(mod_ctx, handle, &value) != MOD_OK) {
        return fallback;
    }
    return static_cast<int>(value);
}

void refresh_state() {
    g_active = get_bool_option(g_cvarDiamond, true);
    const float r = static_cast<float>(
        std::clamp(get_int_option(g_cvarSpacing, kDefaultSpacing), kMinSpacing, kMaxSpacing));

    float targetX[kButtonCount];
    float targetY[kButtonCount];
    targetX[kY] = kCenterX;     targetY[kY] = kCenterY - r;  // north
    targetX[kA] = kCenterX;     targetY[kA] = kCenterY + r;  // south
    targetX[kX] = kCenterX - r; targetY[kX] = kCenterY;      // west
    targetX[kB] = kCenterX + r; targetY[kB] = kCenterY;      // east

    for (int i = 0; i < kButtonCount; i++) {
        g_offsetX[i] = targetX[i] - kGroups[i].homeX;
        g_offsetY[i] = targetY[i] - kGroups[i].homeY;
    }
}

// Looks up every pane of every group in `screen`. All-or-nothing: a layout that lacks any of
// them is not the one this mod was written against, so nothing is moved.
bool build_cache(J2DScreen* screen) {
    g_cachedScreen = screen;
    g_paneCount = 0;
    g_cacheValid = false;
    for (int b = 0; b < kButtonCount; b++) {
        for (uint64_t tag : kGroups[b].tags) {
            if (tag == 0) {
                continue;
            }
            J2DPane* pane = screen->search(tag);
            if (pane == nullptr) {
                char message[128];
                std::snprintf(message, sizeof(message),
                    "button_layout: HUD pane for button %s not found; leaving the layout alone",
                    kGroups[b].name);
                svc_log->warn(mod_ctx, message);
                return false;
            }
            g_panes[g_paneCount] = pane;
            g_paneButton[g_paneCount] = b;
            g_paneCount++;
        }
    }
    g_cacheValid = true;

    if (!g_loggedLayout) {
        // Diagnostic: the authored button positions this mod assumes, as the game sees them. If
        // these disagree with kGroups[].home*, the offsets are wrong for this disc.
        g_loggedLayout = true;
        for (int i = 0; i < g_paneCount; i++) {
            const J2DPane* pane = g_panes[i];
            char message[128];
            std::snprintf(message, sizeof(message), "button_layout: %s pane %d at (%.1f, %.1f)",
                kGroups[g_paneButton[i]].name, i, pane->getTranslateX(), pane->getTranslateY());
            svc_log->info(mod_ctx, message);
        }
    }
    return true;
}

HookAction on_meter_draw_pre(ModContext*, void* args, void*, void*) {
    dMeter2Draw_c* self = mods::arg<dMeter2Draw_c*>(args, 0);
    g_meterScreen = self != nullptr ? self->getMainScreenPtr() : nullptr;
    return HOOK_CONTINUE;
}

void on_meter_draw_post(ModContext*, void*, void*, void*) {
    g_meterScreen = nullptr;
}

HookAction on_screen_draw_pre(ModContext*, void* args, void*, void*) {
    J2DScreen* screen = mods::arg<J2DScreen*>(args, 0);
    if (!g_active || screen == nullptr || screen != g_meterScreen || g_appliedScreen != nullptr) {
        return HOOK_CONTINUE;
    }
    if (screen != g_cachedScreen && !build_cache(screen)) {
        return HOOK_CONTINUE;
    }
    if (!g_cacheValid) {
        return HOOK_CONTINUE;
    }

    for (int i = 0; i < g_paneCount; i++) {
        J2DPane* pane = g_panes[i];
        const int b = g_paneButton[i];
        g_savedX[i] = pane->getTranslateX();
        g_savedY[i] = pane->getTranslateY();
        pane->translate(g_savedX[i] + g_offsetX[b], g_savedY[i] + g_offsetY[b]);
    }
    g_appliedScreen = screen;
    return HOOK_CONTINUE;
}

void restore_panes() {
    if (g_appliedScreen == nullptr) {
        return;
    }
    for (int i = 0; i < g_paneCount; i++) {
        g_panes[i]->translate(g_savedX[i], g_savedY[i]);
    }
    g_appliedScreen = nullptr;
}

void on_screen_draw_post(ModContext*, void* args, void*, void*) {
    if (g_appliedScreen != nullptr && mods::arg<J2DScreen*>(args, 0) == g_appliedScreen) {
        restore_panes();
    }
}

// ---------------------------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------------------------
ModResult build_panel(ModContext*, UiElementHandle panel, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, panel, "Button Cluster");

    UiControlDesc toggle = UI_CONTROL_DESC_INIT;
    toggle.kind = UI_CONTROL_TOGGLE;
    toggle.label = "Diamond Layout";
    toggle.help_rml =
        "Places Y on top, X on the left, B on the right and A at the bottom, as on a Steam "
        "Controller, Steam Deck or Xbox pad. Off draws the GameCube arrangement. Only the "
        "picture moves; the buttons do the same things.";
    toggle.binding = UI_BINDING_CONFIG_VAR;
    toggle.config_var = g_cvarDiamond;
    svc_ui->pane_add_control(mod_ctx, panel, &toggle, nullptr);

    UiControlDesc spacing = UI_CONTROL_DESC_INIT;
    spacing.kind = UI_CONTROL_NUMBER;
    spacing.label = "Button Spacing";
    spacing.help_rml = "Distance of each button from the centre of the cluster.";
    spacing.binding = UI_BINDING_CONFIG_VAR;
    spacing.config_var = g_cvarSpacing;
    spacing.min = kMinSpacing;
    spacing.max = kMaxSpacing;
    spacing.step = 1;
    svc_ui->pane_add_control(mod_ctx, panel, &spacing, nullptr);
    return MOD_OK;
}

}  // namespace

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
    // Never name a config var "enabled": the host reserves it for the mod manager's checkbox.
    ConfigVarDesc diamondDesc = CONFIG_VAR_DESC_INIT;
    diamondDesc.name = "diamondLayout";
    diamondDesc.type = CONFIG_VAR_BOOL;
    diamondDesc.default_bool = true;
    if (svc_config->register_var(mod_ctx, &diamondDesc, &g_cvarDiamond) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register diamondLayout option");
    }

    ConfigVarDesc spacingDesc = CONFIG_VAR_DESC_INIT;
    spacingDesc.name = "buttonSpacing";
    spacingDesc.type = CONFIG_VAR_INT;
    spacingDesc.default_int = kDefaultSpacing;
    if (svc_config->register_var(mod_ctx, &spacingDesc, &g_cvarSpacing) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register buttonSpacing option");
    }

    refresh_state();

    // All hooks or none: a missing post-hook would leave the panes shifted for good.
    if (mods::hook::add_pre<MeterDraw>(svc_hook, on_meter_draw_pre) != MOD_OK ||
        mods::hook::add_post<MeterDraw>(svc_hook, on_meter_draw_post) != MOD_OK ||
        mods::hook::add_pre<ScreenDraw>(svc_hook, on_screen_draw_pre) != MOD_OK ||
        mods::hook::add_post<ScreenDraw>(svc_hook, on_screen_draw_post) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to hook the HUD draw");
    }

    UiModsPanelDesc panelDesc = UI_MODS_PANEL_DESC_INIT;
    panelDesc.build = build_panel;
    svc_ui->register_mods_panel(mod_ctx, &panelDesc);

    svc_log->info(mod_ctx, "button_layout ready (diamond A/B/X/Y cluster)");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    refresh_state();
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    restore_panes();
    g_meterScreen = nullptr;
    g_cachedScreen = nullptr;
    g_cacheValid = false;
    g_paneCount = 0;
    g_cvarDiamond = 0;
    g_cvarSpacing = 0;
    return MOD_OK;
}
}
