# SteamOS dev loop (the gaming PC)

How mods in this repo get built, tested and installed on the SteamOS PC (RX 9070 XT, 2560×1440),
and the gotchas that cost hours to find. AI sessions on that machine: read this before touching the
game.

## Two Steam entries

| Steam entry | Launches | Mods folder | Use |
| :-- | :-- | :-- | :-- |
| **Dusklight** | `Dusklight.AppImage` | the game's default (`~/.local/share/TwilitRealm/Dusklight/mods`) | stock play; leave alone |
| **Dusklight SSGI** | `Dusklight.AppImage --mods <GAME_DIR>/mods-ssgi` | `<GAME_DIR>/mods-ssgi` | **experiments**: install test builds here |

`GAME_DIR` is `/run/media/deck/ssd2/Games/Dusklight`. That folder also holds the disc image and
the texture pack. The SSGI entry was added through Steam's *Add a Non-Steam Game* from
`~/.local/share/applications/dusklight-ssgi.desktop`.

**Both entries share one `config.json`** (`~/.local/share/TwilitRealm/Dusklight/config.json`) and
the same saves. A mod's settings sit there under `mod.<escaped id>.<name>`. The escaping turns `.`
into `_` and `_` into `__`, so `dev.automata.contact_shadows` becomes
`mod.dev_automata_contact__shadows.*`. A wrong name is ignored silently. Settings for mods the plain
entry does not load are harmless there; the game keeps them.

As of 2026-11-28, `mods-ssgi` holds SSILVB (bounce 1000% via config), VBAO, Deferred Fog, Contact
Shadows (`sunEffects=false`), Realtime Sun Shadows and Celestial Orbit. On 2026-11-29 Realtime Sun
Shadows was replaced by 1.16.0 (Smooth Curved Surfaces), a linux-only local build from
`fix/face-faceting`. Earlier versions are backed up under
`~/Projects/ssilvb-phase2/backup-before-rss/` and `~/Projects/ssilvb-phase2/backups/`.

## The loop

There is no compiler on this machine. CI builds every push in about a minute.

**Local build, no push:** `tools/steamos/local_build.sh <mod> [<mod>...]` builds the committed
tree for linux-x86_64 in a rootless podman Ubuntu 24.04 container (CI's Linux leg) and leaves
`~/Projects/ssilvb-phase2/local-build/src/build/mods/<mod>.dusk`. Uncommitted edits are not built.
Good for testing on this machine; releases still come from CI (all platforms, merged).

1. **Change code** on a branch off `ssilvb-stability`, the default branch. Since 2026-11-29 it
   holds everything (the `contact-shadows`, glyph and face-faceting work was fast-forwarded into it).
   Merge finished branches back into it.
2. **Check shaders locally:**
   ```
   ~/Projects/ssilvb-phase2/venv/bin/python -I tools/steamos/wgsl_validate.py mods/<mod>/res/*.wgsl
   ```
   This uses naga through wgpu on the local GPU. CI does not validate WGSL for most mods.
3. **Push.** The GitHub token is stored in `~/.config/dusklight-mods/github-token` (mode 600, a
   fine-grained token for this repo only). The repo's git config has a credential helper for
   `https://github.com` that reads it, so `git push` works from every worktree, and `env.sh` points
   `GH_TOKEN_FILE` at it. If it expires, replace the file. The token has no `workflow` scope, so a push that edits
   `.github/workflows/*` is rejected. Add a mod to the main `Build` through `CMakeLists.txt`
   instead.
4. **Fetch the build:**
   ```
   tools/steamos/ci.sh
   ```
   It waits for the branch's newest `Build` run and prints the folder of `.dusk` files. The run
   builds against SDK v2.0.0, but the game headers the game-linked mods use are byte-identical in
   v2.0.3, and every hook target was checked identical.
5. **Test headless,** without touching your saves or config: `tools/steamos/capture.sh`. See below.
6. **Install into the SSGI entry:**
   ```
   tools/steamos/install.sh <folder> <mod> [<mod>...]
   ```
   It backs up the folder and `config.json` first, and refuses while the game runs. Then launch
   **Dusklight SSGI** from Steam.

## Headless captures (`tools/steamos/capture.sh`)

`capture.sh <still|cycle|record> <mods-dir> <out-dir> <name> [STAGE,ROOM,POINT,LAYER]` runs the game
in headless gamescope with a throwaway copy of the save and of `config.json`, waits for the save to
load, then grabs frames from PipeWire.

| Env | Meaning |
| :-- | :-- |
| `SLOT` | save slot. Slot 1 is early game (Ordon, Faron). Slot 2 is past Hyrule Field (wolf, Forest Temple, Kakariko). |
| `CVARS` | `"key=value ..."` settings for this run only |
| `DELAY` | seconds before the still grab |
| `APP` | another AppImage, e.g. the profiling host `~/Projects/ssilvb-phase2/hosts/Dusklight-v2.0.3-profile.AppImage`, which has GPU timestamps |

**Scenes used so far** (SLOT, stage):

| Scene | Slot | Stage |
| :-- | :-- | :-- |
| Ordon Village | 1 | `F_SP103,0,0,-1` |
| Link's House | 1 | `R_SP01,4,0,-1` |
| Faron | 1 | no stage |
| Forest Temple entrance | 2 | `D_MN05,0,0,-1` |
| Kakariko | 2 | `F_SP109,0,0,-1` |
| Hyrule Field canyon | 2 | `F_SP121,3,0,-1` |

`src/dusk/map_loader_definitions.h` in the game tree names every stage and room.

**Gotchas:**
- **No parentheses in the stage spec.** `(F_SP103,…)` crashes v2.0.3.
- **The camera turns for ~15 s after load.** Grab at 25 s or later for matched frames, and do not
  reason about view-space light directions from the first frames.
- **Captures stop the game.** They kill the game process, and `capture.sh` refuses to start while
  Dusklight runs. It TERMs before KILLing so the game flushes its log.
- **Never `pkill -f <pattern>` from a shell whose command line contains the pattern.** It kills
  itself.

**A/B in one session.** Contact Shadows has a test cycle. Set
`CVARS="mod.dev_automata_contact__shadows.cycleStart=25"` and use `capture.sh cycle`. The mod steps
through off / on / on-B / mask / mask-B, five seconds each, marked by a bar at the top centre. Then
`tools/steamos/cycle.py <out-dir> <name>` sorts the grabs into `<name>-off.png`, `-on.png` and so
on. The `cycleB*` settings define side B (see `docs/contact_shadows.md`).

**Cutscenes and close-ups (Capture Pilot).** A headless run has no controller, so a cutscene stops
at its first text box, and the gameplay camera only shows characters from behind. The test-only
mod `mods/capture_pilot` presses A on a timer. CI never builds it; build it with
`tools/steamos/local_build.sh capture_pilot` and copy the `.dusk` into the **test copy** of the mods
folder, never into `mods-ssgi`. Settings: `pressPeriod` (frames between presses, 0 = off),
`pressStart` (frames before the first, 300), `pressCount` (presses before it stops, 0 = no limit).
A limited `pressCount` freezes the cutscene on one text box, so stills with different settings
show the same shot. Use a DELAY past the last press. Stages that start a cutscene:

| Cutscene | Slot | Stage | `pressCount` → shot (period 60) |
| :-- | :-- | :-- | :-- |
| Opening, Rusl and Link at the Faron spring (dusk) | 1 | `F_SP108,1,21,13` | 12 → Link's face, full screen (DELAY 55) |
| Kakariko reunion with the kids and Renado (day) | 2 | `F_SP109,0,30,-1` | 6 → Talo (DELAY 60); 16 → Renado (DELAY 75) |

The first is the new-game start (`d_s_name.cpp`); the second is the arrival after the Eldin Light
Spirit (`d_s_play.cpp`, point 30). With frame interpolation on, the pilot's frames are game ticks.

**Motion.** `capture.sh record`, then `tools/steamos/flicker.py <out-dir> <name>`, measures
shimmer. Compare against a run with the effect off.

**Cost:**
- **Frame times:** set `CVARS="video.enableVsync=false"` and run with MangoHud
  (`MANGOHUD=1 MANGOHUD_CONFIG=no_display,autostart_log=25,log_duration=10,output_folder=…`). With
  frame interpolation on, frames are uncapped (~400 fps), so the difference in median frame time
  is the cost. With interpolation off, the game runs at 30 fps.
- **Per-pass GPU time:** Contact Shadows' `gpuTiming=true` on the profiling host.

## Starting a new session

Open a new thread in the T3 project **Dusklight Mods**, whose workspace is this repo. Its tracked
folders include the game folder, the capture workspace and the v2.0.3 game source. Say which mod
and which branch. A new mod goes in `mods/<name>/` with an `add_subdirectory` line in
`CMakeLists.txt`; copy `mods/contact_shadows` as the pattern for a game-linked mod without hooks,
or VBAO for a service-only one. Read `CLAUDE.md`, `CONTRIBUTING.md` and this file first.

The read-only game source for the user's build is at `~/Projects/ssilvb-phase2/dusklight-v2.0.3`,
with the aurora submodule checked out. Upstream's own example mods are in its `mods/` folder,
including `shadow_mod`, `ao_mod` and `template_mod`.
