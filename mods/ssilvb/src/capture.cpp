#include "capture.h"
#include "mods/service.hpp"
#include "mods/svc/camera.h"
#include "mods/svc/log.h"
#include "mods/svc/save.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include <zlib.h>

IMPORT_SERVICE(SaveService, svc_save);

namespace capture {
namespace {
constexpr int stillFrames = 64, panFrames = 8, referenceFrames = 64;
constexpr int panStart = 2 * stillFrames, referenceStart = panStart + panFrames;
constexpr int endFrame = referenceStart + panFrames * referenceFrames;
enum class Command { Start, End, Copy, Flush };
struct Payload {
  Command cmd;
  int frame;
  uint32_t phase;
  WGPUTexture final, raw, filtered;
};
GfxDeviceInfo gpu{};
GfxComputeTypeHandle compute = 0;
ConfigVarHandle captureSetting = 0;
std::filesystem::path directory;
CameraOperatorState anchor{};
int frame = 0;
uint32_t jitterPhase = 0;
bool loaded = false, anchored = false, active = false, compare = false;
WGPUTexture rawFrame = nullptr, filteredFrame = nullptr;
std::atomic<bool> failed = false;
WGPUQuerySet queries = nullptr;
WGPUBuffer resolvedTimes = nullptr;
constexpr uint64_t timesSize = StageCount * sizeof(uint64_t);
bool timedFrame = false; // render worker only
struct Plane {
  uint32_t width, height, stride;
  size_t offset;
  WGPUTextureFormat format;
};
struct Readback {
  WGPUBuffer buffer = nullptr;
  std::array<Plane, 3> planes{};
  int frame = 0;
  uint32_t phase = 0;
  size_t timeOffset = 0;
};
Readback pending;

bool selected(int f) {
  if (f < panStart)
    return f % stillFrames >= 24;
  if (f < referenceStart)
    return true;
  return (f - referenceStart) % referenceFrames >= 32;
}

void error(const char *message) {
  if (!failed.exchange(true))
    std::fprintf(stderr, "SSILVB capture failed: %s\n", message);
}

void save_loaded(ModContext *, uint32_t, void *) { loaded = true; }

bool camera(ModContext *, CameraOperatorState *state, void *) {
  bool enabled = false;
  svc_config->get_bool(mod_ctx, captureSetting, &enabled);
  active = false;
  if (!enabled || !loaded || failed || frame >= endFrame)
    return false;
  if (!anchored) {
    const char *dest = std::getenv("SSILVB_CAPTURE_DIR");
    if (!dest) {
      error("set SSILVB_CAPTURE_DIR to a fresh output directory");
      return false;
    }
    directory = dest;
    std::error_code ec;
    if (!std::filesystem::create_directory(directory, ec)) {
      error("output directory must be new");
      return false;
    }
    anchor = *state;
    // Optional exact eye, target, vertical FOV and bank from an earlier run.
    if (const char *path = std::getenv("SSILVB_CAMERA")) {
      std::ifstream in(path);
      for (float &v : anchor.eye)
        in >> v;
      for (float &v : anchor.center)
        in >> v;
      in >> anchor.fovy >> anchor.bank_degrees;
      if (!in || !std::isfinite(anchor.fovy) || anchor.fovy <= 0 ||
          anchor.fovy >= 180) {
        error("invalid camera file");
        return false;
      }
    }
    std::ofstream out(directory / "camera.txt");
    out.precision(9);
    for (float v : anchor.eye)
      out << v << ' ';
    for (float v : anchor.center)
      out << v << ' ';
    out << anchor.fovy << ' ' << anchor.bank_degrees << '\n';
    if (!out) {
      error("cannot write camera anchor");
      return false;
    }
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (gpu.adapter &&
        wgpuAdapterGetInfo(gpu.adapter, &info) == WGPUStatus_Success) {
      std::ofstream device(directory / "device.txt");
      device << (info.backendType == WGPUBackendType_Vulkan ? "Vulkan"
                                                            : "Other")
             << '\n';
      if (info.device.data)
        device.write(info.device.data, info.device.length);
      device << '\n';
      if (info.description.data)
        device.write(info.description.data, info.description.length);
      device << '\n';
      wgpuAdapterInfoFreeMembers(info);
    }
    anchored = true;
  }
  int pose = frame < stillFrames ? 0 : panFrames;
  if (frame >= panStart)
    pose =
        panFrames - 1 -
        (frame < referenceStart ? frame - panStart
                                : (frame - referenceStart) / referenceFrames);
  std::copy_n(anchor.eye, 3, state->eye);
  std::copy_n(anchor.center, 3, state->center);
  state->eye[0] += pose * 10.0f;
  state->fovy = anchor.fovy;
  state->bank_degrees = anchor.bank_degrees;
  active = true;
  return true;
}

WGPUBuffer buffer(WGPUDevice device, uint64_t size, WGPUBufferUsage usage) {
  WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
  d.size = size;
  d.usage = usage;
  return wgpuDeviceCreateBuffer(device, &d);
}

void put32(std::vector<uint8_t> &bytes, uint32_t n) {
  for (int shift : {24, 16, 8, 0})
    bytes.push_back(static_cast<uint8_t>(n >> shift));
}
void chunk(std::vector<uint8_t> &png, const char *tag,
           const std::vector<uint8_t> &bytes) {
  put32(png, static_cast<uint32_t>(bytes.size()));
  size_t start = png.size();
  png.insert(png.end(), tag, tag + 4);
  png.insert(png.end(), bytes.begin(), bytes.end());
  put32(png, crc32(0, png.data() + start, png.size() - start));
}

// GI uses a fixed scale of four linear-light units, the temporal shader's upper
// bound. Write 16-bit RGB so quantization does not dominate the flicker metric.
bool write_png(const Plane &p, const uint8_t *mapped, const char *name,
               bool gi) {
  const size_t bpp = gi ? 6 : 3;
  std::vector<uint8_t> rows((1 + p.width * bpp) * p.height);
  for (uint32_t y = 0; y < p.height; ++y) {
    const uint8_t *src = mapped + p.offset + y * p.stride;
    auto *dest = rows.data() + y * (1 + p.width * bpp) + 1;
    for (uint32_t x = 0; x < p.width; ++x) {
      for (int c = 0; c < 3; ++c) {
        if (gi) {
          uint16_t bits;
          std::memcpy(&bits, src + 8 * x + 2 * c, 2);
          int exp = (bits >> 10) & 31;
          if (exp == 31 || (bits & 0x8000 && (bits & 0x7fff)))
            return false;
          float value = std::ldexp(float((bits & 1023) + (exp ? 1024 : 0)),
                                   std::max(exp, 1) - 25);
          uint16_t code = static_cast<uint16_t>(
              std::lround(std::min(value * .25f, 1.f) * 65535));
          *dest++ = code >> 8;
          *dest++ = code & 255;
        } else {
          bool bgra = p.format == WGPUTextureFormat_BGRA8Unorm ||
                      p.format == WGPUTextureFormat_BGRA8UnormSrgb;
          *dest++ = src[4 * x + (bgra ? 2 - c : c)];
        }
      }
    }
  }
  uLongf count = compressBound(rows.size());
  std::vector<uint8_t> deflated(count);
  if (compress2(deflated.data(), &count, rows.data(), rows.size(),
                Z_BEST_SPEED) != Z_OK)
    return false;
  deflated.resize(count);
  std::vector<uint8_t> png{137, 80, 78, 71, 13, 10, 26, 10}, header;
  put32(header, p.width);
  put32(header, p.height);
  header.insert(header.end(), {uint8_t(gi ? 16 : 8), 2, 0, 0, 0});
  chunk(png, "IHDR", header);
  chunk(png, "IDAT", deflated);
  chunk(png, "IEND", {});
  std::ofstream out(directory / name, std::ios::binary);
  out.write(reinterpret_cast<const char *>(png.data()), png.size());
  out.close();
  return bool(out);
}

// Called by the render worker on a later frame, after the host submitted the
// copy. WaitAnyOnly keeps all callbacks within this call, including during
// unload.
void drain() {
  if (!pending.buffer)
    return;
  bool mapped = false;
  WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
  cb.mode = WGPUCallbackMode_WaitAnyOnly;
  cb.userdata1 = &mapped;
  cb.callback = [](WGPUMapAsyncStatus result, WGPUStringView, void *data,
                   void *) {
    *static_cast<bool *>(data) = result == WGPUMapAsyncStatus_Success;
  };
  WGPUFutureWaitInfo wait = WGPU_FUTURE_WAIT_INFO_INIT;
  wait.future = wgpuBufferMapAsync(pending.buffer, WGPUMapMode_Read, 0,
                                   WGPU_WHOLE_MAP_SIZE, cb);
  if (wgpuInstanceWaitAny(gpu.instance, 1, &wait, UINT64_MAX) !=
          WGPUWaitStatus_Success ||
      !mapped) {
    error("GPU readback failed");
  } else {
    const auto *bytes = static_cast<const uint8_t *>(
        wgpuBufferGetConstMappedRange(pending.buffer, 0, WGPU_WHOLE_MAP_SIZE));
    bool ok = bytes != nullptr;
    for (int i = 0; i < 3 && ok; ++i) {
      char name[64];
      std::snprintf(name, sizeof(name), "%04d-%s.png", pending.frame,
                    i == 0 ? "final" : (i == 1 ? "raw" : "gi"));
      ok = write_png(pending.planes[i], bytes, name, i != 0);
    }
    if (!ok)
      error("invalid image or output write failure");
    if (ok) {
      std::ofstream phases(directory / "phase.csv", std::ios::app);
      phases << pending.frame << ',' << pending.phase << '\n';
      if (!phases)
        error("cannot write sample phase");
    }
    if (bytes && queries) {
      uint64_t times[StageCount];
      std::memcpy(times, bytes + pending.timeOffset, sizeof(times));
      if (times[StageEnd] > times[StageStart]) {
        std::ofstream out(directory / "gpu.csv", std::ios::app);
        out << pending.frame << ','
            << (times[StageEnd] - times[StageStart]) * 1e-6 << '\n';
        // Milliseconds from Start to each later boundary; -1 marks a boundary not written.
        std::ofstream stages(directory / "gpu_stages.csv", std::ios::app);
        stages << pending.frame;
        for (int i = StageResolved; i < StageCount; ++i)
          stages << ','
                 << (times[i] >= times[StageStart] && times[i] != 0
                         ? (times[i] - times[StageStart]) * 1e-6
                         : -1.0);
        stages << '\n';
        if (!out || !stages)
          error("cannot write GPU times");
      }
    }
    wgpuBufferUnmap(pending.buffer);
  }
  wgpuBufferRelease(pending.buffer);
  pending = {};
}

void record(ModContext *, const GfxComputeContext *ctx, const void *bytes,
            size_t size, void *) {
  if (size != sizeof(Payload))
    return;
  Payload p;
  std::memcpy(&p, bytes, size);
  if (p.cmd == Command::Flush) {
    drain();
    if (!failed && !std::ofstream(directory / "complete").put('\n'))
      error("cannot finish capture");
    return;
  }
  if (p.cmd == Command::Start) {
    drain();
    timedFrame = queries != nullptr;
    stage(ctx->encoder, StageStart);
    return;
  }
  if (p.cmd == Command::End) {
    stage(ctx->encoder, StageEnd);
    if (timedFrame)
      wgpuCommandEncoderResolveQuerySet(ctx->encoder, queries, 0, StageCount,
                                        resolvedTimes, 0);
    timedFrame = false;
    return;
  }
  if (failed)
    return;
  WGPUTexture textures[] = {p.final, p.raw, p.filtered};
  size_t total = 0;
  for (int i = 0; i < 3; ++i) {
    auto &dst = pending.planes[i];
    dst.width = wgpuTextureGetWidth(textures[i]);
    dst.height = wgpuTextureGetHeight(textures[i]);
    dst.format = wgpuTextureGetFormat(textures[i]);
    if (i == 0 && dst.format != WGPUTextureFormat_RGBA8Unorm &&
        dst.format != WGPUTextureFormat_BGRA8Unorm &&
        dst.format != WGPUTextureFormat_RGBA8UnormSrgb &&
        dst.format != WGPUTextureFormat_BGRA8UnormSrgb) {
      error("unsupported final image format");
      return;
    }
    dst.offset = total;
    dst.stride = (dst.width * (i ? 8 : 4) + 255) & ~255u;
    total += size_t(dst.stride) * dst.height;
  }
  pending.timeOffset = total;
  pending.frame = p.frame;
  pending.phase = p.phase;
  pending.buffer = buffer(ctx->device, total + timesSize,
                          WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead);
  if (!pending.buffer) {
    error("no readback buffer");
    return;
  }
  for (int i = 0; i < 3; ++i) {
    const auto &plane = pending.planes[i];
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = textures[i];
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = pending.buffer;
    dst.layout.offset = plane.offset;
    dst.layout.bytesPerRow = plane.stride;
    WGPUExtent3D extent{plane.width, plane.height, 1};
    wgpuCommandEncoderCopyTextureToBuffer(ctx->encoder, &src, &dst, &extent);
  }
  if (queries)
    wgpuCommandEncoderCopyBufferToBuffer(ctx->encoder, resolvedTimes, 0,
                                         pending.buffer, total, timesSize);
}

void queue(Command cmd, WGPUTexture final = nullptr) {
  const Payload p{cmd, frame, jitterPhase, final, rawFrame, filteredFrame};
  if (svc_gfx->push_compute(mod_ctx, compute, &p, sizeof(p)) != MOD_OK)
    error("could not queue capture");
}
void final_stage(ModContext *, const GfxStageContext *, void *) {
  if (frame == endFrame) {
    queue(Command::Flush);
    ++frame;
    return;
  }
  if (!active || failed || !filteredFrame)
    return;
  if (selected(frame)) {
    if (!compare) {
      error("capture requires temporal GI, debug views off and emissive bounce "
            "off");
      return;
    }
    GfxResolveDesc d = GFX_RESOLVE_DESC_INIT;
    GfxResolvedTargets t = GFX_RESOLVED_TARGETS_INIT;
    if (svc_gfx->resolve_pass(mod_ctx, &d, &t) != MOD_OK || !t.colorTexture) {
      error("final resolve failed");
      return;
    }
    queue(Command::Copy, t.colorTexture);
  }
  ++frame;
  active = false;
  filteredFrame = nullptr;
}
} // namespace

ModResult initialize(const GfxDeviceInfo &device, ConfigVarHandle setting) {
  gpu = device;
  captureSetting = setting;
  if (wgpuDeviceHasFeature(gpu.device, WGPUFeatureName_TimestampQuery)) {
    WGPUQuerySetDescriptor d = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    d.type = WGPUQueryType_Timestamp;
    d.count = StageCount;
    queries = wgpuDeviceCreateQuerySet(gpu.device, &d);
    resolvedTimes =
        buffer(gpu.device, timesSize,
               WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
  }
  GfxComputeTypeDesc c = GFX_COMPUTE_TYPE_DESC_INIT;
  c.label = "SSILVB capture";
  c.callback = record;
  CameraOperatorDesc cam = CAMERA_OPERATOR_DESC_INIT;
  cam.debug_name = "SSILVB capture";
  cam.priority = 1000;
  cam.operate = camera;
  CameraOperatorHandle cameraHandle{};
  GfxStageHookDesc hook = GFX_STAGE_HOOK_DESC_INIT;
  hook.callback = final_stage;
  GfxStageHookHandle stage{};
  if (svc_gfx->register_compute_type(mod_ctx, &c, &compute) != MOD_OK ||
      svc_camera->register_camera_operator(mod_ctx, &cam, &cameraHandle) !=
          MOD_OK ||
      svc_save->observe_saves(mod_ctx, nullptr, save_loaded, nullptr, nullptr,
                              nullptr) != MOD_OK ||
      svc_gfx->register_stage_hook(mod_ctx, GFX_STAGE_FRAME_AFTER_HUD, &hook,
                                   &stage) != MOD_OK)
    return MOD_ERROR;
  return MOD_OK;
}
void begin() {
  rawFrame = filteredFrame = nullptr;
  if (active && selected(frame))
    queue(Command::Start);
}
void after_composite(WGPUTexture raw, WGPUTexture filtered, bool comparable,
                     uint32_t phase) {
  if (!active)
    return;
  rawFrame = raw;
  filteredFrame = filtered;
  compare = comparable;
  jitterPhase = phase;
  if (selected(frame))
    queue(Command::End);
}
bool timing() { return timedFrame; }
void stage(WGPUCommandEncoder encoder, Stage s) {
  if (timedFrame)
    wgpuCommandEncoderWriteTimestamp(encoder, queries, s);
}
void shutdown() {
  if (pending.buffer)
    wgpuBufferRelease(pending.buffer);
  if (queries)
    wgpuQuerySetRelease(queries);
  if (resolvedTimes)
    wgpuBufferRelease(resolvedTimes);
  pending = {};
  queries = nullptr;
  resolvedTimes = nullptr;
}
} // namespace capture
