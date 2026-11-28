#pragma once
#include "mods/svc/config.h"
#include "mods/svc/gfx.h"

namespace capture {
ModResult initialize(const GfxDeviceInfo &device, ConfigVarHandle setting);
void begin(); // Game thread, just before the effect's first resolve.
void after_composite(WGPUTexture raw, WGPUTexture filtered, bool comparable,
                     uint32_t phase);
// Stage boundaries timestamped on timed capture frames, in order. Start is the capture's
// Start command before the resolve and End follows the composite; gpu.csv is End - Start.
enum Stage : uint32_t {
  StageStart,
  StageResolved,
  StageDepth,
  StageColor,
  StageMarch,
  StageDenoise,
  StageTemporal,
  StageEnd,
  StageCount
};
// Render worker: true between a timed frame's Start and End commands.
bool timing();
// Render worker: timestamp a stage boundary outside any pass (no-op unless timing()).
void stage(WGPUCommandEncoder encoder, Stage stage);
void shutdown();
} // namespace capture
