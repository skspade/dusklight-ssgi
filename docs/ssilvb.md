# SSILVB for Dusklight v2.0.3

This development build ports automata-rtx’s SSILVB 0.10.0 to the upstream GfxService. The original visibility bitmask gather, edge-aware spatial filter and half-resolution temporal upsampler are in the native mod. GPL-3.0 and the original shader notices ship inside the bundle. The earlier fork design and its history are in [the unreleased notes](unreleased/ssilvb_plan.md).

## Build and check without the game

From a fresh clone, run the following commands.

```sh
cmake -S . -B build-ssilvb -DSSILVB_ONLY=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-ssilvb --target ssilvb_package --parallel 2
```

The package is `build-ssilvb/mods/ssilvb.dusk`. The SSILVB-only configuration fetches tag v2.0.3. An existing unmanaged `dusklight/` takes precedence in upstream CMake, so check its tag or use a fresh clone. The released mods have a separate v2.0.0 build. GitHub Actions builds Linux x64 and macOS arm64 on each push, compiles the WGSL with the SDK’s Dawn compiler, and runs the synthetic scenes twice on Linux Vulkan.

On macOS, install the Vulkan loader, MoltenVK and Khronos validation layers, then run the harness with Rust stable and uv available.

```sh
brew install vulkan-loader molten-vk vulkan-validationlayers
tools/ssilvb/run-mac.sh build-images
```

On Linux, install a Vulkan ICD and the Khronos validation layer, install `tools/ssilvb/requirements.txt` into a Python 3.12 environment, then run `python tools/ssilvb/harness.py build-images`. The standalone harness selects Vulkan explicitly, prints the adapter, ray-casts synthetic color, depth and normals, and dispatches the mod's WGSL through wgpu-native. It saves final, raw and accumulated images at a still pose and during a lateral camera move. Eight goldens have cross-driver tolerances of 1.25 mean and 8 at the 99th percentile in 8-bit display levels. CI also requires byte-identical images for two runs on one driver.

The grass test reprojects world points into the preceding analytic depth buffer. It checks the history rejection decision on revealed surfaces and on surfaces whose two horizontal taps agree. It excludes ambiguous silhouettes from that assertion. The still test compares linear GI frame differences after warm-up against the moving raw sample pattern. These checks cover static geometry. Moving characters, particles and screen-edge lighting still need game footage.

## Rendering and settings

Use **Open Controls** in the SSILVB mod pane. Bounce Intensity sets strength, Radius sets the search radius, Quality sets slices and steps, and Temporal Blend sets the equivalent number of samples accumulated per covered pixel. High, the default, uses three slices with six steps per side. Low uses two slices with three steps. Steps set the reach and the bounce brightness, so Low's bounce is dimmer. Slices only add per-frame noise, which temporal accumulation averages out because slice angles rotate every frame. High dropped its fourth slice to fit the 2 ms budget at 2560×1440. Half Resolution and one denoise pass are the defaults. Raw GI, Denoised GI and History rejection show the sampling output, spatial result and depth acceptance decision. White indicates rejected history on geometry.

The renderer supplies encoded view-space normals and acquires the normal attachment one frame after its first request. Like depth and radiance, emitter normals for distant march samples come from a box-averaged MIP chain at the sample's MIP level. Samples within about 14 pixels read the full-resolution normal at their own pixel. SSILVB waits for it and rebuilds its draw pipeline when the live attachment layout changes. Each history tap must independently agree with reprojected view-space depth. Its surviving footprint controls the history weight. Missing half-resolution samples with no matching depth contribute neutral indirect light.

SSILVB composites during `GFX_STAGE_SCENE_AFTER_OPAQUE`. Deferred Fog's hook runs at the subsequent translucent-background list. SSILVB's own AO defaults off so VBAO can own occlusion. The persistent environment probe, sky fill and previous-frame emissive injection are optional and default off for the measured bounce preset. Wolf Senses takes Deferred Fog’s stock-fog exception and needs a separate in-game check for additive GI.

## Capture and measurement on the gaming PC

Install the Linux bundle in `~/.local/share/TwilitRealm/Dusklight/mods`. The launcher accepts an exported GCI or Dusklight save, selects a slot, and places a copy in a temporary user directory. It enables Scripted Capture for that launch. The mod waits for the save-loaded callback, records the starting camera, holds two poses, performs an eight-frame pan, and revisits every pan pose for a stationary reference. It writes the final after-HUD snapshot, raw GI and temporally filtered GI as PNGs. GI images use 16-bit linear RGB with 65535 representing four radiance units. Phase and timing CSVs are keyed by frame. Use a fresh output directory with room for several GB.

```sh
python tools/ssilvb/launch_capture.py --game /path/to/Dusklight.AppImage \
  --disc /path/to/game.iso --save /path/to/save.gci --slot 1 --out field --gamescope
python tools/ssilvb/metrics.py field
```

The headless gamescope path works on SteamOS with gamescope 3.17 and the RX 9070 XT. Omit `--gamescope` for the windowed launch and set the render size to 2560×1440. Use `--camera field/camera.txt` for identical poses on subsequent runs of the same save, and `--cheap` for the cheaper preset. The launcher writes the game log and console output to `<out>-logs`, a sibling of the output directory. A missing completion marker, output frames or measurements fails acceptance.

The launcher deliberately does not set `backend.skipPreLaunchUI`. In v2.0.3, that setting forces the prelaunch UI open when more than one game mode is registered, and the bundled randomizer registers one. With the prelaunch UI open, `mDoMachine` skips `mDoMemCd_ThdInit`, so no memory card thread starts. `--load-save` then spins forever in `dScnLogo_c::nextSceneChange` on logo frame 9. A command-line disc with `--load-save` already skips the prelaunch UI. The launcher also disables `game.pauseOnFocusLost`.

The launcher requests the Khronos validation layer and sets `VK_LOADER_DEBUG=layer`, so the console log shows whether the loader inserted it. The loader skips a missing layer silently. SteamOS ships no layer manifest, but Steam's runtime contains `~/.local/share/Steam/steamrt64/libVkLayer_khronos_validation.so`. Write a manifest for it in a local folder and pass that folder in `VK_ADD_LAYER_PATH`.

The initial acceptance limits are a worst still-frame mean absolute change below 0.005, worst still-frame RMSE below 0.025 against independent averaged raw samples, and a 95th-percentile pan trail below 0.065 in linear radiance. The pan metric measures the component of the error pointing toward the previous pose on pixels with changing reference GI. The full sequence requires 2560×1440, the RX 9070 XT on Vulkan and p95 GPU time below 2.0 ms. The timing brackets the effect's resolve, compute and composite before capture readback. On timed frames, the chain also splits its compute pass at each stage and writes `gpu_stages.csv`. Each row holds the milliseconds from the start to the end of the resolve, depth prefilter, color prefilter, march, denoise, temporal pass and composite, and -1 marks a boundary that frame did not reach. Gameplay keeps the single pass. Emissive injection must be off for comparable timings. Animated scenery, weather and changing exposure can affect the references.

Aurora requests the device timestamp feature only with Tracy enabled. The publicly released v2.0.3 Linux x64 AppImage has the empty profiler implementation. Its visual captures can be scored, but its timing row will fail. Performance acceptance needs a profiling-capable v2.0.3 host and measured GPU timestamps. The Mac harness cannot establish the SteamOS timing or in-game image quality.


For a stock visual capture named `field`, run the separately built profiling host against the same save, slot, mod directory and quality. Pass `--camera field/camera.txt --out field-profile` to the launcher. Run `python tools/ssilvb/metrics.py field --timing-from field-profile` to score stock images and profiling timestamps together. The gate checks that the camera, adapter, save, quality and mod bundle hashes match and verifies the measured resolution on each timed frame.
