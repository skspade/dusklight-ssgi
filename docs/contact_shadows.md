# Contact Shadows

Mod id `dev.automata.contact_shadows`, version 0.7.0. **Experimental.** Developed on the
`contact-shadows` branch (now in `ssilvb-stability`) and tested only on the SteamOS capture setup (v2.0.3, Vulkan, RX 9070 XT).

## What it does

The game bakes the lighting on its world geometry. Only characters get real-time shadows, so
signs, fences, posts and rocks never cast a sun shadow. This mod adds short screen-space shadows
from everything on screen. It traces the depth buffer toward the sun, or toward the moon at night,
and darkens what it finds occluded.

It is the screen-space half of the unreleased Realtime Sun Shadows mod
(`docs/unreleased/realtime_sun_shadows.md`), split out with nothing else:

- Bend Studio's Days Gone screen-space shadows. `res/bend_sss.wgsl` and `src/bend_sss_cpu.h` are
  copied unchanged from that mod. The licence is Apache-2.0 (`res/licenses/`).
- A multiply composite (`res/composite.wgsl`).

It has no shadow map, no draw-list replay and no hooks. It is game-linked only to read three
things: the time of day and sky colour from `g_env_light`, and the indoor flag from
`dKy_Indoor_check`. All three are read on the game thread at `GFX_STAGE_SCENE_AFTER_OPAQUE`.

A screen-space trace has these limits:

- **Shadow length.** Shadows reach at most 60 render pixels from the caster.
- **Off-screen casters.** Anything outside the frame casts nothing.
- **Hidden surfaces.** It sees only the front surface of each object.

So it produces contact shadows (the ground under a fence post, the base of a sign, the side of a
rock), not a full fence shadow across a path.

## Per frame

1. **Gate.** Disabled, no 3D scene (`dComIfGd_getOpaList*` null), or an indoor stage with
   **Disable Indoors** on: draw nothing.
2. **Light direction.** The direction comes from `dScnKy_env_light_c::setSunpos`'s own formula,
   evaluated on `g_env_light.daytime`. When the sun is below the horizon, it uses the moon
   (daytime + 180). Strength fades out below about 11° of elevation.
3. **Resolve.** It resolves depth, plus the authored normal snapshot when **Sunlit Surfaces Only**
   is on.
4. **Trace.** Up to 8 Bend dispatches write an R32Float visibility texture (1 = lit).
5. **Composite.** A multiply draw goes into the scene pass:
   `1 - strength * (1 - visibility) * distance_fade * facing`, optionally tinted toward the sky
   colour. `facing` is `smoothstep(0, band, n·l)` on the authored view-space normal, so only
   surfaces turned toward the light are shadowed. A surface facing away is already in attached
   shadow, which the baked lighting covers. The first build had no such gate: in a backlit Ordon
   Village view it darkened every camera-facing wall, trunk and Link's back across the whole face.
   Without normals (the latch's first frame, MSAA on, compatibility renderers), `facing` is 1.
   Its pipelines are built lazily and rebuilt on `layout.key`.

Debug views (**Shadow Mask**: the applied darkening; **Edge Mask**; **Raw Trace**: visibility
before the facing and distance fades) draw at `GFX_STAGE_FRAME_AFTER_HUD` instead of the
composite.

## Options

| Name | Default | Notes |
| :-- | :-- | :-- |
| `effectEnabled` | on | |
| `strength` | 50 % | darkening of a fully shadowed pixel |
| `moonStrength` | 50 % | share of `strength` at night |
| `skyTint` | 0 % | tints shadows toward `vrbox_sky_col` (peak-normalized, never brightens) |
| `indoorDisable` | on | indoor stages have no sun |
| `facingOnly` | on | shadow only light-facing surfaces (needs the normal snapshot) |
| `terminatorSoftness` | 20 % | n·l band, 0–100 % → 0.02–0.5 |
| `lightLog` | off | log the light direction every 600 frames; it is always logged on a sun/moon switch |
| `length` / `lengthFar` | 60 / 60 px | near and far trace length (60 = the full trace, no falloff); ramps over `lengthRampStart`–`lengthRampEnd` (3000–12000) when they differ |
| `thickness` | 200 | occluder thickness, 1/10000 of the remaining depth range |
| `edgeThreshold` | 200 | depth edge detection, same units |
| `contrast` | 4 | |
| `ignoreEdges` | off | |
| `bias` | 0 % | receiver bias; blunt |
| `distanceFade`, `fadeStart`, `fadeEnd` | on, 8000, 25000 | world units from the camera |
| `debugMode` | 0 | 1 = Shadow Mask, 2 = Edge Mask, 3 = Raw Trace, 4 = Light Markers, 6 = Relight |
| `lightSurvey` | off | log the game's point lights on every room or light-set change |
| `pointLights` | on | trace the nearest torches, fires and lit lantern |
| `pointStrength` | 65 % | darkening of a fully shadowed pixel near a point light |
| `maxPointLights` | 2 | 0–2 point traces per frame |
| `pointLift`, `pointIgnoreRadius` | 40, 80 | world units; see 0.6.0 |
| `preferFront`, `smoothReach` | on, on | see 0.6.0 |
| `cycleStart`, `cyclePeriod` | 0, 5 | test cycle, seconds |
| `gpuTiming` | off | trace timings in the log (needs TimestampQuery) |
| `pointFalloffStart`, `pointFalloffEnd` | 60, 130 | % of reach: full shadow up to start, none from end |
| `cycleB*` | -1 / off | test cycle B side; see 0.7.0 |
| `relightSun`, `relightPoint` | 30, 30 % | relight strengths; see 0.8.0 |
| `cycleMaskView` | 1 | debug view used in test-cycle phases 3 and 4 |
| `longShadows`, `longScale`, `longStrength` | on, 4, 80 % | long-shadow trace; see 0.9.0 |
| `sunEffects` | on | off hands the sun to Realtime Sun Shadows: no sun or long trace, no sun relight; torches keep running |

## Tuning notes (2026-11-28, 2560×1440)

The Realtime Sun Shadows defaults (length 20/40 px, thickness 50) were tuned for a term that only
adds detail on top of a shadow map. On their own, at 1440p, they gave thin lines at contact points
and almost no cast shadow. 0.3.0 uses the full 60 px trace and four times the thickness. In Ordon
Village that gives visible ground shadows from fence rails, posts, the tree trunk, the NPC and the
goat. In Faron Woods the flowers are grounded. Link's cap and hair show no facet banding with
**Sunlit Surfaces Only** on. Sweep at a fixed noon light, share of frame darkened by more than 10%:
defaults 6.5%, length 60 + thickness 200 10.2%, thickness 500 9.7% (no gain).

**Captures need a settled camera.** After `--load-save`, the camera turns for about 15 s. The light
log showed it going from facing away from the sun to facing toward it. Capture at 25 s or later,
otherwise view-space reasoning about the light is wrong. The light direction itself is correct.
Bend's trace and the authored-normal gate agree on it once the camera has settled.

## Point-light survey (diagnostic, for indoor shadows)

The question is whether interiors have light sources that indoor contact shadows could trace from.
The game keeps every active point light in `g_env_light.pointlight[100]` (`LIGHT_INFLUENCE`:
position, colour, power, fluctuation). These come from two places:

- **The stage file:** `plight_set` in `d_kankyo.cpp` loads up to 30 per room.
- **Objects:** torches, candles, fires, bombs and the lantern register through `dKy_plight_set`.

Effect lights are in `efplight[5]`. Indoors, the game copies one of them into `field_0x10a0` as the
light for its own actor shadow (`dKy_setLight_nowroom` area, `d_kankyo.cpp`).

- **Light Survey** (`lightSurvey`) logs the list on every change of stage, room or light set. The
  log gives each light's position, colour, power, distance from Link and screen position, plus the
  game's shadow-light position and `shadow_mode`.
- **Light Markers** (debug view 4) draws the lights over a dimmed colour snapshot, indoors too:
  - a filled disc for a light in front of the geometry at its pixel;
  - a ring for a hidden light;
  - a thin circle for its reach, taking `power` as a world radius. That reading of `power` is an
    unverified assumption.

### Survey results (2026-11-28, v2.0.3, 0.4.0-survey build)

| Room | Lights (power > 0) | Notes |
| :-- | :-- | :-- |
| Link's House `R_SP01` 4 | 1 | hearth fire, colour (175, 93, 0), power 500, flicker on |
| Rusl's House `R_SP01` 5 | 1 | same fire type |
| Sera's Sundries `R_SP01` 1 | 0 | |
| Elde Inn `R_SP109` 2 | 1 | fire, (188, 102, 66), power 500 |
| Renado's Sanctuary `R_SP109` 0 | 0 | |
| Forest Temple `D_MN05` 0 | 15 | torches, (188, 102, 66), power 500; one (140, 85, 30) power 1500 near the entrance |
| Forest Temple `D_MN05` 1 | 9 | torches, plus one (161, 127, 46) power 1000 |

- **No stage-file lights.** Every room reported 0 stage-file entries. All lights come from objects
  (fires, torches).
- **Link's own light.** Every room has one more light at Link's position, colour (80, 80, 200),
  power 0. This is his player light slot, with no lantern lit.
- **The game's indoor shadow light** (`field_0x10a0`, `shadow_mode`) was unset in every room.
- **Positions are right.** Light Markers put each light on its fixture: braziers beside the Forest
  Temple doorway, the stove in Link's house. Every fixture light sits inside its brazier's geometry
  (the ring marker).

## Point-light shadows (0.5.0)

Each frame, up to **Max Lights** (default 2) point lights are traced as well as the sun or moon.
Bend takes a point light as `(world position, 1)`. The same shader and dispatch builder serve
both, and each light has its own R32Float visibility target (slots 1 and 2).

- **Choice of light.** Candidates are `pointlight[]` and `efplight[]` entries with `mPow > 1`.
  Link's idle light has power 0, so it drops out until the lantern is lit. A candidate must lie
  within 3 × `mPow` of Link, or of the camera when there is no player. They are ranked by
  `distance / mPow`, and last frame's picks get a 0.8 score bonus, so the choice does not flip
  between two similar torches. Duplicates (same position) count once. The log records each
  change of pick set.
- **Reach.** `mPow` is the light's range of influence in world units. The game's own light
  selection in `d_kankyo.cpp` only counts a point light within `mPow` of the receiver. Its debug
  slider for the field reads 影響範囲, "range of influence".
- **Composite.** Each point light's shadow is
  `pointStrength × (1 − visibility) × falloff × facing`:
  - falloff is `1 − smoothstep(0.5·reach, reach, distance to light)`;
  - facing is the light-facing check against the direction to the light (view space, through
    `view_from_world`).

  The result is combined with the sun's term by `max`, then the camera-distance fade applies.
  Sky Tint applies only to the sun's part.
- **Indoors.** **Disable Indoors** now turns off only the sun and moon trace; point lights still
  run. With no sun and no light in range, nothing is drawn.

### First in-game results (2026-11-28, build b8d85ea)

- **Link's House.** The hearth light sits at y = −30 inside the stove, below the floor (y ≈ 0). The
  trace darkens the floor and the rug edge in front of the stove, 4.1% of the frame by more than 10%.
  Physically, the stove body blocks a light inside it, but the baked look pools warm light there,
  so the darkening reads wrong.
- **Forest Temple entrance (wolf Link).** The two picked torches are beside and behind the camera.
  Shadows land mostly on the wolf, plus a few thin lines on pillar silhouettes. That is 0.7% of the
  frame, with no visible floor shadow.
- **Flicker.** `mPow` flickers (the hearth read 400 and 500, the big fire 516 to 1500), so the
  reach, and sometimes the pick, change from frame to frame.
- **Cost not measured.** The game renders at 30 fps with frame interpolation off, and gamescope
  headless gave no GPU load in MangoHud, so frame times cannot isolate the cost. Timing needs WGPU
  timestamp queries, as in SSILVB's `capture.cpp`, on the profiling host.

Ideas not yet tried:
- Lift the trace origin to the flame (fixture lights sit inside their bowls and ovens).
- Prefer lights in front of the camera.
- Ignore occluders within a radius of the light, so the fixture does not cast.
- Smooth `mPow` over time.

## Torch fixes, test cycle and GPU timing (0.6.0)

These are the four fixes from the first point-light results. Each has an option, and the test
cycle turns all four off in its phases 2 and 4.

1. **Light Lift** (`pointLift`, 40). Raises each light toward its flame.
2. **Ignore Radius** (`pointIgnoreRadius`, 80 world units). Bend samples closer to the light than
   this radius, projected to pixels at the light's distance, store a depth that can never match.
   This stops the fixture from casting. The sun passes 0, so its trace is unchanged. This is the
   one change to Bend's algorithm, and it is noted in the shader header.
3. **Prefer Lights In View** (`preferFront`). Skips lights whose whole reach is behind the camera
   and multiplies the score by 1.5 for lights behind it.
4. **Smooth Flicker** (`smoothReach`). Applies a per-light exponential moving average to `mPow`
   (α 0.05 per frame, 16-entry cache keyed by the light pointer). It reseeds when a light was
   unseen for more than two frames.

**Test cycle.** Set `cycleStart` (seconds, 0 = off) and `cyclePeriod` (5). After the start, the
mod steps through five phases on its own clock, starting from the first 3D frame:

| Phase | Shows |
| :-- | :-- |
| 0 | off |
| 1 | on |
| 2 | on, fixes off |
| 3 | Shadow Mask |
| 4 | Shadow Mask, fixes off |

During the cycle, a black bar at the top centre (drawn after the HUD) carries one white 12 px
square per phase number, so any captured frame shows its phase, dark scenes included. Each phase
change is logged. A first version drew black squares into the scene instead, and they could not
be told apart from a dark ceiling.

**GPU Timing** (`gpuTiming`). On a device with `TimestampQuery` (the profiling host), every 30th
frame each trace pass is timestamped and read back on the next timed frame. The averages and
maxima are logged every 600 frames as `GPU trace ms`.

### 0.6.0 results (2026-11-28, build 890b4cc, profiling host, one test-cycle session per room)

| Room | Darkened > 10% vs off, with fixes | without fixes | GPU per point trace |
| :-- | :-- | :-- | :-- |
| Link's House | 4.6% | 7.5% | 0.214 ms (avg; max 0.216, 98 samples) |
| Forest Temple entrance | 2.8% | 2.8% | 0.19 ms each, two lights |

- **Link's House.** Light Lift and Ignore Radius remove the dark band on the floor and rug in front
  of the stove. What remains is grounding under the shelves, the barrel and the table.
- **Forest Temple.** The fixes remove the thin lines on the pillar silhouettes. The torches the
  pick chooses sit between the wolf and the camera, so most shadowing lands on the wolf. A faint
  floor shadow forms beside his feet, weakened by the reach falloff (full at 0.5 × reach, gone at
  reach) and by the 50% strength.
- **Cost.** About 0.2 ms per point light at 2560×1440 on the RX 9070 XT, so the two-light maximum
  adds about 0.4 ms.

## Tuning round (0.7.0)

- **Falloff options.** The reach falloff is now two options, `pointFalloffStart` and
  `pointFalloffEnd`, as a percentage of each light's reach (defaults 50 and 100, as before).
- **Configurable B side.** The test cycle's phases 2 and 4 are now a configurable B side. They use
  `cycleBStrength`, `cycleBFalloffStart` and `cycleBFalloffEnd` where set (≥ 0), and run without
  the torch fixes only when `cycleBNoFixes` is on. With none set, B equals A.

### Tuning results

Two test-cycle sessions per room, 2026-11-28. The table shows the share of the frame darkened by
more than 10% against the off phase.

| Setting (strength, falloff start–end) | Link's House | Forest Temple |
| :-- | :-- | :-- |
| 50%, 50–100% (0.6.0) | 4.3% | 2.7% |
| 65%, 60–130% (new default) | 4.2% | 1.3%* |
| 80%, 75–150% | 7.1–7.3% | 3.0–3.2% |

\* Wolf Link sat facing the camera in that phase, so the frames differ in pose.

- **80%, 75–150%.** Adds the ladder's shadow across the rug and deeper shelf shadows, but blots
  Midna's hair and the wolf's flank black. It also reaches the pillars on the right of the Forest
  Temple entrance, where thin streaks appear on their silhouettes.
- **65%, 60–130%.** Keeps most of the gain at a softer level.
- **Ignore Edge Pixels** does not remove the pillar streaks.
- **What remains.** Forest Temple torches mostly shadow the character standing between them and
  the camera. A light-falloff tweak cannot change that.

## Relight (0.8.0)

The game bakes its world lighting, so surfaces look the same whichever way the sun or a nearby
flame sits. Relight adds directional light on top of the baked lighting. It uses the authored
normals, in the same composite draw as the shadows.

- **Sun and moon** (`relightSun`, 30%). This is measured against flat ground:
  `delta = n·l − l.y`. Brightening is `strength × saturate(delta) × sun visibility × key colour`,
  where the key colour is warm (1, 0.93, 0.82) by day and cool
  (0.75, 0.85, 1) under the moon. Surfaces turned away darken by `strength × saturate(−delta) ×
  (1 − 0.5 × sky tint)`, which shifts them toward the sky colour. Strength carries the horizon
  fade and the moon scale. Where the trace found a cast shadow, the sun's brightening is withheld,
  which deepens the shadow. The first version measured from n·l = 0 and brightened every sunlit
  field: in Ordon Village at 5 pm, half the frame went more than 10% brighter (mean +15%), which
  read as an exposure change.
- **Flames** (`relightPoint`, 30%, down from 40% after the wolf in the Forest Temple looked
  washed out). Up to 8 lights are chosen like the traced ones but without a
  trace: nearest to Link or the camera relative to their reach, the same lift, flicker smoothing
  and view preference. Each adds `strength × falloff × saturate(n·l) × flame colour` and subtracts
  `0.35 × saturate(−n·l)`. The falloff is the torch-shadow falloff (60–130% of reach).
- **Blend.** The composite blend is now `scene × 2 × output` (src factor Dst, dst factor Src), so
  the shader writes half the multiplier. 0.5 leaves the scene unchanged, which lets one draw both
  darken and brighten. The multiplier is clamped to 0–2, and the camera-distance fade applies to
  relight too.
- **Debug view 6 (Relight)** shows `relight × 0.5`, where mid grey means unchanged.
- **Test cycle.** `cycleBRelightSun` and `cycleBRelightPoint` set the B side, and
  `cycleMaskView` picks the debug view for phases 3 and 4.
- **Caveat.** Characters already get the game's own dynamic lighting, and the composite cannot
  tell them from world geometry, so they are relit too.

### Relight results (2026-11-28, build f0ec3f4, test cycle A = relight on, B = relight off)

| Scene | Brighter > 10% | Darker > 10% | Mean change |
| :-- | :-- | :-- | :-- |
| Ordon Village, 5 pm, backlit (sun 30%) | 17% | 18% | +1% |
| Forest Temple entrance (torches 30%) | 15% | 2% | +8% |

- **Ordon Village.** With the sun in front of the camera, camera-facing walls, trunks and Link's
  back darken, and the open ground stays as painted.
- **Forest Temple.** Floor and pillar faces near the torches beside the camera warm up.
- **Characters are relit too** (see the caveat above).

## Long shadows (0.9.0)

Bend's trace reaches 60 render pixels, so a fence shadows the ground beside it but never throws a
shadow across a path. With `longShadows` on (default), the sun gets a second trace:

- **Downsample.** `res/downsample.wgsl` point-samples the depth snapshot at the centre of each
  `longScale` × `longScale` block (default 4) into an R32Float target (slot 4). Point sampling is
  used, not min/max, so every low-res texel is a real surface depth.
- **Trace.** The unchanged Bend shader and dispatch builder run on that target, with the viewport
  set to the low-res size, into slot 3. Its 60 samples span 60 × scale screen pixels, about 240
  at the default.
- **Composite.** A depth-aware upsample reads the 4 nearest low-res texels. Each is weighted
  bilinearly and by `1 / (1 + (Δdepth / 2% of depth)²)`. When no texel matches, the result is lit,
  so a silhouette's shadow does not bleed across depth edges. The sun term becomes
  `max(strength × contact occlusion, far_strength × long occlusion) × facing`, where
  `far_strength = strength × longStrength` (default 80%). The sun's relight brightening is
  withheld under either shadow.
- **Debug and cycle.** Raw Trace (debug view 3) includes the long trace. The test cycle's B side
  drops it with `cycleBNoLong`.
- **Limits.** Off-screen objects still cast nothing. Thin casters can drop out of the 1/4-res
  depth, but the contact trace keeps them at contact.

### Long-shadow results (2026-11-28, builds 2f23611 and f4aea92)

- **Cost** (profiling host, 2560×1440): contact sun trace 0.19 ms, long trace 0.017–0.021 ms.
- **Ordon at 5 pm.** The right fence throws a long shadow across the ground, and Link's long
  shadow falls the same way as the game's own shadow of him. The share of the frame darkened by
  more than 10% rises from 6.1% to 8.9%.
- **Ordon at a forced noon.** The left fence casts a longer shadow on the ground below it. The
  share rises from 10.3% to 13.9%.
- **Stripes (fixed in 0.9.1).** The first build striped the mid-distance field, because grazing
  ground at 1/4 resolution shadowed itself. The long trace now has its own receiver bias
  (`longBias`, 30%) and skips edge pixels (`longIgnoreEdges`). After that, the field darkens 0.78%
  with long shadows on against 0.82% off.

## Motion check (2026-11-28, 0.9.1)

Each clip is 20 s at 15 fps (1280×720), recorded while the camera settles and Link walks after
the save loads. A *flicker event* is a pixel that changes by more than 0.1 one way and then back
over three frames. A smooth edge crossing a pixel does not count, shimmer does.

| Scene | Composite, effect on | Composite, effect off |
| :-- | :-- | :-- |
| Ordon Village | 0.01207 events per pixel-frame | 0.01203 |
| Link's House | 0.00682 | 0.00694 |

- **No measurable shimmer added.** The scene's own flicker (grass and foliage aliasing) dominates.
- **Shadow Mask view.** Ordon's mask flickers 0.0097 per pixel-frame, spread thinly over the grass.
  The Forest Temple mask flickers on wolf Link's animated body only.
- **Torch picks are stable.** No pick set changed during any clip.

## Environment probe (SSILVB), evaluated 2026-11-28

`mod.dev_automata_ssilvb.envProbe` is off in the installed setup. Turned on, it raises mean
brightness:

| Scene | 30% | 100% |
| :-- | :-- | :-- |
| Ordon Village | +9% | +17% |
| Link's House | +9% | +18% |
| Forest Temple | | +13% |

It reads as an exposure lift. The game bakes its own ambient light and the bounce runs at 1000%,
so the probe's sky ambient is added on top. It stays off.
