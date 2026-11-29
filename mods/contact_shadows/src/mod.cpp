// Contact Shadows - short screen-space sun and moon shadows from everything on screen, including
// the world geometry (signs, fences, posts, rocks) whose lighting the game bakes.
//
// This is the screen-space half of the unreleased Realtime Sun Shadows mod, split out on its own:
// Bend Studio's Days Gone screen-space shadows (Apache-2.0, res/licenses/) trace the depth
// snapshot toward the projected sun, and a multiply composite darkens what the trace finds
// occluded. There is no shadow map, no draw-list replay and no hook: the mod is game-linked only
// to read the sun's position (g_env_light) and the indoor flag, both on the game thread.
//
// Per frame, at GFX_STAGE_SCENE_AFTER_OPAQUE (game thread): read the sun or moon direction,
// resolve depth, push one compute task (up to 8 Bend dispatches into a mod-owned visibility
// texture), then push the multiply composite into the scene pass. A selected debug view replaces
// the composite and is drawn at GFX_STAGE_FRAME_AFTER_HUD. The compute and draw callbacks run on
// the render worker with only their payload and wgpu calls.

#include "global.h"

#include "bend_sss_cpu.h"

#include "d/d_com_inf_game.h"
#include "d/actor/d_a_player.h"
#include "d/d_kankyo.h"
#include "mods/service.hpp"
#include "mods/svc/camera.h"
#include "mods/svc/config.h"
#include "mods/svc/gfx.h"

#include "gfx_normal_compat.h"
#include "gfx_scene_pass.h"
#include "mods/svc/log.h"
#include "mods/svc/resource.h"
#include "mods/svc/ui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <type_traits>
#include <utility>
#include <vector>
#include <webgpu/webgpu.h>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(ResourceService, svc_resource);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_SERVICE(GfxService, svc_gfx);
IMPORT_SERVICE(CameraService, svc_camera);

namespace {

ConfigVarHandle g_cvarEnabled = 0;
ConfigVarHandle g_cvarStrength = 0;
ConfigVarHandle g_cvarMoonStrength = 0;
ConfigVarHandle g_cvarLength = 0;
ConfigVarHandle g_cvarLengthFar = 0;
ConfigVarHandle g_cvarLengthRampStart = 0;
ConfigVarHandle g_cvarLengthRampEnd = 0;
ConfigVarHandle g_cvarThickness = 0;
ConfigVarHandle g_cvarEdgeThreshold = 0;
ConfigVarHandle g_cvarContrast = 0;
ConfigVarHandle g_cvarIgnoreEdges = 0;
ConfigVarHandle g_cvarBias = 0;
ConfigVarHandle g_cvarDistanceFade = 0;
ConfigVarHandle g_cvarFadeStart = 0;
ConfigVarHandle g_cvarFadeEnd = 0;
ConfigVarHandle g_cvarTint = 0;
ConfigVarHandle g_cvarIndoorDisable = 0;
ConfigVarHandle g_cvarFacingOnly = 0;
ConfigVarHandle g_cvarTerminator = 0;
ConfigVarHandle g_cvarLightLog = 0;
ConfigVarHandle g_cvarDaytimeOverride = 0;
ConfigVarHandle g_cvarLightSurvey = 0;
ConfigVarHandle g_cvarPointLights = 0;
ConfigVarHandle g_cvarPointStrength = 0;
ConfigVarHandle g_cvarMaxPointLights = 0;
ConfigVarHandle g_cvarPointLift = 0;
ConfigVarHandle g_cvarPointIgnore = 0;
ConfigVarHandle g_cvarPreferFront = 0;
ConfigVarHandle g_cvarSmoothReach = 0;
ConfigVarHandle g_cvarCycleStart = 0;
ConfigVarHandle g_cvarCyclePeriod = 0;
ConfigVarHandle g_cvarGpuTiming = 0;
ConfigVarHandle g_cvarFalloffStart = 0;
ConfigVarHandle g_cvarFalloffEnd = 0;
ConfigVarHandle g_cvarCycleBNoFixes = 0;
ConfigVarHandle g_cvarCycleBStrength = 0;
ConfigVarHandle g_cvarCycleBFalloffStart = 0;
ConfigVarHandle g_cvarCycleBFalloffEnd = 0;
ConfigVarHandle g_cvarRelightSun = 0;
ConfigVarHandle g_cvarRelightPoint = 0;
ConfigVarHandle g_cvarCycleBRelightSun = 0;
ConfigVarHandle g_cvarCycleBRelightPoint = 0;
ConfigVarHandle g_cvarCycleMaskView = 0;
ConfigVarHandle g_cvarLongShadows = 0;
ConfigVarHandle g_cvarLongScale = 0;
ConfigVarHandle g_cvarLongStrength = 0;
ConfigVarHandle g_cvarCycleBNoLong = 0;
ConfigVarHandle g_cvarLongBias = 0;
ConfigVarHandle g_cvarLongIgnoreEdges = 0;
ConfigVarHandle g_cvarSunEffects = 0;
ConfigVarHandle g_cvarDebugView = 0;

GfxComputeTypeHandle g_computeType = 0;
GfxDrawTypeHandle g_drawType = 0;
GfxStageHookHandle g_afterOpaqueHook = 0;
GfxStageHookHandle g_afterHudHook = 0;
UiWindowHandle g_controlsWindow = 0;

ResourceBuffer g_sssSource = RESOURCE_BUFFER_INIT;
ResourceBuffer g_downsampleSource = RESOURCE_BUFFER_INIT;
WGPUComputePipeline g_downsamplePipeline = nullptr;
WGPUBindGroupLayout g_downsampleLayout = nullptr;
ResourceBuffer g_compositeSource = RESOURCE_BUFFER_INIT;

GfxDeviceInfo g_deviceInfo = GFX_DEVICE_INFO_INIT;
WGPUComputePipeline g_sssPipeline = nullptr;
WGPUBindGroupLayout g_sssLayout = nullptr;
WGPURenderPipeline g_compositePipeline = nullptr;
WGPURenderPipeline g_compositeDebugPipeline = nullptr;
WGPUBindGroupLayout g_compositeLayout = nullptr;
WGPUBindGroupLayout g_compositeDebugLayout = nullptr;
// Identity of the scene pass the composite pipelines were built for; see ensure_composite_pipelines.
uint64_t g_sceneLayoutKey = 0;
bool g_sceneLayoutValid = false;

// Visibility target (screen-sized, 1 = lit), recreated when the render size changes. Old targets
// are kept for 4 frames before release, because payloads holding their views may still be in
// flight on the render worker.
struct SssTarget {
    uint32_t width = 0;
    uint32_t height = 0;
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
};
// Slot 0 is the sun or moon trace; slots 1 and 2 are the point lights (torches, fires, lantern).
constexpr int kMaxPointLights = 2;
// Slot 3 is the long-shadow trace (sun, low resolution); slot 4 the low-resolution depth it reads.
constexpr int kLongTarget = 1 + kMaxPointLights;
constexpr int kLowDepthTarget = kLongTarget + 1;
constexpr int kTargetCount = kLowDepthTarget + 1;
SssTarget g_targets[kTargetCount];
struct RetiredTarget {
    SssTarget target;
    int framesLeft = 0;
};
std::vector<RetiredTarget> g_retiredTargets;

bool g_loggedIndoor = false;
bool g_lastIndoor = false;
uint64_t g_frameCount = 0;
std::chrono::steady_clock::time_point g_cycleClock{};
bool g_cycleClockStarted = false;
int g_lastCyclePhase = -2;
uint64_t g_timingFrame = 0;
int g_lastLightKind = -1;  // -1 = none logged yet, 0 = sun, 1 = moon
float g_lastLightCoordinate[4] = {};  // Bend light coordinate of the last trace, for the log

// Mirror of the WGSL SssUniforms struct (keep in sync with res/bend_sss.wgsl). One slot is pushed
// per Bend dispatch: the light coordinate and tuning are shared, the wave offset is per dispatch.
struct SssUniforms {
    float light_coordinate[4];
    int32_t wave_offset[2];
    float surface_thickness;
    float bilinear_threshold;
    float shadow_contrast;
    uint32_t ignore_edge_pixels;
    uint32_t debug_mode;
    float receiver_bias;
    float range_falloff;      // 1 / near shadow length (0 = full 60px trace)
    float range_falloff_far;  // 1 / far shadow length, reached at length_ramp_end
    float length_ramp_start;  // world distance where the near->far length ramp begins
    float length_ramp_end;    // world distance where the far length is reached
    float world_from_proj[16];  // scene depth unproject, for the receiver's camera distance
    float camera_eye[3];
    float length_ramp_enabled;  // 1 = ramp the shadow length by receiver camera distance
    float ignore_light_px;      // samples nearer the light than this (pixels) cast nothing
    float pad[3];
};
static_assert(sizeof(SssUniforms) == 160);
static_assert(sizeof(SssUniforms) % 16 == 0);

// Mirror of the WGSL Uniforms struct in res/composite.wgsl.
struct CompositeUniforms {
    float world_from_proj[16];
    float camera_eye[3];
    float strength;
    float tint[3];
    float tint_strength;
    float light_view[3];  // direction toward the light in view space (the authored normals' space)
    float facing_band;
    float fade_start;
    float fade_end;
    uint32_t debug_mode;
    uint32_t has_normals;
    // Light Markers debug view (debug_mode 4): projected game point lights.
    uint32_t marker_count;
    uint32_t marker_pad[3];
    float markers[16][4];      // pixel x, pixel y, core radius px, reach radius px
    float marker_info[16][4];  // colour rgb (peak-normalized), light NDC depth
    // Point lights (torches, fires, the lantern).
    float view_from_world[16];
    float point_lights[kMaxPointLights][4];  // world position, reach (the game's mPow)
    float point_params[kMaxPointLights][4];  // strength, traced, falloff start, end (x reach)
    uint32_t sun_active;                     // 1 = the sun/moon trace ran this frame
    uint32_t cycle_marker;  // test cycle: squares drawn at the top centre to identify the phase
    uint32_t far_active;  // 1 = the long-shadow trace ran this frame
    float far_strength;   // long-shadow darkening (sun strength x Long Strength)
    // Relight: directional light from the sun/moon and from up to kMaxRelightLights flames,
    // applied with the authored normals on top of the game's baked lighting.
    float relight_lights[8][4];   // world position, reach
    float relight_colors[8][4];   // colour (peak-normalized), unused
    float relight_sun_color[4];   // key colour, sun/moon strength (horizon fade baked in)
    float relight_back_color[4];  // away-side darkening (1 - 0.5 x sky tint), ground n.l
    float relight_params[4];      // point strength, falloff start, falloff end (x reach), count
};
static_assert(sizeof(CompositeUniforms) == 1104);
static_assert(sizeof(CompositeUniforms) % 16 == 0);

struct ComputePayload {
    WGPUTextureView sceneDepth;  // frame-pooled
    WGPUTextureView shadowOut;   // mod-owned visibility target
    uint32_t uniformSize;
    uint32_t dispatchCount;       // <= 8 (Bend::DispatchList capacity)
    uint32_t uniformOffsets[8];   // one uniform slot per dispatch
    uint32_t workgroupsYZ[8][2];  // dispatch X is always the 64-group wavefront dimension
    uint32_t timedSlot;           // GPU timing: query slot (target index), or kNotTimed
    uint32_t downsample;          // 1 = depth downsample: sceneDepth -> shadowOut (low-res depth)
};
constexpr uint32_t kNotTimed = 0xFFFFFFFFu;
static_assert(sizeof(ComputePayload) <= GFX_INLINE_DRAW_PAYLOAD_SIZE);
static_assert(std::is_trivially_copyable_v<ComputePayload>);

struct DrawPayload {
    WGPUTextureView sceneDepth;    // frame-pooled
    WGPUTextureView screenShadow;  // mod-owned visibility target
    WGPUTextureView sceneNormal;   // frame-pooled normal snapshot, or the depth view as a stand-in
    WGPUTextureView sceneColor;    // frame-pooled colour snapshot (Light Markers), else depth view
    WGPUTextureView pointShadow[kMaxPointLights];  // point-light visibility, else depth view
    WGPUTextureView longShadow;    // long-shadow visibility (low res), else depth view
    WGPUTextureView lowDepth;      // its low-res depth, else depth view
    uint32_t uniform_offset;
    uint32_t uniform_size;
    uint32_t debug_view;
};
static_assert(sizeof(DrawPayload) <= GFX_INLINE_DRAW_PAYLOAD_SIZE);
static_assert(std::is_trivially_copyable_v<DrawPayload>);

// A debug view is staged by the SCENE_AFTER_OPAQUE hook and drawn at FRAME_AFTER_HUD, so nothing
// drawn later in the frame covers it. Game thread only.
DrawPayload g_pendingDebugDraw{};
// Test-cycle phase marker, drawn after everything else (see stage_cycle_marker).
DrawPayload g_pendingMarkerDraw{};
bool g_markerDrawPending = false;
bool g_debugDrawPending = false;

int64_t get_int_option(ConfigVarHandle handle, int64_t fallback) {
    int64_t value = fallback;
    if (handle == 0 || svc_config->get_int(mod_ctx, handle, &value) != MOD_OK) {
        return fallback;
    }
    return value;
}

bool get_bool_option(ConfigVarHandle handle, bool fallback) {
    bool value = fallback;
    if (handle == 0 || svc_config->get_bool(mod_ctx, handle, &value) != MOD_OK) {
        return fallback;
    }
    return value;
}

// ---- Sun and moon -------------------------------------------------------------------------------
// dScnKy_env_light_c::setSunpos (d_kankyo.cpp) places the sun at camera eye + offset(sun_angle)
// and the moon at offset(moon_angle) with moon_time = daytime + 180. These mirror it so the
// direction is exact whatever order the game's own update ran in this frame.

constexpr float kSunMoonDistance = 80000.0f;
constexpr float kSunMoonZDistance = -48000.0f;
constexpr float kDegToRad = 3.14159265358979f / 180.0f;

float wrap_daytime(float daytime) {
    if (!std::isfinite(daytime)) {
        return 180.0f;
    }
    float wrapped = std::fmod(daytime, 360.0f);
    if (wrapped < 0.0f) {
        wrapped += 360.0f;
    }
    return wrapped;
}

// The game's get_parcent.
float daytime_percent(float max, float min, float value) {
    const float range = max - min;
    if (range == 0.0f) {
        return 1.0f;
    }
    const float percent = 1.0f - ((max - value) / range);
    return percent < 1.0f ? percent : 1.0f;
}

float sun_moon_angle(float daytime) {
    daytime = wrap_daytime(daytime);
    if (daytime >= 90.0f && daytime <= 270.0f) {
        return daytime_percent(270.0f, 90.0f, daytime) * 150.0f + 105.0f;
    }
    float angle = daytime;
    if (angle < 90.0f) {
        angle += 360.0f;
    }
    angle = daytime_percent(450.0f, 270.0f, angle) * 210.0f + 255.0f;
    if (angle > 360.0f) {
        angle -= 360.0f;
    }
    return angle;
}

void sun_moon_offset(float daytime, float out[3]) {
    const float angle = sun_moon_angle(daytime) * kDegToRad;
    out[0] = std::sin(angle) * kSunMoonDistance;
    out[1] = -std::cos(angle) * kSunMoonDistance;
    out[2] = std::cos(angle) * kSunMoonZDistance;
}

// Direction toward the sun, or the moon when the sun is below the horizon, plus a horizon fade
// (elevation below ~11 degrees fades out). False = no light to cast from.
bool compute_light(float outDirToLight[3], float& outFade, bool& outMoon) {
    // Diagnostic: a Daytime Override (degrees, 0-359; -1 = off) moves only this mod's light, so the
    // trace can be checked under a high sun in any scene. The game's own time is untouched.
    const int64_t daytimeOverride = get_int_option(g_cvarDaytimeOverride, -1);
    const float daytime = wrap_daytime(daytimeOverride >= 0
            ? static_cast<float>(std::min<int64_t>(daytimeOverride, 359))
            : dKy_getEnvlight()->daytime);
    float offset[3];
    sun_moon_offset(daytime, offset);
    outMoon = false;
    if (offset[1] <= 0.0f) {
        sun_moon_offset(daytime + 180.0f, offset);
        outMoon = true;
    }
    const float length =
        std::sqrt(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);
    if (!(length >= 1.0f)) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        outDirToLight[i] = offset[i] / length;
    }
    outFade = std::clamp((outDirToLight[1] - 0.05f) / 0.15f, 0.0f, 1.0f);
    return outFade > 0.0f;
}

// The game's skybox colour for the current area, time and weather, max-normalized so it only
// shifts hue. False (leave white) on a degenerate or near-black sky.
bool compute_sky_tint(float out[3]) {
    const dScnKy_env_light_c* envLight = dKy_getEnvlight();
    const float r = static_cast<float>(envLight->vrbox_sky_col.r);
    const float g = static_cast<float>(envLight->vrbox_sky_col.g);
    const float b = static_cast<float>(envLight->vrbox_sky_col.b);
    if (!std::isfinite(r + g + b)) {
        return false;
    }
    const float peak = std::max(r, std::max(g, b));
    if (peak < 1.0f) {
        return false;
    }
    out[0] = std::clamp(r / peak, 0.0f, 1.0f);
    out[1] = std::clamp(g / peak, 0.0f, 1.0f);
    out[2] = std::clamp(b / peak, 0.0f, 1.0f);
    return true;
}

// The opaque draw lists exist only once a 3D scene is set up; 2D screens (logo, file select) fire
// the stage hooks too, and the environment state may not be meaningful there.
bool scene_ready() {
    return dComIfGd_getOpaListBG() != nullptr && dComIfGd_getOpaList() != nullptr &&
           dComIfGd_getOpaListDark() != nullptr && dComIfGd_getXluListBG() != nullptr &&
           dComIfGd_getListPacket() != nullptr;
}

// dKy_Indoor_check() reads dComIfGp_getStage()->getStagInfo() with no null check, and the stage
// info is null before a stage loads (the draw lists already exist then), so check it here.
bool indoors() {
    dStage_stageDt_c* stage = dComIfGp_getStage();
    if (stage == nullptr || stage->getStagInfo() == nullptr) {
        return false;
    }
    return dKy_Indoor_check() != 0;
}

// ---- Pipelines and targets ----------------------------------------------------------------------

WGPUShaderModule create_shader_module(const char* label, const ResourceBuffer& source) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = {static_cast<const char*>(source.data), source.size};
    WGPUShaderModuleDescriptor moduleDesc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    moduleDesc.nextInChain = &wgsl.chain;
    moduleDesc.label = {label, WGPU_STRLEN};
    return wgpuDeviceCreateShaderModule(g_deviceInfo.device, &moduleDesc);
}

bool build_downsample_pipeline() {
    WGPUShaderModule module = create_shader_module("contact shadows downsample", g_downsampleSource);
    if (module == nullptr) {
        return false;
    }
    WGPUComputePipelineDescriptor pipelineDesc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    pipelineDesc.label = {"contact shadows downsample", WGPU_STRLEN};
    pipelineDesc.compute.module = module;
    pipelineDesc.compute.entryPoint = {"cs_main", WGPU_STRLEN};
    g_downsamplePipeline = wgpuDeviceCreateComputePipeline(g_deviceInfo.device, &pipelineDesc);
    wgpuShaderModuleRelease(module);
    if (g_downsamplePipeline == nullptr) {
        return false;
    }
    g_downsampleLayout = wgpuComputePipelineGetBindGroupLayout(g_downsamplePipeline, 0);
    return g_downsampleLayout != nullptr;
}

bool build_sss_pipeline() {
    WGPUShaderModule module = create_shader_module("contact shadows trace", g_sssSource);
    if (module == nullptr) {
        return false;
    }
    WGPUComputePipelineDescriptor pipelineDesc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    pipelineDesc.label = {"contact shadows trace", WGPU_STRLEN};
    pipelineDesc.compute.module = module;
    pipelineDesc.compute.entryPoint = {"cs_main", WGPU_STRLEN};
    g_sssPipeline = wgpuDeviceCreateComputePipeline(g_deviceInfo.device, &pipelineDesc);
    wgpuShaderModuleRelease(module);
    if (g_sssPipeline == nullptr) {
        return false;
    }
    g_sssLayout = wgpuComputePipelineGetBindGroupLayout(g_sssPipeline, 0);
    return g_sssLayout != nullptr;
}

bool build_composite_pipeline(const gfx_compat::ScenePassLayout& sceneLayout, bool blend,
    WGPURenderPipeline& outPipeline, WGPUBindGroupLayout& outLayout) {
    WGPUShaderModule module = create_shader_module("contact shadows composite", g_compositeSource);
    if (module == nullptr) {
        return false;
    }
    // Doubling multiply blend: scene colour *= 2 x src, so the shader writes half the multiplier
    // and can brighten (relight) as well as darken (shadows). Scene alpha untouched.
    WGPUBlendState blendState{
        .color =
            {
                .operation = WGPUBlendOperation_Add,
                .srcFactor = WGPUBlendFactor_Dst,
                .dstFactor = WGPUBlendFactor_Src,
            },
        .alpha =
            {
                .operation = WGPUBlendOperation_Add,
                .srcFactor = WGPUBlendFactor_Zero,
                .dstFactor = WGPUBlendFactor_One,
            },
    };
    // The pipeline must match the scene pass's attachments as they are now (a second,
    // renderer-owned target appears once any mod requests normals). Targets the mod does not own
    // come back write-masked off, so only scene colour is written.
    gfx_compat::ScenePassLayout layout = sceneLayout;
    if (blend) {
        layout.color_targets[0].blend = &blendState;
    }
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = {"fs_main", WGPU_STRLEN};
    fragment.targetCount = layout.color_target_count;
    fragment.targets = layout.color_targets;
    WGPUDepthStencilState depthStencil = WGPU_DEPTH_STENCIL_STATE_INIT;
    depthStencil.format = layout.depth_format;
    depthStencil.depthWriteEnabled = WGPUOptionalBool_False;
    depthStencil.depthCompare = WGPUCompareFunction_Always;

    WGPURenderPipelineDescriptor pipelineDesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pipelineDesc.label = {
        blend ? "contact shadows composite" : "contact shadows composite (debug)", WGPU_STRLEN};
    pipelineDesc.vertex.module = module;
    pipelineDesc.vertex.entryPoint = {"vs_main", WGPU_STRLEN};
    pipelineDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pipelineDesc.depthStencil = &depthStencil;
    pipelineDesc.multisample.count = layout.sample_count;
    pipelineDesc.fragment = &fragment;
    outPipeline = wgpuDeviceCreateRenderPipeline(g_deviceInfo.device, &pipelineDesc);
    wgpuShaderModuleRelease(module);
    if (outPipeline == nullptr) {
        return false;
    }
    outLayout = wgpuRenderPipelineGetBindGroupLayout(outPipeline, 0);
    return outLayout != nullptr;
}

void release_composite_pipelines() {
    for (auto* pipeline : {&g_compositePipeline, &g_compositeDebugPipeline}) {
        if (*pipeline != nullptr) {
            wgpuRenderPipelineRelease(*pipeline);
            *pipeline = nullptr;
        }
    }
    for (auto* layout : {&g_compositeLayout, &g_compositeDebugLayout}) {
        if (*layout != nullptr) {
            wgpuBindGroupLayoutRelease(*layout);
            *layout = nullptr;
        }
    }
    g_sceneLayoutKey = 0;
    g_sceneLayoutValid = false;
}

// Built lazily for the pass the draw is recorded into and rebuilt when GfxDrawContext::layout.key
// changes: the scene pass gains a normal attachment at runtime once another mod asks for normals,
// and a pipeline built for the old layout is rejected silently. Never build this at init.
bool ensure_composite_pipelines(const GfxDrawContext& ctx) {
    const uint64_t key = gfx_compat::scene_pass_layout_key(ctx);
    if (g_sceneLayoutValid && key == g_sceneLayoutKey && g_compositePipeline != nullptr &&
        g_compositeDebugPipeline != nullptr)
    {
        return true;
    }
    release_composite_pipelines();
    gfx_compat::ScenePassLayout sceneLayout;
    if (!gfx_compat::scene_pass_layout_for_draw(ctx, g_deviceInfo, sceneLayout)) {
        return false;
    }
    if (!build_composite_pipeline(sceneLayout, true, g_compositePipeline, g_compositeLayout) ||
        !build_composite_pipeline(
            sceneLayout, false, g_compositeDebugPipeline, g_compositeDebugLayout))
    {
        release_composite_pipelines();
        return false;
    }
    g_sceneLayoutKey = key;
    g_sceneLayoutValid = true;
    return true;
}

void release_target(SssTarget& target) {
    if (target.view != nullptr) {
        wgpuTextureViewRelease(target.view);
        target.view = nullptr;
    }
    if (target.texture != nullptr) {
        wgpuTextureRelease(target.texture);
        target.texture = nullptr;
    }
    target.width = target.height = 0;
}

void tick_retired_targets() {
    for (auto it = g_retiredTargets.begin(); it != g_retiredTargets.end();) {
        if (--it->framesLeft <= 0) {
            release_target(it->target);
            it = g_retiredTargets.erase(it);
        } else {
            ++it;
        }
    }
}

bool ensure_target(int index, uint32_t width, uint32_t height) {
    SssTarget& target = g_targets[index];
    if (target.width == width && target.height == height && target.view != nullptr) {
        return true;
    }
    if (target.texture != nullptr) {
        g_retiredTargets.push_back(RetiredTarget{std::exchange(target, SssTarget{}), 4});
    }
    WGPUTextureDescriptor texDesc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    texDesc.label = {"contact shadows visibility", WGPU_STRLEN};
    texDesc.usage = WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding;
    texDesc.size = {width, height, 1};
    texDesc.format = WGPUTextureFormat_R32Float;
    target.texture = wgpuDeviceCreateTexture(g_deviceInfo.device, &texDesc);
    if (target.texture != nullptr) {
        target.view = wgpuTextureCreateView(target.texture, nullptr);
    }
    if (target.view == nullptr) {
        release_target(target);
        return false;
    }
    target.width = width;
    target.height = height;
    return true;
}

// ---- Render worker ------------------------------------------------------------------------------

// The Bend trace: one dispatch per quadrant rectangle from BuildDispatchList, all sharing the depth
// snapshot and the output.
// ---- GPU timing (diagnostic) ---------------------------------------------------------------------
// With GPU Timing on and a device that has TimestampQuery (the profiling host), every 30th frame
// each trace pass is timestamped. The pair is resolved and copied to a per-slot readback buffer,
// which is mapped on the next timed frame (by then long finished) and averaged into atomics the
// game thread logs. Render worker only, except the atomics.

WGPUQuerySet g_queries = nullptr;
WGPUBuffer g_resolveBuffer = nullptr;  // kTargetCount x 256 bytes (resolve offsets are 256-aligned)
WGPUBuffer g_readback[kTargetCount] = {};
bool g_readbackPending[kTargetCount] = {};
std::atomic<uint64_t> g_timeSumNs[kTargetCount];
std::atomic<uint64_t> g_timeMaxNs[kTargetCount];
std::atomic<uint32_t> g_timeCount[kTargetCount];

WGPUBuffer create_buffer(uint64_t size, WGPUBufferUsage usage) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.size = size;
    desc.usage = usage;
    return wgpuDeviceCreateBuffer(g_deviceInfo.device, &desc);
}

void init_timing() {
    if (g_deviceInfo.instance == nullptr ||
        !wgpuDeviceHasFeature(g_deviceInfo.device, WGPUFeatureName_TimestampQuery))
    {
        svc_log->info(mod_ctx, "GPU timing unavailable (no TimestampQuery on this device)");
        return;
    }
    WGPUQuerySetDescriptor desc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    desc.type = WGPUQueryType_Timestamp;
    desc.count = 2 * kTargetCount;
    g_queries = wgpuDeviceCreateQuerySet(g_deviceInfo.device, &desc);
    g_resolveBuffer = create_buffer(
        256u * kTargetCount, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
    for (auto& buffer : g_readback) {
        buffer = create_buffer(16, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    svc_log->info(mod_ctx, g_queries != nullptr ? "GPU timing available" : "GPU timing failed");
}

// Reads the previous timed frame's pair for this slot. Its copy was submitted frames ago.
void drain_timing(uint32_t slot) {
    if (!g_readbackPending[slot] || g_readback[slot] == nullptr) {
        return;
    }
    g_readbackPending[slot] = false;
    bool mapped = false;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.userdata1 = &mapped;
    cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* data, void*) {
        *static_cast<bool*>(data) = status == WGPUMapAsyncStatus_Success;
    };
    WGPUFutureWaitInfo wait = WGPU_FUTURE_WAIT_INFO_INIT;
    wait.future = wgpuBufferMapAsync(g_readback[slot], WGPUMapMode_Read, 0, 16, cb);
    if (wgpuInstanceWaitAny(g_deviceInfo.instance, 1, &wait, UINT64_MAX) !=
            WGPUWaitStatus_Success ||
        !mapped)
    {
        return;
    }
    uint64_t times[2] = {};
    if (const void* bytes = wgpuBufferGetConstMappedRange(g_readback[slot], 0, 16)) {
        std::memcpy(times, bytes, sizeof(times));
    }
    wgpuBufferUnmap(g_readback[slot]);
    if (times[1] > times[0] && times[1] - times[0] < 1000000000ull) {
        const uint64_t ns = times[1] - times[0];
        g_timeSumNs[slot].fetch_add(ns, std::memory_order_relaxed);
        g_timeCount[slot].fetch_add(1, std::memory_order_relaxed);
        uint64_t previous = g_timeMaxNs[slot].load(std::memory_order_relaxed);
        while (ns > previous &&
               !g_timeMaxNs[slot].compare_exchange_weak(previous, ns, std::memory_order_relaxed))
        {
        }
    }
}

// Game thread: log the averages every 600 frames when there are samples.
void log_timing(uint64_t frame) {
    if (frame % 600 != 0) {
        return;
    }
    char msg[256];
    int length = std::snprintf(msg, sizeof(msg), "GPU trace ms (avg/max/samples):");
    bool any = false;
    static const char* kNames[kTargetCount] = {"sun", "point0", "point1", "long", "downsample"};
    for (int i = 0; i < kTargetCount && length > 0 && length < static_cast<int>(sizeof(msg)); ++i) {
        const uint32_t count = g_timeCount[i].exchange(0, std::memory_order_relaxed);
        const uint64_t sum = g_timeSumNs[i].exchange(0, std::memory_order_relaxed);
        const uint64_t max = g_timeMaxNs[i].exchange(0, std::memory_order_relaxed);
        if (count == 0) {
            continue;
        }
        any = true;
        length += std::snprintf(msg + length, sizeof(msg) - static_cast<size_t>(length),
            " %s %.3f/%.3f/%u", kNames[i], static_cast<double>(sum) / count * 1.0e-6,
            static_cast<double>(max) * 1.0e-6, count);
    }
    if (any) {
        svc_log->info(mod_ctx, msg);
    }
}

void on_compute(
    ModContext*, const GfxComputeContext* ctx, const void* payload, size_t payloadSize, void*) {
    if (payloadSize != sizeof(ComputePayload) || ctx == nullptr) {
        return;
    }
    ComputePayload data;
    std::memcpy(&data, payload, sizeof(data));
    if (data.downsample != 0) {
        if (data.sceneDepth == nullptr || data.shadowOut == nullptr ||
            g_downsamplePipeline == nullptr)
        {
            return;
        }
        WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        entries[0].binding = 0;
        entries[0].textureView = data.sceneDepth;
        entries[1].binding = 1;
        entries[1].textureView = data.shadowOut;
        WGPUBindGroupDescriptor bindGroupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bindGroupDesc.layout = g_downsampleLayout;
        bindGroupDesc.entryCount = 2;
        bindGroupDesc.entries = entries;
        WGPUBindGroup group = wgpuDeviceCreateBindGroup(ctx->device, &bindGroupDesc);
        if (group == nullptr) {
            return;
        }
        WGPUComputePassDescriptor passDesc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        passDesc.label = {"contact shadows downsample", WGPU_STRLEN};
        WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(ctx->encoder, &passDesc);
        wgpuComputePassEncoderSetPipeline(pass, g_downsamplePipeline);
        wgpuComputePassEncoderSetBindGroup(pass, 0, group, 0, nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(
            pass, data.workgroupsYZ[0][0], data.workgroupsYZ[0][1], 1);
        wgpuComputePassEncoderEnd(pass);
        wgpuComputePassEncoderRelease(pass);
        wgpuBindGroupRelease(group);
        return;
    }
    const uint32_t count = std::min<uint32_t>(data.dispatchCount, 8u);
    if (data.sceneDepth == nullptr || data.shadowOut == nullptr || g_sssPipeline == nullptr ||
        count == 0)
    {
        return;
    }
    WGPUBindGroup groups[8] = {};
    bool ok = true;
    for (uint32_t i = 0; i < count; ++i) {
        WGPUBindGroupEntry entries[3] = {
            WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        entries[0].binding = 0;
        entries[0].textureView = data.sceneDepth;
        entries[1].binding = 1;
        entries[1].textureView = data.shadowOut;
        entries[2].binding = 2;
        entries[2].buffer = ctx->uniform_buffer;
        entries[2].offset = data.uniformOffsets[i];
        entries[2].size = data.uniformSize;
        WGPUBindGroupDescriptor bindGroupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bindGroupDesc.layout = g_sssLayout;
        bindGroupDesc.entryCount = 3;
        bindGroupDesc.entries = entries;
        groups[i] = wgpuDeviceCreateBindGroup(ctx->device, &bindGroupDesc);
        ok = ok && groups[i] != nullptr;
    }
    if (ok) {
        WGPUComputePassDescriptor passDesc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        passDesc.label = {"contact shadows trace", WGPU_STRLEN};
        const uint32_t slot = data.timedSlot;
        const bool timed = g_queries != nullptr && slot < static_cast<uint32_t>(kTargetCount);
        if (timed) {
            drain_timing(slot);
            wgpuCommandEncoderWriteTimestamp(ctx->encoder, g_queries, 2 * slot);
        }
        WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(ctx->encoder, &passDesc);
        wgpuComputePassEncoderSetPipeline(pass, g_sssPipeline);
        for (uint32_t i = 0; i < count; ++i) {
            wgpuComputePassEncoderSetBindGroup(pass, 0, groups[i], 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(
                pass, 64, data.workgroupsYZ[i][0], data.workgroupsYZ[i][1]);
        }
        wgpuComputePassEncoderEnd(pass);
        wgpuComputePassEncoderRelease(pass);
        if (timed) {
            wgpuCommandEncoderWriteTimestamp(ctx->encoder, g_queries, 2 * slot + 1);
            wgpuCommandEncoderResolveQuerySet(
                ctx->encoder, g_queries, 2 * slot, 2, g_resolveBuffer, 256u * slot);
            wgpuCommandEncoderCopyBufferToBuffer(
                ctx->encoder, g_resolveBuffer, 256u * slot, g_readback[slot], 0, 16);
            g_readbackPending[slot] = true;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (groups[i] != nullptr) {
            wgpuBindGroupRelease(groups[i]);
        }
    }
}

// Multiply the shadow over the scene, or draw a debug view opaquely.
void on_draw(
    ModContext*, const GfxDrawContext* ctx, const void* payload, size_t payloadSize, void*) {
    if (payloadSize != sizeof(DrawPayload) || ctx == nullptr ||
        !ensure_composite_pipelines(*ctx))
    {
        return;
    }
    DrawPayload data;
    std::memcpy(&data, payload, sizeof(data));
    WGPURenderPipeline pipeline =
        data.debug_view != 0 ? g_compositeDebugPipeline : g_compositePipeline;
    WGPUBindGroupLayout layout = data.debug_view != 0 ? g_compositeDebugLayout : g_compositeLayout;
    if (data.sceneDepth == nullptr || data.screenShadow == nullptr || data.sceneNormal == nullptr ||
        data.sceneColor == nullptr || data.pointShadow[0] == nullptr ||
        data.pointShadow[1] == nullptr || data.longShadow == nullptr || data.lowDepth == nullptr ||
        pipeline == nullptr)
    {
        return;
    }
    WGPUBindGroupEntry entries[9] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
        WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
        WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
        WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].textureView = data.sceneDepth;
    entries[1].binding = 1;
    entries[1].textureView = data.screenShadow;
    entries[2].binding = 2;
    entries[2].buffer = ctx->uniform_buffer;
    entries[2].offset = data.uniform_offset;
    entries[2].size = data.uniform_size;
    entries[3].binding = 3;
    entries[3].textureView = data.sceneNormal;
    entries[4].binding = 4;
    entries[4].textureView = data.sceneColor;
    entries[5].binding = 5;
    entries[5].textureView = data.pointShadow[0];
    entries[6].binding = 6;
    entries[6].textureView = data.pointShadow[1];
    entries[7].binding = 7;
    entries[7].textureView = data.longShadow;
    entries[8].binding = 8;
    entries[8].textureView = data.lowDepth;
    WGPUBindGroupDescriptor bindGroupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bindGroupDesc.layout = layout;
    bindGroupDesc.entryCount = 9;
    bindGroupDesc.entries = entries;
    WGPUBindGroup bindGroup = wgpuDeviceCreateBindGroup(ctx->device, &bindGroupDesc);
    if (bindGroup == nullptr) {
        return;
    }
    wgpuRenderPassEncoderSetPipeline(ctx->pass, pipeline);
    wgpuRenderPassEncoderSetBindGroup(ctx->pass, 0, bindGroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(ctx->pass, 3, 1, 0, 0);
    wgpuBindGroupRelease(bindGroup);
}

// ---- Game thread --------------------------------------------------------------------------------

// ---- Point-light survey (diagnostic) -------------------------------------------------------------
// The game keeps every active point light in g_env_light.pointlight[100]: the stage file's lights
// (plight_set, up to 30 per room) and the ones objects register through dKy_plight_set (torches,
// candles, fires, bombs, the lantern). Effect lights are in efplight[5]. Indoors the game picks
// one of them as the light for its own actor shadow and stores it in field_0x10a0. This survey
// logs that list and can mark it on screen, to see whether interiors have lights to trace from.

struct SurveyLight {
    const LIGHT_INFLUENCE* light;
    bool effect;
    int slot;
};

int collect_lights(SurveyLight* out, int capacity) {
    const dScnKy_env_light_c* env = dKy_getEnvlight();
    int count = 0;
    const auto add = [&](const LIGHT_INFLUENCE* light, bool effect, int slot) {
        if (light == nullptr || count >= capacity) {
            return;
        }
        const cXyz& p = light->mPosition;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            return;
        }
        out[count++] = SurveyLight{light, effect, slot};
    };
    for (int i = 0; i < 100; ++i) {
        add(env->pointlight[i], false, i);
    }
    for (int i = 0; i < 5; ++i) {
        add(env->efplight[i], true, i);
    }
    return count;
}

// Projects a world point; false when it is behind the camera.
bool project_point(const CameraInfo& camera, const cXyz& p, uint32_t width, uint32_t height,
    float& outX, float& outY, float& outDepth, float& outW) {
    const float* m = camera.proj_from_world;
    float clip[4];
    for (int r = 0; r < 4; ++r) {
        clip[r] = m[0 * 4 + r] * p.x + m[1 * 4 + r] * p.y + m[2 * 4 + r] * p.z + m[3 * 4 + r];
    }
    if (!(clip[3] > 1.0e-3f)) {
        return false;
    }
    outX = (clip[0] / clip[3] * 0.5f + 0.5f) * static_cast<float>(width);
    outY = (clip[1] / clip[3] * -0.5f + 0.5f) * static_cast<float>(height);
    outDepth = clip[2] / clip[3];
    outW = clip[3];
    return true;
}

uint32_t g_surveyFingerprint = 0;
uint64_t g_surveyFrames = 0;
uint32_t g_lastWidth = 2560;  // last resolved render size, for the survey log's screen positions
uint32_t g_lastHeight = 1440;

void log_light_survey(const CameraInfo& camera, uint32_t width, uint32_t height, bool force) {
    SurveyLight lights[105];
    const int count = collect_lights(lights, 105);
    const char* stage = dComIfGp_getStartStageName();
    const int room = dComIfGp_roomControl_getStayNo();
    // Re-log when the stage, room or set of lights changes.
    uint32_t fingerprint = 2166136261u;
    const auto mix = [&](uint32_t v) { fingerprint = (fingerprint ^ v) * 16777619u; };
    for (const char* c = stage; c != nullptr && *c != 0; ++c) {
        mix(static_cast<uint8_t>(*c));
    }
    mix(static_cast<uint32_t>(room));
    for (int i = 0; i < count; ++i) {
        mix(static_cast<uint32_t>(lights[i].slot + (lights[i].effect ? 1000 : 0)));
    }
    if (!force && fingerprint == g_surveyFingerprint) {
        return;
    }
    g_surveyFingerprint = fingerprint;

    const dScnKy_env_light_c* env = dKy_getEnvlight();
    cXyz link{0.0f, 0.0f, 0.0f};
    const daPy_py_c* player = dComIfGp_getLinkPlayer();
    if (player != nullptr) {
        link = player->current.pos;
    }
    char msg[512];
    std::snprintf(msg, sizeof(msg),
        "light survey: stage %s room %d %s; %d lights (%d stage-file entries); game shadow light "
        "(%.0f, %.0f, %.0f) mode %u; Link (%.0f, %.0f, %.0f)",
        stage != nullptr ? stage : "?", room, indoors() ? "indoor" : "outdoor", count,
        dComIfGp_getStagePlightNumInfo(), static_cast<double>(env->field_0x10a0.x),
        static_cast<double>(env->field_0x10a0.y), static_cast<double>(env->field_0x10a0.z),
        static_cast<unsigned>(env->shadow_mode), static_cast<double>(link.x),
        static_cast<double>(link.y), static_cast<double>(link.z));
    svc_log->info(mod_ctx, msg);
    for (int i = 0; i < count; ++i) {
        const LIGHT_INFLUENCE& l = *lights[i].light;
        const float dx = l.mPosition.x - link.x;
        const float dy = l.mPosition.y - link.y;
        const float dz = l.mPosition.z - link.z;
        float sx = 0.0f, sy = 0.0f, sd = 0.0f, sw = 0.0f;
        const bool onScreen = project_point(camera, l.mPosition, width, height, sx, sy, sd, sw) &&
                              sx >= 0.0f && sy >= 0.0f && sx < static_cast<float>(width) &&
                              sy < static_cast<float>(height);
        std::snprintf(msg, sizeof(msg),
            "  %s[%d] index %d pos (%.0f, %.0f, %.0f) colour (%d, %d, %d) power %.0f fluctuation "
            "%.0f, %.0f from Link, %s (%.0f, %.0f)",
            lights[i].effect ? "effect" : "point", lights[i].slot, l.mIndex,
            static_cast<double>(l.mPosition.x), static_cast<double>(l.mPosition.y),
            static_cast<double>(l.mPosition.z), l.mColor.r, l.mColor.g, l.mColor.b,
            static_cast<double>(l.mPow), static_cast<double>(l.mFluctuation),
            static_cast<double>(std::sqrt(dx * dx + dy * dy + dz * dz)),
            onScreen ? "on screen" : "off screen", static_cast<double>(sx),
            static_cast<double>(sy));
        svc_log->info(mod_ctx, msg);
    }
}

// Light Markers debug view: the game's point lights projected over a dimmed colour snapshot.
void push_light_markers(const CameraInfo& camera) {
    GfxResolveDesc resolveDesc = GFX_RESOLVE_DESC_INIT;
    resolveDesc.color = true;
    resolveDesc.depth = true;
    GfxResolvedTargets resolved = GFX_RESOLVED_TARGETS_INIT;
    if (svc_gfx->resolve_pass(mod_ctx, &resolveDesc, &resolved) != MOD_OK ||
        resolved.depth == nullptr || resolved.color == nullptr || resolved.width < 64 ||
        resolved.height < 64)
    {
        return;
    }
    g_lastWidth = resolved.width;
    g_lastHeight = resolved.height;
    CompositeUniforms uniforms{};
    std::memcpy(uniforms.world_from_proj, camera.world_from_proj, sizeof(uniforms.world_from_proj));
    std::memcpy(uniforms.camera_eye, camera.eye, sizeof(uniforms.camera_eye));
    uniforms.debug_mode = 4;
    SurveyLight lights[105];
    const int count = collect_lights(lights, 105);
    const float focal = camera.proj_from_view[1 * 4 + 1] * 0.5f * static_cast<float>(resolved.height);
    uint32_t markers = 0;
    for (int i = 0; i < count && markers < 16; ++i) {
        const LIGHT_INFLUENCE& l = *lights[i].light;
        float sx, sy, sd, sw;
        if (!project_point(camera, l.mPosition, resolved.width, resolved.height, sx, sy, sd, sw)) {
            continue;
        }
        uniforms.markers[markers][0] = sx;
        uniforms.markers[markers][1] = sy;
        uniforms.markers[markers][2] = lights[i].effect ? 14.0f : 10.0f;
        uniforms.markers[markers][3] = std::min(std::max(l.mPow, 0.0f) * focal / sw, 20000.0f);
        const float r = std::max<float>(l.mColor.r, 0.0f);
        const float g = std::max<float>(l.mColor.g, 0.0f);
        const float b = std::max<float>(l.mColor.b, 0.0f);
        const float peak = std::max(std::max(r, g), std::max(b, 1.0f));
        uniforms.marker_info[markers][0] = r / peak;
        uniforms.marker_info[markers][1] = g / peak;
        uniforms.marker_info[markers][2] = b / peak;
        uniforms.marker_info[markers][3] = sd;
        ++markers;
    }
    uniforms.marker_count = markers;
    GfxRange uniformRange{0, 0};
    if (svc_gfx->push_uniform(mod_ctx, &uniforms, sizeof(uniforms), &uniformRange) != MOD_OK) {
        return;
    }
    g_pendingDebugDraw = DrawPayload{resolved.depth, resolved.depth, resolved.depth, resolved.color,
        {resolved.depth, resolved.depth}, resolved.depth, resolved.depth, uniformRange.offset,
        uniformRange.size, 4u};
    g_debugDrawPending = true;
}

// Pushes the Bend dispatches for this frame. False = nothing was traced.
// ---- Point lights ------------------------------------------------------------------------------
// Torches, fires and the lit lantern are in g_env_light.pointlight / efplight (see the survey
// above). mPow is the light's reach in world units: the game's own light selection
// (d_kankyo.cpp) only counts a point light within mPow of the receiver, and its debug slider for
// the field is labelled 影響範囲, "range of influence". Lights with no reach (Link's own light
// with no lantern lit) are skipped.

struct PointPick {
    const LIGHT_INFLUENCE* light;
    float position[3];
    float reach;
};
const LIGHT_INFLUENCE* g_previousPicks[kMaxPointLights] = {};

// Flames flicker their reach (mPow) every frame: the hearth in Link's house read 400 and 500, the
// big Forest Temple fire 516 to 1500. Smooth it per light so the shadow's extent does not pulse.
struct ReachCache {
    const LIGHT_INFLUENCE* light = nullptr;
    float reach = 0.0f;
    uint64_t frame = 0;
};
ReachCache g_reachCache[16];
uint64_t g_reachFrame = 0;

float smoothed_reach(const LIGHT_INFLUENCE* light, float raw) {
    ReachCache* slot = nullptr;
    ReachCache* oldest = &g_reachCache[0];
    for (auto& entry : g_reachCache) {
        if (entry.light == light) {
            slot = &entry;
            break;
        }
        if (entry.frame < oldest->frame) {
            oldest = &entry;
        }
    }
    if (slot == nullptr || g_reachFrame - slot->frame > 2) {
        slot = slot != nullptr ? slot : oldest;
        *slot = ReachCache{light, raw, g_reachFrame};
        return raw;
    }
    if (slot->frame != g_reachFrame) {
        slot->reach += (raw - slot->reach) * 0.05f;
        slot->frame = g_reachFrame;
    }
    return slot->reach;
}
uint32_t g_pickFingerprint = 0;

// Picks up to maxCount lights whose reach comes near Link (or the camera, without a player): the
// nearest relative to their reach first. Last frame's picks win ties, so the choice does not flip
// between two similar lights every frame.
int pick_point_lights(const CameraInfo& camera, int maxCount, bool preferFront, bool smoothReach,
    PointPick out[kMaxPointLights]) {
    ++g_reachFrame;
    SurveyLight lights[105];
    const int count = collect_lights(lights, 105);
    cXyz focus{camera.eye[0], camera.eye[1], camera.eye[2]};
    const daPy_py_c* player = dComIfGp_getLinkPlayer();
    if (player != nullptr && std::isfinite(player->current.pos.x) &&
        std::isfinite(player->current.pos.y) && std::isfinite(player->current.pos.z))
    {
        focus = player->current.pos;
    }
    float bestScore[kMaxPointLights] = {};
    int picked = 0;
    for (int i = 0; i < count && maxCount > 0; ++i) {
        const LIGHT_INFLUENCE& l = *lights[i].light;
        if (!(l.mPow > 1.0f) || !std::isfinite(l.mPow)) {
            continue;
        }
        const float reach = smoothReach ? smoothed_reach(lights[i].light, l.mPow) : l.mPow;
        const float dx = l.mPosition.x - focus.x;
        const float dy = l.mPosition.y - focus.y;
        const float dz = l.mPosition.z - focus.z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (distance > reach * 3.0f) {
            continue;
        }
        float score = distance / reach;
        if (preferFront) {
            // Depth in front of the camera (view space looks down -Z). A light whose whole reach
            // is behind the camera lights nothing on screen; one partly behind ranks lower.
            const float* v = camera.view_from_world;
            const float viewZ = v[2] * l.mPosition.x + v[6] * l.mPosition.y +
                                v[10] * l.mPosition.z + v[14];
            if (-viewZ < -reach) {
                continue;
            }
            if (-viewZ < 0.0f) {
                score *= 1.5f;
            }
        }
        for (const LIGHT_INFLUENCE* previous : g_previousPicks) {
            if (previous == lights[i].light) {
                score *= 0.8f;
            }
        }
        // The same light can be registered twice (the survey found duplicates); keep one.
        bool duplicate = false;
        for (int k = 0; k < picked; ++k) {
            duplicate = duplicate || (out[k].position[0] == l.mPosition.x &&
                                         out[k].position[1] == l.mPosition.y &&
                                         out[k].position[2] == l.mPosition.z);
        }
        if (duplicate) {
            continue;
        }
        // Insertion into the small sorted pick list.
        int slot = picked < maxCount ? picked : -1;
        for (int k = 0; k < picked; ++k) {
            if (score < bestScore[k]) {
                slot = k;
                break;
            }
        }
        if (slot < 0) {
            continue;
        }
        for (int k = std::min(picked, maxCount - 1); k > slot; --k) {
            out[k] = out[k - 1];
            bestScore[k] = bestScore[k - 1];
        }
        out[slot] = PointPick{lights[i].light, {l.mPosition.x, l.mPosition.y, l.mPosition.z}, reach};
        bestScore[slot] = score;
        picked = std::min(picked + 1, maxCount);
    }
    uint32_t fingerprint = 2166136261u;
    for (int k = 0; k < kMaxPointLights; ++k) {
        g_previousPicks[k] = k < picked ? out[k].light : nullptr;
        fingerprint = (fingerprint ^ static_cast<uint32_t>(
                           reinterpret_cast<uintptr_t>(g_previousPicks[k]))) * 16777619u;
    }
    if (fingerprint != g_pickFingerprint) {
        g_pickFingerprint = fingerprint;
        char msg[256];
        int length = std::snprintf(msg, sizeof(msg), "point lights traced: %d", picked);
        for (int k = 0; k < picked && length > 0 && length < static_cast<int>(sizeof(msg)); ++k) {
            length += std::snprintf(msg + length, sizeof(msg) - static_cast<size_t>(length),
                "; (%.0f, %.0f, %.0f) reach %.0f", static_cast<double>(out[k].position[0]),
                static_cast<double>(out[k].position[1]), static_cast<double>(out[k].position[2]),
                static_cast<double>(out[k].reach));
        }
        svc_log->info(mod_ctx, msg);
    }
    return picked;
}

// Relight lights: up to 8 flames whose reach comes near Link or the camera, nearest relative to
// their reach first. No trace, so more lights cost almost nothing. Same reach smoothing and
// view preference as the traced picks; called after pick_point_lights in the same frame, so the
// smoothing cache has already advanced.
constexpr int kMaxRelightLights = 8;
int pick_relight_lights(const CameraInfo& camera, bool preferFront, bool smoothReach, float lift,
    float outLights[kMaxRelightLights][4], float outColors[kMaxRelightLights][4]) {
    SurveyLight lights[105];
    const int count = collect_lights(lights, 105);
    cXyz focus{camera.eye[0], camera.eye[1], camera.eye[2]};
    const daPy_py_c* player = dComIfGp_getLinkPlayer();
    if (player != nullptr && std::isfinite(player->current.pos.x) &&
        std::isfinite(player->current.pos.y) && std::isfinite(player->current.pos.z))
    {
        focus = player->current.pos;
    }
    struct Candidate {
        int index;
        float reach;
        float score;
    };
    Candidate candidates[105];
    int candidateCount = 0;
    for (int i = 0; i < count; ++i) {
        const LIGHT_INFLUENCE& l = *lights[i].light;
        if (!(l.mPow > 1.0f) || !std::isfinite(l.mPow)) {
            continue;
        }
        const float reach = smoothReach ? smoothed_reach(lights[i].light, l.mPow) : l.mPow;
        const auto distanceTo = [&](float x, float y, float z) {
            const float dx = l.mPosition.x - x, dy = l.mPosition.y - y, dz = l.mPosition.z - z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        const float distance = std::min(distanceTo(focus.x, focus.y, focus.z),
            distanceTo(camera.eye[0], camera.eye[1], camera.eye[2]));
        if (distance > reach * 3.0f) {
            continue;
        }
        if (preferFront) {
            const float* v = camera.view_from_world;
            const float viewZ = v[2] * l.mPosition.x + v[6] * l.mPosition.y +
                                v[10] * l.mPosition.z + v[14];
            if (-viewZ < -reach) {
                continue;
            }
        }
        bool duplicate = false;
        for (int k = 0; k < candidateCount; ++k) {
            const LIGHT_INFLUENCE& o = *lights[candidates[k].index].light;
            duplicate = duplicate || (o.mPosition.x == l.mPosition.x &&
                                         o.mPosition.y == l.mPosition.y &&
                                         o.mPosition.z == l.mPosition.z);
        }
        if (!duplicate) {
            candidates[candidateCount++] = Candidate{i, reach, distance / reach};
        }
    }
    std::sort(candidates, candidates + candidateCount,
        [](const Candidate& a, const Candidate& b) { return a.score < b.score; });
    const int picked = std::min(candidateCount, kMaxRelightLights);
    for (int k = 0; k < picked; ++k) {
        const LIGHT_INFLUENCE& l = *lights[candidates[k].index].light;
        outLights[k][0] = l.mPosition.x;
        outLights[k][1] = l.mPosition.y + lift;
        outLights[k][2] = l.mPosition.z;
        outLights[k][3] = candidates[k].reach;
        const float r = std::max<float>(l.mColor.r, 0.0f);
        const float g = std::max<float>(l.mColor.g, 0.0f);
        const float b = std::max<float>(l.mColor.b, 0.0f);
        const float peak = std::max(std::max(r, g), b);
        outColors[k][0] = peak > 1.0f ? r / peak : 1.0f;
        outColors[k][1] = peak > 1.0f ? g / peak : 1.0f;
        outColors[k][2] = peak > 1.0f ? b / peak : 1.0f;
        outColors[k][3] = 0.0f;
    }
    return picked;
}

// `light` is homogeneous: (direction toward the light, 0) for the sun or moon, (world position, 1)
// for a point light. Bend takes both.
bool push_trace(WGPUTextureView depth, uint32_t width, uint32_t height, const CameraInfo& camera,
    const float light[4], int targetIndex, uint32_t debugView, float ignoreLightPx, bool timed) {
    if (!ensure_target(targetIndex, width, height)) {
        return false;
    }
    if (targetIndex != kLongTarget) {
        g_lastWidth = width;
        g_lastHeight = height;
    }
    // Homogeneous light coordinate: proj_from_world x light (column-major, column vectors).
    float lightProjection[4];
    for (int r = 0; r < 4; ++r) {
        lightProjection[r] = camera.proj_from_world[0 * 4 + r] * light[0] +
                             camera.proj_from_world[1 * 4 + r] * light[1] +
                             camera.proj_from_world[2 * 4 + r] * light[2] +
                             camera.proj_from_world[3 * 4 + r] * light[3];
    }
    int viewport[2] = {static_cast<int>(width), static_cast<int>(height)};
    int minBounds[2] = {0, 0};
    int maxBounds[2] = {viewport[0], viewport[1]};
    const Bend::DispatchList dispatchList =
        Bend::BuildDispatchList(lightProjection, viewport, minBounds, maxBounds);
    if (dispatchList.DispatchCount <= 0 || dispatchList.DispatchCount > 8) {
        return false;
    }

    SssUniforms uniforms{};
    std::memcpy(uniforms.light_coordinate, dispatchList.LightCoordinate_Shader,
        sizeof(uniforms.light_coordinate));
    if (targetIndex == 0) {
        std::memcpy(g_lastLightCoordinate, dispatchList.LightCoordinate_Shader,
            sizeof(g_lastLightCoordinate));
    }
    // Thickness and edge threshold are hundredths of a percent of the remaining depth range
    // (Bend's recommended 0.5% / 2% = 50 / 200).
    uniforms.surface_thickness =
        static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarThickness, 200), 5, 500)) /
        10000.0f;
    uniforms.bilinear_threshold =
        static_cast<float>(
            std::clamp<int64_t>(get_int_option(g_cvarEdgeThreshold, 200), 25, 1000)) /
        10000.0f;
    uniforms.shadow_contrast =
        static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarContrast, 4), 1, 8));
    // The long trace samples a 1/scale point-sampled depth: grazing ground there is a staircase
    // that shadows itself in stripes (seen across Ordon's mid-distance field). It gets its own
    // receiver bias and skips edge pixels; the contact trace keeps the full detail up close.
    const bool longTrace = targetIndex == kLongTarget;
    uniforms.ignore_edge_pixels =
        (longTrace ? get_bool_option(g_cvarLongIgnoreEdges, true)
                   : get_bool_option(g_cvarIgnoreEdges, false))
        ? 1u
        : 0u;
    uniforms.debug_mode = debugView == 2u ? 1u : 0u;
    uniforms.receiver_bias = static_cast<float>(std::clamp<int64_t>(
                                 longTrace ? get_int_option(g_cvarLongBias, 30)
                                           : get_int_option(g_cvarBias, 0),
                                 0, 100)) /
                             100.0f;
    // Shadow length (pixels, 60 = the full trace): the falloff forgives depth deltas in proportion
    // to the ray distance, so contact detail keeps full strength while facet-scale banding on
    // curved surfaces fades out. It ramps from the near to the far length with the receiver's
    // camera distance, so distant ground gets a longer trace than nearby characters.
    const int64_t length = std::clamp<int64_t>(get_int_option(g_cvarLength, 60), 4, 60);
    const int64_t lengthFar = std::clamp<int64_t>(get_int_option(g_cvarLengthFar, 60), 4, 60);
    uniforms.range_falloff = length >= 60 ? 0.0f : 1.0f / static_cast<float>(length);
    uniforms.range_falloff_far = lengthFar >= 60 ? 0.0f : 1.0f / static_cast<float>(lengthFar);
    const float rampStart = static_cast<float>(
        std::clamp<int64_t>(get_int_option(g_cvarLengthRampStart, 3000), 0, 60000));
    const float rampEnd = static_cast<float>(
        std::clamp<int64_t>(get_int_option(g_cvarLengthRampEnd, 12000), 0, 100000));
    uniforms.length_ramp_start = rampStart;
    uniforms.length_ramp_end = std::max(rampEnd, rampStart + 1.0f);
    uniforms.length_ramp_enabled = lengthFar != length ? 1.0f : 0.0f;
    uniforms.ignore_light_px = ignoreLightPx;
    std::memcpy(uniforms.world_from_proj, camera.world_from_proj, sizeof(uniforms.world_from_proj));
    std::memcpy(uniforms.camera_eye, camera.eye, sizeof(uniforms.camera_eye));

    ComputePayload payload{};
    payload.sceneDepth = depth;
    payload.shadowOut = g_targets[targetIndex].view;
    for (int i = 0; i < dispatchList.DispatchCount; ++i) {
        const Bend::DispatchData& dispatch = dispatchList.Dispatch[i];
        uniforms.wave_offset[0] = dispatch.WaveOffset_Shader[0];
        uniforms.wave_offset[1] = dispatch.WaveOffset_Shader[1];
        GfxRange range{0, 0};
        if (svc_gfx->push_uniform(mod_ctx, &uniforms, sizeof(uniforms), &range) != MOD_OK) {
            return false;
        }
        payload.uniformOffsets[i] = range.offset;
        payload.uniformSize = range.size;
        payload.workgroupsYZ[i][0] = static_cast<uint32_t>(dispatch.WaveCount[1]);
        payload.workgroupsYZ[i][1] = static_cast<uint32_t>(dispatch.WaveCount[2]);
    }
    payload.dispatchCount = static_cast<uint32_t>(dispatchList.DispatchCount);
    payload.timedSlot = timed ? static_cast<uint32_t>(targetIndex) : kNotTimed;
    return svc_gfx->push_compute(mod_ctx, g_computeType, &payload, sizeof(payload)) == MOD_OK;
}

// Test cycle: a black bar at the top centre with `phase` white squares, drawn opaquely after the
// HUD so the capture script can read the phase from any frame, dark scenes included. Frames
// outside the cycle have no bar.
void stage_cycle_marker(int phase, WGPUTextureView anyView) {
    CompositeUniforms uniforms{};
    uniforms.debug_mode = 5;
    uniforms.cycle_marker = static_cast<uint32_t>(phase);
    GfxRange range{0, 0};
    if (svc_gfx->push_uniform(mod_ctx, &uniforms, sizeof(uniforms), &range) != MOD_OK) {
        return;
    }
    g_pendingMarkerDraw = DrawPayload{anyView, anyView, anyView, anyView, {anyView, anyView},
        anyView, anyView, range.offset, range.size, 5u};
    g_markerDrawPending = true;
}

// After the opaque lists and before the translucent lists.
void on_scene_after_opaque(ModContext*, const GfxStageContext* stageCtx, void*) {
    tick_retired_targets();
    if (!get_bool_option(g_cvarEnabled, true)) {
        return;
    }
    if (stageCtx == nullptr || stageCtx->struct_size < sizeof(GfxStageContext) ||
        stageCtx->game_view == nullptr || !scene_ready())
    {
        return;
    }
    const bool inside = indoors();
    if (inside != g_lastIndoor || !g_loggedIndoor) {
        g_lastIndoor = inside;
        g_loggedIndoor = true;
        svc_log->info(mod_ctx, inside ? "indoor stage" : "outdoor stage");
    }
    CameraInfo camera = CAMERA_INFO_INIT;
    if (svc_camera->get_camera(mod_ctx, stageCtx->game_view, &camera) != MOD_OK) {
        return;
    }
    // Test cycle: after Cycle Start seconds, step through five phases of Cycle Period seconds each
    // so one game session yields matched frames of every variant. Phase 0 draws nothing; phases
    // 1-4 draw that many black squares at the top centre so a captured frame names its phase.
    //   0 off, 1 on, 2 on without the torch fixes, 3 Shadow Mask, 4 Shadow Mask without them.
    int cyclePhase = -1;
    const int64_t cycleStart = get_int_option(g_cvarCycleStart, 0);
    if (cycleStart > 0) {
        const auto now = std::chrono::steady_clock::now();
        if (!g_cycleClockStarted) {
            g_cycleClock = now;
            g_cycleClockStarted = true;
        }
        const double elapsed = std::chrono::duration<double>(now - g_cycleClock).count();
        const double period =
            static_cast<double>(std::clamp<int64_t>(get_int_option(g_cvarCyclePeriod, 5), 1, 60));
        const double into = elapsed - static_cast<double>(cycleStart);
        if (into >= 0.0 && into < 5.0 * period) {
            cyclePhase = static_cast<int>(into / period);
        }
        if (cyclePhase != g_lastCyclePhase) {
            g_lastCyclePhase = cyclePhase;
            char msg[96];
            std::snprintf(msg, sizeof(msg), "test cycle phase %d at %.1f s", cyclePhase, elapsed);
            svc_log->info(mod_ctx, msg);
        }
    }
    if (cyclePhase == 0) {
        // Off: draw nothing but the marker. Any frame-pooled view satisfies the bindings.
        GfxResolveDesc markerResolve = GFX_RESOLVE_DESC_INIT;
        markerResolve.color = false;
        markerResolve.depth = true;
        GfxResolvedTargets markerTargets = GFX_RESOLVED_TARGETS_INIT;
        if (svc_gfx->resolve_pass(mod_ctx, &markerResolve, &markerTargets) == MOD_OK &&
            markerTargets.depth != nullptr)
        {
            stage_cycle_marker(0, markerTargets.depth);
        }
        return;
    }
    // Phases 2 and 4 are the cycle's B side: the cycleB* settings where they are set (>= 0), and
    // without the torch fixes when Cycle B Without Fixes is on. Elsewhere B equals A.
    const bool sideB = cyclePhase == 2 || cyclePhase == 4;
    const bool fixes = !(sideB && get_bool_option(g_cvarCycleBNoFixes, false));
    const auto sideOption = [&](ConfigVarHandle a, ConfigVarHandle b, int64_t fallback) {
        const int64_t bValue = sideB ? get_int_option(b, -1) : -1;
        return bValue >= 0 ? bValue : get_int_option(a, fallback);
    };
    const int64_t requestedDebug =
        cyclePhase >= 3 ? get_int_option(g_cvarCycleMaskView, 1)
                        : (cyclePhase >= 1 ? 0 : get_int_option(g_cvarDebugView, 0));
    ++g_timingFrame;
    log_timing(g_timingFrame);
    const bool timedFrame =
        g_queries != nullptr && get_bool_option(g_cvarGpuTiming, false) && g_timingFrame % 30 == 0;
    if (get_bool_option(g_cvarLightSurvey, false) || requestedDebug == 4) {
        // Screen positions in the log use the last resolved size (the render size).
        ++g_surveyFrames;
        log_light_survey(camera, g_lastWidth, g_lastHeight, g_surveyFrames % 600 == 300);
    }
    if (requestedDebug == 4) {
        push_light_markers(camera);
        return;
    }
    // The sun or moon: off indoors (Disable Indoors) and below the horizon.
    float dirToLight[3] = {0.0f, 1.0f, 0.0f};
    float fade = 0.0f;
    bool moon = false;
    // Sun Effects off hands the sun and moon to Realtime Sun Shadows (shadow maps): no sun trace,
    // no long shadows, no sun relight. Torch shadows and torch relight keep running.
    const bool sunWanted = get_bool_option(g_cvarSunEffects, true) &&
                           !(inside && get_bool_option(g_cvarIndoorDisable, true)) &&
                           compute_light(dirToLight, fade, moon);
    // Torches, fires and the lantern, indoors and out.
    PointPick picks[kMaxPointLights] = {};
    const int pickCount = get_bool_option(g_cvarPointLights, true)
        ? pick_point_lights(camera,
              static_cast<int>(std::clamp<int64_t>(
                  get_int_option(g_cvarMaxPointLights, kMaxPointLights), 0, kMaxPointLights)),
              fixes && get_bool_option(g_cvarPreferFront, true),
              fixes && get_bool_option(g_cvarSmoothReach, true), picks)
        : 0;
    // Relight strengths (percent); the B side of the test cycle can override them.
    const float relightSun = static_cast<float>(std::clamp<int64_t>(
                                sideOption(g_cvarRelightSun, g_cvarCycleBRelightSun, 30), 0, 100)) /
                            100.0f;
    const float relightPoint =
        static_cast<float>(std::clamp<int64_t>(
            sideOption(g_cvarRelightPoint, g_cvarCycleBRelightPoint, 30), 0, 100)) /
        100.0f;
    float relightLights[kMaxRelightLights][4] = {};
    float relightColors[kMaxRelightLights][4] = {};
    const int relightCount = relightPoint > 0.0f
        ? pick_relight_lights(camera, fixes && get_bool_option(g_cvarPreferFront, true),
              fixes && get_bool_option(g_cvarSmoothReach, true),
              fixes ? static_cast<float>(
                          std::clamp<int64_t>(get_int_option(g_cvarPointLift, 40), 0, 300))
                    : 0.0f,
              relightLights, relightColors)
        : 0;
    const bool sunRelight = sunWanted && relightSun > 0.0f;
    if (!sunWanted && pickCount == 0 && relightCount == 0) {
        return;
    }

    // Normals gate the shadow to light-facing surfaces. The snapshot latches (the first request
    // returns null and enables it from the next frame), and it is absent with MSAA on or on the
    // compatibility renderers; until it arrives every surface is treated as facing the light.
    const bool facingOnly = get_bool_option(g_cvarFacingOnly, true);
    const bool wantNormals = facingOnly || sunRelight || relightCount > 0;
    GfxResolveDesc resolveDesc = GFX_RESOLVE_DESC_INIT;
    resolveDesc.color = false;
    resolveDesc.depth = true;
    gfx_compat::request_normal(resolveDesc, wantNormals);
    GfxResolvedTargets resolved = GFX_RESOLVED_TARGETS_INIT;
    if (svc_gfx->resolve_pass(mod_ctx, &resolveDesc, &resolved) != MOD_OK ||
        resolved.depth == nullptr || resolved.width < 64 || resolved.height < 64)
    {
        return;
    }
    const WGPUTextureView sceneNormal =
        wantNormals ? gfx_compat::resolved_normal(resolved) : nullptr;
    const uint32_t debugView =
        requestedDebug == 6 ? 6u : static_cast<uint32_t>(std::clamp<int64_t>(requestedDebug, 0, 3));
    const float sunLight[4] = {dirToLight[0], dirToLight[1], dirToLight[2], 0.0f};
    const bool sunTraced =
        sunWanted && push_trace(resolved.depth, resolved.width, resolved.height, camera, sunLight,
                         0, debugView, 0.0f, timedFrame);
    // Long shadows: the same trace on a 1/Long Scale depth, so its 60 samples reach 60 x scale
    // screen pixels. Sun only; the composite upsamples it with depth awareness.
    const bool longWanted = sunTraced && get_bool_option(g_cvarLongShadows, true) &&
                            !(sideB && get_bool_option(g_cvarCycleBNoLong, false));
    bool longTraced = false;
    if (longWanted) {
        const uint32_t scale =
            static_cast<uint32_t>(std::clamp<int64_t>(get_int_option(g_cvarLongScale, 4), 2, 8));
        const uint32_t lowWidth = std::max(resolved.width / scale, 16u);
        const uint32_t lowHeight = std::max(resolved.height / scale, 16u);
        if (ensure_target(kLowDepthTarget, lowWidth, lowHeight)) {
            ComputePayload downsample{};
            downsample.sceneDepth = resolved.depth;
            downsample.shadowOut = g_targets[kLowDepthTarget].view;
            downsample.downsample = 1;
            downsample.workgroupsYZ[0][0] = (lowWidth + 7) / 8;
            downsample.workgroupsYZ[0][1] = (lowHeight + 7) / 8;
            downsample.timedSlot = kNotTimed;
            longTraced = svc_gfx->push_compute(
                             mod_ctx, g_computeType, &downsample, sizeof(downsample)) == MOD_OK &&
                         push_trace(g_targets[kLowDepthTarget].view, lowWidth, lowHeight, camera,
                             sunLight, kLongTarget, debugView, 0.0f, timedFrame);
        }
    }
    // Fixture lights sit inside their bowls and ovens (the hearth in Link's house is 30 units
    // below the floor), so the fixture would shadow everything around it. Lift the light toward
    // the flame and let nothing within Ignore Radius of it cast.
    const float lift = fixes ? static_cast<float>(std::clamp<int64_t>(
                                   get_int_option(g_cvarPointLift, 40), 0, 300))
                             : 0.0f;
    const float ignoreRadius = fixes ? static_cast<float>(std::clamp<int64_t>(
                                           get_int_option(g_cvarPointIgnore, 80), 0, 1000))
                                     : 0.0f;
    const float focal =
        camera.proj_from_view[1 * 4 + 1] * 0.5f * static_cast<float>(resolved.height);
    bool pointTraced[kMaxPointLights] = {};
    bool anyPoint = false;
    for (int i = 0; i < pickCount; ++i) {
        picks[i].position[1] += lift;
        const float pointLight[4] = {
            picks[i].position[0], picks[i].position[1], picks[i].position[2], 1.0f};
        // Ignore Radius in pixels at the light's own distance (0 when it is behind the camera).
        const cXyz lightPos{picks[i].position[0], picks[i].position[1], picks[i].position[2]};
        float sx = 0.0f, sy = 0.0f, sd = 0.0f, sw = 0.0f;
        const float ignorePx =
            project_point(camera, lightPos, resolved.width, resolved.height, sx, sy, sd, sw)
                ? ignoreRadius * focal / sw
                : 0.0f;
        pointTraced[i] = push_trace(resolved.depth, resolved.width, resolved.height, camera,
            pointLight, 1 + i, debugView, ignorePx, timedFrame);
        anyPoint = anyPoint || pointTraced[i];
    }
    if (!sunTraced && !anyPoint && !sunRelight && relightCount == 0) {
        return;
    }

    CompositeUniforms uniforms{};
    std::memcpy(uniforms.world_from_proj, camera.world_from_proj, sizeof(uniforms.world_from_proj));
    std::memcpy(uniforms.camera_eye, camera.eye, sizeof(uniforms.camera_eye));
    const float moonScale = moon
        ? static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarMoonStrength, 50), 0, 100)) /
              100.0f
        : 1.0f;
    uniforms.strength = !sunTraced ? 0.0f
        : fade * moonScale *
              static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarStrength, 50), 0, 100)) /
              100.0f;
    uniforms.sun_active = sunTraced ? 1u : 0u;
    uniforms.far_active = longTraced ? 1u : 0u;
    uniforms.far_strength = longTraced
        ? uniforms.strength *
              static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarLongStrength, 80), 0, 100)) /
              100.0f
        : 0.0f;
    // Relight. Sun key colour: warm by day, cool by moonlight; the side turned away darkens toward
    // the sky colour. Both fade at the horizon like the shadows.
    if (sunRelight) {
        const float key[3] = {moon ? 0.75f : 1.0f, moon ? 0.85f : 0.93f, moon ? 1.0f : 0.82f};
        std::memcpy(uniforms.relight_sun_color, key, sizeof(key));
        uniforms.relight_sun_color[3] = relightSun * fade * moonScale;
        float sky[3] = {1.0f, 1.0f, 1.0f};
        compute_sky_tint(sky);
        for (int c = 0; c < 3; ++c) {
            uniforms.relight_back_color[c] = 1.0f - 0.5f * sky[c];
        }
        uniforms.relight_back_color[3] = dirToLight[1];  // n.l of flat ground (world up)
    }
    std::memcpy(uniforms.relight_lights, relightLights, sizeof(relightLights));
    std::memcpy(uniforms.relight_colors, relightColors, sizeof(relightColors));
    uniforms.relight_params[0] = relightPoint;
    uniforms.relight_params[3] = static_cast<float>(relightCount);
    std::memcpy(
        uniforms.view_from_world, camera.view_from_world, sizeof(uniforms.view_from_world));
    const float pointStrength = static_cast<float>(std::clamp<int64_t>(
                                    sideOption(g_cvarPointStrength, g_cvarCycleBStrength, 65), 0,
                                    100)) /
                                100.0f;
    // Reach falloff, in percent of the light's reach: full shadow up to Falloff Start, none from
    // Falloff End.
    const float falloffStart = static_cast<float>(std::clamp<int64_t>(
                                   sideOption(g_cvarFalloffStart, g_cvarCycleBFalloffStart, 60),
                                   0, 300)) /
                               100.0f;
    const float falloffEnd = std::max(falloffStart + 0.01f,
        static_cast<float>(std::clamp<int64_t>(
            sideOption(g_cvarFalloffEnd, g_cvarCycleBFalloffEnd, 130), 1, 400)) /
            100.0f);
    for (int i = 0; i < kMaxPointLights; ++i) {
        if (i < pickCount && pointTraced[i]) {
            std::memcpy(uniforms.point_lights[i], picks[i].position, sizeof(picks[i].position));
            uniforms.point_lights[i][3] = picks[i].reach;
            uniforms.point_params[i][0] = pointStrength;
            uniforms.point_params[i][1] = 1.0f;
            uniforms.point_params[i][2] = falloffStart;
            uniforms.point_params[i][3] = falloffEnd;
        }
    }
    uniforms.relight_params[1] = falloffStart;
    uniforms.relight_params[2] = falloffEnd;
    uniforms.tint[0] = uniforms.tint[1] = uniforms.tint[2] = 1.0f;
    const float tintStrength =
        static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarTint, 0), 0, 100)) / 100.0f;
    uniforms.tint_strength =
        (tintStrength > 0.0f && compute_sky_tint(uniforms.tint)) ? tintStrength : 0.0f;
    if (get_bool_option(g_cvarDistanceFade, true)) {
        uniforms.fade_start = static_cast<float>(
            std::clamp<int64_t>(get_int_option(g_cvarFadeStart, 8000), 0, 200000));
        uniforms.fade_end = static_cast<float>(
            std::clamp<int64_t>(get_int_option(g_cvarFadeEnd, 25000), 0, 300000));
    } else {
        uniforms.fade_start = 1.0e12f;
        uniforms.fade_end = 1.0e12f;
    }
    // Direction toward the light in view space: view_from_world x (dir, 0), column-major.
    for (int r = 0; r < 3; ++r) {
        uniforms.light_view[r] = camera.view_from_world[0 * 4 + r] * dirToLight[0] +
                                 camera.view_from_world[1 * 4 + r] * dirToLight[1] +
                                 camera.view_from_world[2 * 4 + r] * dirToLight[2];
    }
    // Terminator Softness 0-100 -> an n.l band of 0.02-0.5.
    uniforms.facing_band = std::max(0.02f,
        static_cast<float>(std::clamp<int64_t>(get_int_option(g_cvarTerminator, 20), 0, 100)) /
            200.0f);
    uniforms.has_normals = sceneNormal != nullptr ? 1u : 0u;
    uniforms.debug_mode = debugView;
    if (cyclePhase > 0) {
        stage_cycle_marker(cyclePhase, resolved.depth);
    }

    // Diagnostic: where the light is, so a wrong direction can be told from a tuning problem.
    // Logged when the sun/moon switches and, with Light Log on, every 600 frames.
    ++g_frameCount;
    const int lightKind = !sunTraced ? -2 : (moon ? 1 : 0);
    // Also logged at frames 300, 600, 900 and 1200 of a session: the first frame's camera is often
    // still the loading one.
    const bool earlyLog = g_frameCount <= 1200 && g_frameCount % 300 == 0;
    if (sunTraced && (lightKind != g_lastLightKind || earlyLog ||
                         (get_bool_option(g_cvarLightLog, false) && g_frameCount % 600 == 0)))
    {
        g_lastLightKind = lightKind;
        char msg[256];
        std::snprintf(msg, sizeof(msg),
            "%s: daytime %.1f, toward light world (%.2f, %.2f, %.2f) view (%.2f, %.2f, %.2f), "
            "screen (%.0f, %.0f) w %+.0f, fade %.2f, normals %s",
            moon ? "moon" : "sun", static_cast<double>(dKy_getEnvlight()->daytime),
            static_cast<double>(dirToLight[0]), static_cast<double>(dirToLight[1]),
            static_cast<double>(dirToLight[2]), static_cast<double>(uniforms.light_view[0]),
            static_cast<double>(uniforms.light_view[1]), static_cast<double>(uniforms.light_view[2]),
            static_cast<double>(g_lastLightCoordinate[0]),
            static_cast<double>(g_lastLightCoordinate[1]),
            static_cast<double>(g_lastLightCoordinate[3]), static_cast<double>(fade), sceneNormal != nullptr ? "yes" : "no");
        svc_log->info(mod_ctx, msg);
    }

    GfxRange uniformRange{0, 0};
    if (svc_gfx->push_uniform(mod_ctx, &uniforms, sizeof(uniforms), &uniformRange) != MOD_OK) {
        return;
    }
    if (!sunTraced) {
        g_lastLightKind = lightKind;
    }
    const DrawPayload drawPayload{resolved.depth, sunTraced ? g_targets[0].view : resolved.depth,
        sceneNormal != nullptr ? sceneNormal : resolved.depth, resolved.depth,
        {pointTraced[0] ? g_targets[1].view : resolved.depth,
            pointTraced[1] ? g_targets[2].view : resolved.depth},
        longTraced ? g_targets[kLongTarget].view : resolved.depth,
        longTraced ? g_targets[kLowDepthTarget].view : resolved.depth, uniformRange.offset,
        uniformRange.size, debugView};
    if (debugView != 0) {
        g_pendingDebugDraw = drawPayload;
        g_debugDrawPending = true;
    } else {
        svc_gfx->push_draw(mod_ctx, g_drawType, &drawPayload, sizeof(drawPayload));
    }
}

// The last stage of the frame: push the staged debug view over the finished frame.
void push_cycle_marker();

void on_frame_after_hud(ModContext*, const GfxStageContext*, void*) {
    if (!g_debugDrawPending) {
        push_cycle_marker();
        return;
    }
    g_debugDrawPending = false;
    svc_gfx->push_draw(mod_ctx, g_drawType, &g_pendingDebugDraw, sizeof(g_pendingDebugDraw));
    push_cycle_marker();
}

void push_cycle_marker() {
    if (g_markerDrawPending) {
        g_markerDrawPending = false;
        svc_gfx->push_draw(mod_ctx, g_drawType, &g_pendingMarkerDraw, sizeof(g_pendingMarkerDraw));
    }
}

// ---- UI -----------------------------------------------------------------------------------------

void add_control(UiElementHandle pane, const UiControlDesc& desc) {
    svc_ui->pane_add_control(mod_ctx, pane, &desc, nullptr);
}

void add_toggle(UiElementHandle pane, const char* label, ConfigVarHandle cvar, const char* help) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_TOGGLE;
    control.label = label;
    control.help_rml = help;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = cvar;
    add_control(pane, control);
}

void add_number(UiElementHandle pane, const char* label, ConfigVarHandle cvar, const char* help,
    int64_t min, int64_t max, int64_t step, const char* suffix) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_NUMBER;
    control.label = label;
    control.help_rml = help;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = cvar;
    control.min = min;
    control.max = max;
    control.step = step;
    control.suffix = suffix;
    add_control(pane, control);
}

void add_select(UiElementHandle pane, const char* label, ConfigVarHandle cvar, const char* help,
    const char** options, size_t optionCount) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_SELECT;
    control.label = label;
    control.help_rml = help;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = cvar;
    control.options = options;
    control.option_count = optionCount;
    add_control(pane, control);
}

ModResult build_controls_tab(
    ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle right, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Effect");
    add_toggle(left, "Enabled", g_cvarEnabled, "Enables the contact shadows.");
    add_number(left, "Strength", g_cvarStrength,
        "How much a fully shadowed pixel is darkened.", 0, 100, 5, "%");
    add_number(left, "Moon Strength", g_cvarMoonStrength,
        "Shadow strength at night, as a share of Strength.", 0, 100, 5, "%");
    add_number(left, "Sky Tint", g_cvarTint,
        "Tints shadows toward the sky colour so they read as skylit instead of grey.", 0, 100, 5,
        "%");
    add_toggle(left, "Sun Effects", g_cvarSunEffects,
        "Sun and moon shadows, long shadows and sun relight. Turn off when Realtime Sun Shadows "
        "draws the sun's shadows with shadow maps; torch shadows and torch relight keep running.");
    add_toggle(left, "Disable Indoors", g_cvarIndoorDisable,
        "Turns the sun and moon shadows off on indoor stages, where there is no sun to cast from. "
        "Torch and fire shadows still run.");
    add_toggle(left, "Sunlit Surfaces Only", g_cvarFacingOnly,
        "Shadows only surfaces that face the sun. Surfaces facing away are already shaded by the "
        "game's lighting; without this they darken across their whole face.");
    add_number(left, "Terminator Softness", g_cvarTerminator,
        "How gradually shadowing fades in as a surface turns toward the sun.", 0, 100, 5, "%");

    svc_ui->pane_add_section(mod_ctx, left, "Relight");
    add_number(left, "Sun Relight", g_cvarRelightSun,
        "Lights the game's baked surfaces by the sun or moon: surfaces facing it brighten and "
        "warm, surfaces turned away darken toward the sky colour.",
        0, 100, 5, "%");
    add_number(left, "Torch Relight", g_cvarRelightPoint,
        "Lights surfaces near torches and fires in the flame's colour, by how they face it. Up to "
        "8 lights, no trace.",
        0, 100, 5, "%");

    svc_ui->pane_add_section(mod_ctx, left, "Torches and Fires");
    add_toggle(left, "Point Light Shadows", g_cvarPointLights,
        "Traces shadows from the nearest torches, fires and the lit lantern, indoors and out.");
    add_number(left, "Point Strength", g_cvarPointStrength,
        "How much a fully shadowed pixel is darkened near a torch or fire.", 0, 100, 5, "%");
    add_number(left, "Max Lights", g_cvarMaxPointLights,
        "How many point lights are traced at once. Each one is another full-screen trace.", 0, 2,
        1, nullptr);
    add_number(left, "Falloff Start", g_cvarFalloffStart,
        "Shadows are full strength up to this share of a light's reach.", 0, 300, 5, "%");
    add_number(left, "Falloff End", g_cvarFalloffEnd,
        "Shadows are gone from this share of a light's reach.", 1, 400, 5, "%");
    add_number(left, "Light Lift", g_cvarPointLift,
        "Moves each light up toward its flame. The game places fire lights inside their "
        "braziers and ovens.",
        0, 300, 10, nullptr);
    add_number(left, "Ignore Radius", g_cvarPointIgnore,
        "Nothing within this distance of a light casts its shadow, so the brazier or oven "
        "holding the flame does not shadow the room.",
        0, 1000, 10, nullptr);
    add_toggle(left, "Prefer Lights In View", g_cvarPreferFront,
        "Skips lights whose reach is entirely behind the camera and ranks lights behind it lower.");
    add_toggle(left, "Smooth Flicker", g_cvarSmoothReach,
        "Smooths each flame's flickering reach so its shadow does not pulse.");

    svc_ui->pane_add_section(mod_ctx, left, "Long Shadows");
    add_toggle(left, "Long Shadows", g_cvarLongShadows,
        "A second sun trace at low resolution, so fences, trees and buildings cast shadows "
        "several times longer than the contact trace reaches.");
    add_number(left, "Long Scale", g_cvarLongScale,
        "Resolution divisor of the long trace. 4 reaches about 240 screen pixels.", 2, 8, 1,
        nullptr);
    add_number(left, "Long Strength", g_cvarLongStrength,
        "Long-shadow darkening as a share of Strength.", 0, 100, 5, "%");
    add_number(left, "Long Bias", g_cvarLongBias,
        "Receiver bias of the long trace. Removes stripes on distant, slanted ground.", 0, 100, 5,
        "%");

    svc_ui->pane_add_section(mod_ctx, left, "Length");
    add_number(left, "Near Length", g_cvarLength,
        "Shadow length in pixels close to the camera (60 = the full trace). Shorter keeps "
        "curved surfaces such as Link's cap from banding.",
        4, 60, 1, "px");
    add_number(left, "Far Length", g_cvarLengthFar,
        "Shadow length in pixels far from the camera. Set equal to Near Length to disable the "
        "ramp.",
        4, 60, 1, "px");
    add_number(left, "Ramp Start", g_cvarLengthRampStart,
        "Camera distance where the length starts ramping toward Far Length.", 0, 60000, 500,
        nullptr);
    add_number(left, "Ramp End", g_cvarLengthRampEnd,
        "Camera distance where Far Length is reached.", 0, 100000, 500, nullptr);

    svc_ui->pane_add_section(mod_ctx, right, "Trace");
    add_number(right, "Thickness", g_cvarThickness,
        "Assumed occluder thickness, in hundredths of a percent of the remaining depth range. "
        "Higher fills shadows behind thin casters; too high casts from the background.",
        5, 500, 5, nullptr);
    add_number(right, "Edge Threshold", g_cvarEdgeThreshold,
        "Depth difference treated as a geometric edge, in hundredths of a percent.", 25, 1000, 25,
        nullptr);
    add_number(right, "Contrast", g_cvarContrast,
        "Sharpens the transition from lit to shadowed.", 1, 8, 1, nullptr);
    add_toggle(right, "Ignore Edge Pixels", g_cvarIgnoreEdges,
        "Pixels on a depth edge do not cast. Reduces halos at silhouettes.");
    add_number(right, "Receiver Bias", g_cvarBias,
        "Lightens self-shadowing everywhere. A blunt fix; prefer a shorter Near Length.", 0, 100,
        5, "%");

    svc_ui->pane_add_section(mod_ctx, right, "Distance");
    add_toggle(right, "Distance Fade", g_cvarDistanceFade,
        "Fades the shadows out with camera distance so far, fogged geometry is not darkened.");
    add_number(right, "Fade Start", g_cvarFadeStart, "Camera distance where the fade begins.", 0,
        200000, 500, nullptr);
    add_number(right, "Fade End", g_cvarFadeEnd, "Camera distance where shadows are gone.", 0,
        300000, 500, nullptr);

    svc_ui->pane_add_section(mod_ctx, right, "Debug");
    static const char* kDebugOptions[] = {"Off", "Shadow Mask", "Edge Mask", "Raw Trace",
        "Light Markers", "(internal)", "Relight"};
    add_select(right, "Debug View", g_cvarDebugView,
        "Shadow Mask: the darkening actually applied (white = none). Edge Mask: the trace's edge "
        "detection. Raw Trace: the traced visibility before the sunlit-surface and distance fades.",
        kDebugOptions, 7);
    add_toggle(right, "Light Survey", g_cvarLightSurvey,
        "Logs the game's point lights (position, colour, power) whenever the room or the set of "
        "lights changes. Light Markers draws them on screen, indoors too.");
    add_toggle(right, "GPU Timing", g_cvarGpuTiming,
        "Times each trace every 30th frame and logs the averages. Needs a build with GPU "
        "timestamps (the profiling host).");
    add_toggle(right, "Light Log", g_cvarLightLog,
        "Writes the sun or moon direction to the log every 600 frames.");
    add_number(right, "Daytime Override", g_cvarDaytimeOverride,
        "Moves only this mod's light to the given time of day, in degrees (180 = noon). -1 uses "
        "the game's time. For checking the trace; the game's own time is untouched.",
        -1, 359, 15, nullptr);
    return MOD_OK;
}

void on_controls_window_closed(ModContext*, UiWindowHandle, void*) {
    g_controlsWindow = 0;
}

void on_open_controls(ModContext*, void*) {
    if (g_controlsWindow != 0) {
        return;
    }
    UiTabDesc tabs[1] = {UI_TAB_DESC_INIT};
    tabs[0].title = "Controls";
    tabs[0].build = build_controls_tab;
    UiWindowDesc desc = UI_WINDOW_DESC_INIT;
    desc.tabs = tabs;
    desc.tab_count = 1;
    desc.on_closed = on_controls_window_closed;
    if (svc_ui->window_push(mod_ctx, &desc, &g_controlsWindow) != MOD_OK) {
        svc_log->error(mod_ctx, "failed to open Contact Shadows controls window");
    }
}

ModResult build_panel(ModContext*, UiElementHandle panel, void*, ModError*) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_TOGGLE;
    control.label = "Enabled";
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = g_cvarEnabled;
    add_control(panel, control);

    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_BUTTON;
    control.label = "Open Controls";
    control.on_pressed = on_open_controls;
    add_control(panel, control);
    return MOD_OK;
}

ModResult register_bool_option(
    const char* name, bool defaultValue, ConfigVarHandle& outHandle, ModError* error) {
    ConfigVarDesc cvarDesc = CONFIG_VAR_DESC_INIT;
    cvarDesc.name = name;
    cvarDesc.type = CONFIG_VAR_BOOL;
    cvarDesc.default_bool = defaultValue;
    if (svc_config->register_var(mod_ctx, &cvarDesc, &outHandle) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register Contact Shadows option");
    }
    return MOD_OK;
}

ModResult register_int_option(
    const char* name, int64_t defaultValue, ConfigVarHandle& outHandle, ModError* error) {
    ConfigVarDesc cvarDesc = CONFIG_VAR_DESC_INIT;
    cvarDesc.name = name;
    cvarDesc.type = CONFIG_VAR_INT;
    cvarDesc.default_int = defaultValue;
    if (svc_config->register_var(mod_ctx, &cvarDesc, &outHandle) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register Contact Shadows option");
    }
    return MOD_OK;
}

}  // namespace

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
    ModResult result = svc_resource->load(mod_ctx, "bend_sss.wgsl", &g_sssSource);
    if (result == MOD_OK) {
        result = svc_resource->load(mod_ctx, "downsample.wgsl", &g_downsampleSource);
    }
    if (result == MOD_OK) {
        result = svc_resource->load(mod_ctx, "composite.wgsl", &g_compositeSource);
    }
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to load Contact Shadows shaders");
    }

    const struct {
        const char* name;
        bool defaultValue;
        ConfigVarHandle* handle;
    } boolOptions[] = {
        {"effectEnabled", true, &g_cvarEnabled},
        {"ignoreEdges", false, &g_cvarIgnoreEdges},
        {"distanceFade", true, &g_cvarDistanceFade},
        {"indoorDisable", true, &g_cvarIndoorDisable},
        {"facingOnly", true, &g_cvarFacingOnly},
        {"lightLog", false, &g_cvarLightLog},
        {"lightSurvey", false, &g_cvarLightSurvey},
        {"pointLights", true, &g_cvarPointLights},
        {"preferFront", true, &g_cvarPreferFront},
        {"smoothReach", true, &g_cvarSmoothReach},
        {"gpuTiming", false, &g_cvarGpuTiming},
        {"cycleBNoFixes", false, &g_cvarCycleBNoFixes},
        {"longShadows", true, &g_cvarLongShadows},
        {"cycleBNoLong", false, &g_cvarCycleBNoLong},
        {"longIgnoreEdges", true, &g_cvarLongIgnoreEdges},
        {"sunEffects", true, &g_cvarSunEffects},
    };
    for (const auto& opt : boolOptions) {
        result = register_bool_option(opt.name, opt.defaultValue, *opt.handle, error);
        if (result != MOD_OK) {
            return result;
        }
    }
    const struct {
        const char* name;
        int64_t defaultValue;
        ConfigVarHandle* handle;
    } intOptions[] = {
        {"strength", 50, &g_cvarStrength},
        {"moonStrength", 50, &g_cvarMoonStrength},
        {"length", 60, &g_cvarLength},
        {"lengthFar", 60, &g_cvarLengthFar},
        {"lengthRampStart", 3000, &g_cvarLengthRampStart},
        {"lengthRampEnd", 12000, &g_cvarLengthRampEnd},
        {"thickness", 200, &g_cvarThickness},
        {"edgeThreshold", 200, &g_cvarEdgeThreshold},
        {"contrast", 4, &g_cvarContrast},
        {"bias", 0, &g_cvarBias},
        {"fadeStart", 8000, &g_cvarFadeStart},
        {"fadeEnd", 25000, &g_cvarFadeEnd},
        {"skyTint", 0, &g_cvarTint},
        {"terminatorSoftness", 20, &g_cvarTerminator},
        {"daytimeOverride", -1, &g_cvarDaytimeOverride},
        {"pointStrength", 65, &g_cvarPointStrength},
        {"maxPointLights", 2, &g_cvarMaxPointLights},
        {"pointLift", 40, &g_cvarPointLift},
        {"pointIgnoreRadius", 80, &g_cvarPointIgnore},
        {"cycleStart", 0, &g_cvarCycleStart},
        {"cyclePeriod", 5, &g_cvarCyclePeriod},
        {"pointFalloffStart", 60, &g_cvarFalloffStart},
        {"pointFalloffEnd", 130, &g_cvarFalloffEnd},
        {"cycleBStrength", -1, &g_cvarCycleBStrength},
        {"cycleBFalloffStart", -1, &g_cvarCycleBFalloffStart},
        {"cycleBFalloffEnd", -1, &g_cvarCycleBFalloffEnd},
        {"relightSun", 30, &g_cvarRelightSun},
        {"relightPoint", 30, &g_cvarRelightPoint},
        {"cycleBRelightSun", -1, &g_cvarCycleBRelightSun},
        {"cycleBRelightPoint", -1, &g_cvarCycleBRelightPoint},
        {"cycleMaskView", 1, &g_cvarCycleMaskView},
        {"longScale", 4, &g_cvarLongScale},
        {"longStrength", 80, &g_cvarLongStrength},
        {"longBias", 30, &g_cvarLongBias},
        {"debugMode", 0, &g_cvarDebugView},
    };
    for (const auto& opt : intOptions) {
        result = register_int_option(opt.name, opt.defaultValue, *opt.handle, error);
        if (result != MOD_OK) {
            return result;
        }
    }

    if (svc_gfx->get_device_info(mod_ctx, &g_deviceInfo) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to query device info");
    }
    init_timing();
    if (!build_sss_pipeline() || !build_downsample_pipeline()) {
        return mods::set_error(error, MOD_ERROR, "failed to create Contact Shadows trace pipeline");
    }
    // The composite pipelines are built lazily; see ensure_composite_pipelines.

    GfxComputeTypeDesc computeDesc = GFX_COMPUTE_TYPE_DESC_INIT;
    computeDesc.label = "contact shadows trace";
    computeDesc.callback = on_compute;
    if (svc_gfx->register_compute_type(mod_ctx, &computeDesc, &g_computeType) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register compute type");
    }
    GfxDrawTypeDesc drawDesc = GFX_DRAW_TYPE_DESC_INIT;
    drawDesc.label = "contact shadows composite";
    drawDesc.draw = on_draw;
    if (svc_gfx->register_draw_type(mod_ctx, &drawDesc, &g_drawType) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to register draw type");
    }
    GfxStageHookDesc stageDesc = GFX_STAGE_HOOK_DESC_INIT;
    stageDesc.callback = on_scene_after_opaque;
    if (svc_gfx->register_stage_hook(
            mod_ctx, GFX_STAGE_SCENE_AFTER_OPAQUE, &stageDesc, &g_afterOpaqueHook) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to register stage hook");
    }
    stageDesc.callback = on_frame_after_hud;
    if (svc_gfx->register_stage_hook(
            mod_ctx, GFX_STAGE_FRAME_AFTER_HUD, &stageDesc, &g_afterHudHook) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to register stage hook");
    }

    UiModsPanelDesc panelDesc = UI_MODS_PANEL_DESC_INIT;
    panelDesc.build = build_panel;
    svc_ui->register_mods_panel(mod_ctx, &panelDesc);

    svc_log->info(mod_ctx, "contact shadows ready");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) { return MOD_OK; }

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    svc_resource->free(mod_ctx, &g_sssSource);
    svc_resource->free(mod_ctx, &g_downsampleSource);
    if (g_downsamplePipeline != nullptr) {
        wgpuComputePipelineRelease(g_downsamplePipeline);
        g_downsamplePipeline = nullptr;
    }
    if (g_downsampleLayout != nullptr) {
        wgpuBindGroupLayoutRelease(g_downsampleLayout);
        g_downsampleLayout = nullptr;
    }
    svc_resource->free(mod_ctx, &g_compositeSource);
    for (auto& target : g_targets) {
        release_target(target);
    }
    for (auto& retired : g_retiredTargets) {
        release_target(retired.target);
    }
    g_retiredTargets.clear();
    if (g_sssPipeline != nullptr) {
        wgpuComputePipelineRelease(g_sssPipeline);
        g_sssPipeline = nullptr;
    }
    if (g_sssLayout != nullptr) {
        wgpuBindGroupLayoutRelease(g_sssLayout);
        g_sssLayout = nullptr;
    }
    release_composite_pipelines();
    g_cvarEnabled = g_cvarStrength = g_cvarMoonStrength = 0;
    g_cvarLength = g_cvarLengthFar = g_cvarLengthRampStart = g_cvarLengthRampEnd = 0;
    g_cvarThickness = g_cvarEdgeThreshold = g_cvarContrast = g_cvarIgnoreEdges = g_cvarBias = 0;
    g_cvarDistanceFade = g_cvarFadeStart = g_cvarFadeEnd = g_cvarTint = 0;
    g_cvarIndoorDisable = g_cvarDebugView = 0;
    g_cvarFacingOnly = g_cvarTerminator = g_cvarLightLog = g_cvarDaytimeOverride = 0;
    g_cvarLightSurvey = g_cvarPointLights = g_cvarPointStrength = g_cvarMaxPointLights = 0;
    g_cvarPointLift = g_cvarPointIgnore = g_cvarPreferFront = g_cvarSmoothReach = 0;
    g_cvarCycleStart = g_cvarCyclePeriod = g_cvarGpuTiming = 0;
    g_cvarFalloffStart = g_cvarFalloffEnd = g_cvarCycleBNoFixes = 0;
    g_cvarCycleBStrength = g_cvarCycleBFalloffStart = g_cvarCycleBFalloffEnd = 0;
    g_cvarRelightSun = g_cvarRelightPoint = g_cvarCycleBRelightSun = g_cvarCycleBRelightPoint = 0;
    g_cvarCycleMaskView = 0;
    g_cvarLongShadows = g_cvarLongScale = g_cvarLongStrength = g_cvarCycleBNoLong = 0;
    g_cvarLongBias = g_cvarLongIgnoreEdges = g_cvarSunEffects = 0;
    g_cycleClockStarted = false;
    g_lastCyclePhase = -2;
    g_timingFrame = 0;
    for (auto& entry : g_reachCache) {
        entry = ReachCache{};
    }
    for (int i = 0; i < kTargetCount; ++i) {
        if (g_readback[i] != nullptr) {
            wgpuBufferRelease(g_readback[i]);
            g_readback[i] = nullptr;
        }
        g_readbackPending[i] = false;
    }
    if (g_resolveBuffer != nullptr) {
        wgpuBufferRelease(g_resolveBuffer);
        g_resolveBuffer = nullptr;
    }
    if (g_queries != nullptr) {
        wgpuQuerySetRelease(g_queries);
        g_queries = nullptr;
    }
    for (auto& previous : g_previousPicks) {
        previous = nullptr;
    }
    g_pickFingerprint = 0;
    g_surveyFingerprint = 0;
    g_surveyFrames = 0;
    g_computeType = 0;
    g_drawType = 0;
    g_afterOpaqueHook = g_afterHudHook = 0;
    g_controlsWindow = 0;
    g_debugDrawPending = false;
    g_loggedIndoor = false;
    g_lastIndoor = false;
    g_frameCount = 0;
    g_lastLightKind = -1;
    return MOD_OK;
}
}
