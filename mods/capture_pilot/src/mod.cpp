// Capture Pilot - a TEST-ONLY helper for headless captures (tools/steamos/capture.sh). Not built by
// CI and never released: it is not in the top-level CMakeLists, so only
// `tools/steamos/local_build.sh capture_pilot` builds it.
//
// A headless run has no controller, so a cutscene stops at its first text box. This presses A on
// pad 1 for one game frame every `pressPeriod` frames, starting `pressStart` frames after the
// first pad read, which walks a cutscene through its dialogue on its own. After `pressCount`
// presses (0 = no limit) it stops, so the cutscene holds on one text box and one camera shot,
// and stills taken with different settings show the same frame. Each press is logged with its
// number and frame. It writes the game's pad snapshot after mDoCPd_c::read has filled it,
// exactly where a real press would land.
#include "m_Do/m_Do_controller_pad.h"
#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.h"

#include <cstdint>
#include <cstdio>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(HookService, svc_hook);

DEFINE_HOOK(&mDoCPd_c::read, PadRead);

namespace {

ConfigVarHandle g_cvarPeriod = 0;
ConfigVarHandle g_cvarStart = 0;
ConfigVarHandle g_cvarCount = 0;
int64_t g_frame = 0;
int64_t g_presses = 0;

int64_t get_int(ConfigVarHandle handle, int64_t fallback) {
    int64_t value = fallback;
    if (handle == 0 || svc_config->get_int(mod_ctx, handle, &value) != MOD_OK) {
        return fallback;
    }
    return value;
}

void on_pad_read_post(ModContext*, void*, void*, void*) {
    const int64_t frame = g_frame++;
    const int64_t period = get_int(g_cvarPeriod, 0);
    const int64_t start = get_int(g_cvarStart, 300);
    if (period <= 0 || frame < start || (frame - start) % period != 0) {
        return;
    }
    const int64_t count = get_int(g_cvarCount, 0);
    if (count > 0 && g_presses >= count) {
        return;
    }
    ++g_presses;
    char line[96];
    std::snprintf(line, sizeof(line), "press %lld at frame %lld", static_cast<long long>(g_presses),
        static_cast<long long>(frame));
    svc_log->info(mod_ctx, line);
    interface_of_controller_pad& pad = mDoCPd_c::getCpadInfo(PAD_1);
    pad.mButtonFlags |= PAD_BUTTON_A;
    pad.mPressedButtonFlags |= PAD_BUTTON_A;
}

ModResult register_int(const char* name, int64_t value, ConfigVarHandle& out, ModError* error) {
    ConfigVarDesc desc = CONFIG_VAR_DESC_INIT;
    desc.name = name;
    desc.type = CONFIG_VAR_INT;
    desc.default_int = value;
    if (svc_config->register_var(mod_ctx, &desc, &out) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register Capture Pilot option");
    }
    return MOD_OK;
}

}  // namespace

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
    ModResult result = register_int("pressPeriod", 0, g_cvarPeriod, error);
    if (result == MOD_OK) {
        result = register_int("pressStart", 300, g_cvarStart, error);
    }
    if (result == MOD_OK) {
        result = register_int("pressCount", 0, g_cvarCount, error);
    }
    if (result != MOD_OK) {
        return result;
    }
    if (mods::hook::add_post<PadRead>(svc_hook, on_pad_read_post) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "could not hook mDoCPd_c::read");
    }
    svc_log->info(mod_ctx, "Capture Pilot active (test-only)");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    return MOD_OK;
}
}
