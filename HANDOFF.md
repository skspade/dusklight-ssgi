# Resume SSILVB on the gaming PC

The next test is a **stock Dusklight v2.0.3 capture on SteamOS**, followed by the same capture in a timestamp-enabled v2.0.3 build. The Mac build and synthetic Cornell box and grass tests passed. The previous Linux CI also built the three native mods and reproduced the harness PNGs across two runs. For the RX 9070 XT, headless launch, visual quality, integration with fog and the 2 ms budget are still open. [Previous CI run](https://github.com/skspade/dusklight-mods/actions/runs/46165219368)

## Get the checkout and binaries

From Konsole in Desktop Mode, run the following in Bash. The GitHub CLI needs access to the private repo on the personal account. Run `gh auth login` if needed.

```bash
gh repo clone skspade/dusklight-ssgi
cd dusklight-ssgi
mkdir -p build-pc/{mods,hosts,logs}
```

Download the Linux mods built from this checkout. The two artifact downloads come from the same CI run. If the run for this commit is still building, wait for it to finish before downloading.

```bash
repo=skspade/dusklight-ssgi
head_sha=$(git rev-parse HEAD)
mod_run=$(gh run list -R "$repo" -w ssilvb.yml --commit "$head_sha" --status success --limit 1 --json databaseId --jq '.[0].databaseId // empty')
if [[ -n "$mod_run" ]]; then
  gh run download "$mod_run" -R "$repo" -n ssilvb-v2.0.3-linux-x86_64 -D build-pc/mods &&
  gh run download "$mod_run" -R "$repo" -n ssilvb-companions-v2.0.3-linux-x86_64 -D build-pc/mods
else
  echo "No green SSILVB run for $head_sha. Check the Actions tab before continuing."
fi
```

Use the official stock x86_64 AppImage for the visual run and the previously built profiling AppImage for timing. The profiling workflow builds upstream commit `40457c6adb381928e4b5fef6ed459ed291edd5e2` with Tracy enabled. The checksum below identifies the original profiling artifact.

```bash
gh release download v2.0.3 -R TwilitRealm/dusklight \
  -p Dusklight-v2.0.3-linux-x86_64.AppImage -D build-pc/hosts
gh run download 46164697168 -R skspade/dusklight-mods \
  -n dusklight-v2.0.3-profile-linux-x86_64 -D build-pc/hosts
stock=build-pc/hosts/Dusklight-v2.0.3-linux-x86_64.AppImage
profile=build-pc/hosts/Dusklight-v2.0.3-ssilvb-profile-x86_64.AppImage
echo "345bbbdaa1688f98fde38c45c52999388405388074a8e2c0920565263dff5240  $profile" | sha256sum -c -
chmod +x "$stock" "$profile"
ls -l build-pc/mods/{ssilvb,vbao,deferred_fog}.dusk
```

If an artifact has expired, open **Actions** in this repo, select **SSILVB** (mods) or **Dusklight v2.0.3 profiling host** (AppImage), then **Run workflow** on the default branch. Download the named artifact from that successful run. For a rebuilt profiling host, record its run URL and its own SHA-256. Keep the same mod files for both visual and timing captures.

## Run the first stock/profile pair

Use a working Vulkan driver, the Khronos validation layer and Python 3.12 with the project requirements. Allow several GB of free space per capture. Use a local, writable folder for every run. Files below `build-pc/` are ignored by Git.

```bash
python3.12 -m venv build-pc/venv
source build-pc/venv/bin/activate
python -m pip install -r tools/ssilvb/requirements.txt
```

Set `disc` and `save` to the actual local files. The launcher accepts a GCI or an exported Dusklight save and copies it to a temporary user directory. Use slot 1 first, or slot 3 if it contains the scene you need. The explicit mod directory keeps capture runs separate from the normal install at `~/.local/share/TwilitRealm/Dusklight/mods`.

```bash
disc='/absolute/path/to/Twilight Princess.iso'
save='/absolute/path/to/exported-save.gci'
slot=1
args=(--disc "$disc" --save "$save" --slot "$slot" --mods build-pc/mods)
mode=(--gamescope)
run=build-pc/first
set -o pipefail
python tools/ssilvb/launch_capture.py --game "$stock" "${args[@]}" "${mode[@]}" \
  --out "$run" 2>&1 | tee build-pc/logs/first-stock.log
```

Check for `$run/complete`, review the final and raw GI PNGs, and confirm the RX 9070 XT, Vulkan and validation-layer activation from the runtime diagnostics. If the headless gamescope backend fails, keep the log. In Desktop Mode, have the player start the same command in Konsole with `mode=()` and `run=build-pc/first-windowed`. Use a fresh output name for each attempt. Confirm the window renders at 2560×1440.

After the stock run succeeds, use the same Bash session, settings and camera file for timing.

```bash
python tools/ssilvb/launch_capture.py --game "$profile" "${args[@]}" "${mode[@]}" \
  --camera "$run/camera.txt" --out "$run-profile" 2>&1 | tee build-pc/logs/first-profile.log
python tools/ssilvb/metrics.py "$run" --timing-from "$run-profile" | tee "$run/metrics.txt"
```

The table uses stock images for still flicker, noise and pan ghosting. It checks the matching profiling run for p95 GPU time **below 2.0 ms at 2560×1440**. Record the commit, CI run, scene, preset, validation messages and table. If any row fails, keep both capture directories and diagnose that row before delivering a build. To measure Low, append `--cheap` to `args`, choose a fresh `run`, and repeat both launches with the same save and slot.

## Finish on the PC

- Once the metrics pass, check Hyrule Field at sunset for shimmer in grass and bounce under fog, Ordon interiors for stable color bleed, and a fast pan for trails around newly revealed edges. Use a save for each location. The scripted camera moves relative to the loaded scene.
- Check VBAO alongside SSILVB with SSILVB’s own AO off. Verify fog, translucent objects and bloom draw over the opaque indirect light. Compare the raw, denoised and history-rejection views in **Mods → SSILVB → Open Controls**.
- Keep game files, saves and captures local. Share the passing mod build and the short checklist for the player's final look. Ask before making a major architecture change.

The [implementation and measurement notes](docs/ssilvb.md) describe the passes, harness, settings and thresholds. The SSILVB implementation derives from [automata-rtx/dusklight-mods](https://github.com/automata-rtx/dusklight-mods). Keep the [GPL-3.0 license](LICENSE) and bundled shader notices.

## Phase 2 results on the gaming PC (2026-11-28)

Measured build: commit `73c1819`, [CI run 46186089363](https://github.com/skspade/dusklight-ssgi/actions/runs/46186089363), artifact `ssilvb-v2.0.3-linux-x86_64`, `ssilvb.dusk` SHA-256 `6dd7ea7766012c76ef0570023435061883ac01294722f2028cd023e0bb12db89`. VBAO and Deferred Fog came from the same run's companions artifact.

The images came from the official v2.0.3 AppImage (SHA-256 `87ec2519…`, rev `40457c6`), and the timing from the profiling AppImage (`345bbbda…`). Both ran headless under gamescope 3.17 at 2560×1440 on Vulkan, on the RX 9070 XT with RADV (Mesa 26.2.0-devel). The save was the PAL GCI's slot 1, Faron Woods spring in daylight, with grass, water and Link in the foreground. Both runs replayed the same `camera.txt`, with the same mod bundles and preset.

| Metric | High (2 slices × 6 steps) | Low (2 × 3) | Limit |
| :-- | --: | --: | --: |
| Still flicker, worst frame MAE | 0.00003 | 0.00002 | < 0.005 |
| Still noise, worst frame RMSE | 0.00186 | 0.00129 | < 0.025 |
| Pan trail, worst pose p95 | 0.01321 | 0.01098 | < 0.065 |
| GPU time p95, 2560×1440 | 1.692 ms | 1.365 ms | < 2 ms |

All rows pass. GPU stages for High, as medians in ms: resolve 0.163, depth 0.026, color 0.171, march 0.783, denoise 0.040, temporal 0.352, composite 0.112.

- **Headless capture**: it works once the launcher stops setting `backend.skipPreLaunchUI`. The cause is in `docs/ssilvb.md`, "Capture and measurement on the gaming PC".
- **Validation**: the layer from Steam's runtime loaded through a local manifest. All errors came from Dawn or host creation calls: `VkPipelineRobustnessCreateInfoEXT` 06926–06929 on every `vkCreateGraphicsPipelines`, `vkCreateDevice` 01387 (`swapchain_maintenance1` without `surface_maintenance1`) and `vkCreateSwapchainKHR` 02839. None came from SSILVB's compute pipelines, dispatches or barriers.
- **What got High under 2 ms**: four slices measured 2.33 ms p95 and three measured 2.01 ms, at about 0.31 ms per slice. Two slices kept the GI level of three and raised still noise by a fifth.
- **What did not help** (measured, then reverted): skipping unused temporal work on uncovered pixels (0.352 → 0.363 ms), one invocation per 2×2 quad (0.437 ms), and an emitter normal MIP chain (net 0 ms, 5% dimmer GI).
- **Medium** (3 × 4) now costs about the same as High.
- **Pan trail metric**: the worst pose is driven by Link's idle animation. References are captured 64 frames after the pan frame, so his pose differs. Scenery alone measures 0.0085–0.0095 p95. Filtered GI also lags behind his animated arms on still frames. Reprojection follows only the camera, so moving characters need the in-game look.
- **Run-to-run variation**: raw GI is byte-identical between runs. Filtered GI differs early in a capture, because history starts from the uncontrolled frames before the camera anchors, and converges by frame 647.
