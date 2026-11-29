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
// Labels: the north (Y) and south (A) labels keep their original relation to their button. The
// west (X) label is placed to the left of X, the way Y's label sits in the original layout, and
// the east (B) label is switched to left-aligned text for that draw and placed to the right of B,
// so neither runs back across the cluster.
//
// The global matrices computed during that draw keep the moved positions, so what the game draws
// afterwards from them (item counts, the button sparkle) follows the moved buttons.
//
// Game-linked (hooks two game functions); coupled to the pinned build. Both targets and every
// header used here are identical in v2.0.0 and v2.0.3.

#include "global.h"

#include "JSystem/J2DGraph/J2DPane.h"
#include "JSystem/J2DGraph/J2DScreen.h"
#include "JSystem/J2DGraph/J2DTextBox.h"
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

// The panes of one button, all children of `cont_n` in zelda_game_image.blo: the button itself,
// its item icon (A has none) and its action label.
enum PaneRole { kRoleButton = 0, kRoleItem, kRoleLabel, kRoleCount };

// Where a button's action label goes once the button has moved. Every label is a 67x21 pane
// holding five stacked text boxes (fill, outline and shadow layers) that are anchored at their
// top-right corner and right-aligned, so the text runs leftwards from the anchor.
enum LabelPlacement {
    kLabelFollow,  // keep the label's original relation to its button
    kLabelLeft,    // text ends just left of the button (how Y's label sits in the original layout)
    kLabelRight,   // text starts just right of the button (left-aligned for the draw)
};

struct ButtonGroup {
    const char* name;
    uint64_t tags[kRoleCount];
    float homeX;  // the button pane's authored position under cont_n (centre-based)
    float homeY;
    LabelPlacement label;
    float labelChildX;  // x of the label's text boxes inside the label pane (authored)
    uint64_t labelText[5];  // the label's text boxes, for kLabelRight
};

enum Button { kA = 0, kB, kX, kY, kButtonCount };

// Diamond slots: Y north, X west, B east, A south. North and south labels keep their original
// placement; west and east labels go on the outer side, away from the centre of the cluster.
const ButtonGroup kGroups[kButtonCount] = {
    {"A", {MULTI_CHAR('abtn_n'), 0, MULTI_CHAR('a_text_n')}, 4.0f, 10.0f, kLabelFollow, 8.0f, {}},
    {"B", {MULTI_CHAR('bbtn_n'), MULTI_CHAR('item_b_n'), MULTI_CHAR('b_text_n')}, -20.0f, 38.0f,
        kLabelRight, 8.0f,
        {MULTI_CHAR('cont_bt1'), MULTI_CHAR('cont_bt2'), MULTI_CHAR('cont_bt3'),
            MULTI_CHAR('cont_bt4'), MULTI_CHAR('cont_bt')}},
    {"X", {MULTI_CHAR('xbtn_n'), MULTI_CHAR('item_x_n'), MULTI_CHAR('x_text_n')}, 41.0f, 7.0f,
        kLabelLeft, 28.0f, {}},
    {"Y", {MULTI_CHAR('ybtn_n'), MULTI_CHAR('item_y_n'), MULTI_CHAR('y_text_n')}, -9.0f, -26.0f,
        kLabelFollow, 8.0f, {}},
};

// The original relation of Y's label to the Y button (y_text_n minus ybtn_n, text boxes at x 8):
// the text's right edge sits 10 units left of the button centre, vertically centred on it.
constexpr float kLabelLeftDX = -18.0f;
constexpr float kLabelDY = -2.0f;
constexpr float kLabelGap = 20.0f;        // from "ends 10 left of centre" to "starts 10 right"
constexpr float kTextBoxWidth = 200.0f;   // authored width of every label text box

constexpr uint16_t kTextBoxTypeId = 19;   // J2DTextBox::getTypeID()
constexpr uint8_t kHBindMask = 0x0C;      // J2DTextBox::mFlags bits 2-3: horizontal binding
constexpr uint8_t kHBindLeft = 2 << 2;    // HBIND_LEFT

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
J2DPane* g_panes[kButtonCount][kRoleCount] = {};
J2DTextBox* g_text[kButtonCount][5] = {};
bool g_cacheValid = false;

// State saved by the pre-hook and restored by the post-hook.
J2DScreen* g_appliedScreen = nullptr;
float g_savedX[kButtonCount][kRoleCount] = {};
float g_savedY[kButtonCount][kRoleCount] = {};
uint8_t g_savedFlags[kButtonCount][5] = {};

bool g_loggedLayout = false;

void log_info(const char* message) {
    svc_log->info(mod_ctx, message);
}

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

bool missing_pane(const char* button, const char* what) {
    char message[160];
    std::snprintf(message, sizeof(message),
        "button_layout: HUD %s for button %s not found; leaving the layout alone", what, button);
    svc_log->warn(mod_ctx, message);
    return false;
}

// Looks up every pane of every group in `screen`. All-or-nothing: a layout that lacks any of
// them is not the one this mod was written against, so nothing is moved.
bool build_cache(J2DScreen* screen) {
    g_cachedScreen = screen;
    g_cacheValid = false;
    for (int b = 0; b < kButtonCount; b++) {
        const ButtonGroup& group = kGroups[b];
        for (int role = 0; role < kRoleCount; role++) {
            g_panes[b][role] = nullptr;
            if (group.tags[role] == 0) {
                continue;
            }
            g_panes[b][role] = screen->search(group.tags[role]);
            if (g_panes[b][role] == nullptr) {
                return missing_pane(group.name, "pane");
            }
        }
        for (int t = 0; t < 5; t++) {
            g_text[b][t] = nullptr;
            if (group.labelText[t] == 0) {
                continue;
            }
            J2DPane* pane = screen->search(group.labelText[t]);
            if (pane == nullptr || pane->getTypeID() != kTextBoxTypeId) {
                return missing_pane(group.name, "label text box");
            }
            g_text[b][t] = static_cast<J2DTextBox*>(pane);
        }
    }
    g_cacheValid = true;

    if (!g_loggedLayout) {
        // Diagnostic: the live positions and label scales this mod starts from. If the button
        // positions disagree with kGroups[].home*, the offsets are wrong for this disc.
        g_loggedLayout = true;
        for (int b = 0; b < kButtonCount; b++) {
            const J2DPane* button = g_panes[b][kRoleButton];
            const J2DPane* label = g_panes[b][kRoleLabel];
            char message[160];
            std::snprintf(message, sizeof(message),
                "button_layout: %s button at (%.1f, %.1f), label at (%.1f, %.1f) scale %.2f",
                kGroups[b].name, button->getTranslateX(), button->getTranslateY(),
                label->getTranslateX(), label->getTranslateY(), label->getScaleX());
            log_info(message);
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

    for (int b = 0; b < kButtonCount; b++) {
        const ButtonGroup& group = kGroups[b];
        for (int role = 0; role < kRoleCount; role++) {
            if (J2DPane* pane = g_panes[b][role]) {
                g_savedX[b][role] = pane->getTranslateX();
                g_savedY[b][role] = pane->getTranslateY();
            }
        }

        // The button and its item keep their relation; the button's live position already
        // includes whatever the game applied this frame (talk mode, tuning offsets).
        const float buttonX = g_savedX[b][kRoleButton] + g_offsetX[b];
        const float buttonY = g_savedY[b][kRoleButton] + g_offsetY[b];
        g_panes[b][kRoleButton]->translate(buttonX, buttonY);
        if (J2DPane* item = g_panes[b][kRoleItem]) {
            item->translate(g_savedX[b][kRoleItem] + g_offsetX[b],
                g_savedY[b][kRoleItem] + g_offsetY[b]);
        }

        J2DPane* label = g_panes[b][kRoleLabel];
        const float childShift = group.labelChildX - 8.0f;  // relative to Y's label layout
        switch (group.label) {
        case kLabelFollow:
            label->translate(g_savedX[b][kRoleLabel] + g_offsetX[b],
                g_savedY[b][kRoleLabel] + g_offsetY[b]);
            break;
        case kLabelLeft:
            label->translate(buttonX + kLabelLeftDX - childShift, buttonY + kLabelDY);
            break;
        case kLabelRight:
            label->translate(buttonX + kLabelLeftDX - childShift + kLabelGap +
                    kTextBoxWidth * label->getScaleX(),
                buttonY + kLabelDY);
            for (int t = 0; t < 5; t++) {
                if (J2DTextBox* text = g_text[b][t]) {
                    g_savedFlags[b][t] = text->mFlags;
                    text->mFlags = static_cast<uint8_t>((text->mFlags & ~kHBindMask) | kHBindLeft);
                }
            }
            break;
        }
    }
    g_appliedScreen = screen;
    return HOOK_CONTINUE;
}

void restore_panes() {
    if (g_appliedScreen == nullptr) {
        return;
    }
    for (int b = 0; b < kButtonCount; b++) {
        for (int role = 0; role < kRoleCount; role++) {
            if (J2DPane* pane = g_panes[b][role]) {
                pane->translate(g_savedX[b][role], g_savedY[b][role]);
            }
        }
        if (kGroups[b].label == kLabelRight) {
            for (int t = 0; t < 5; t++) {
                if (J2DTextBox* text = g_text[b][t]) {
                    text->mFlags = g_savedFlags[b][t];
                }
            }
        }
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
    g_cvarDiamond = 0;
    g_cvarSpacing = 0;
    return MOD_OK;
}
}
