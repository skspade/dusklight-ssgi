# Faceted faces in cutscenes (Realtime Sun Shadows)

Investigation and fix, 2026-11-29, on the SteamOS PC (v2.0.3, Vulkan, 2560×1440), with the
**Dusklight SSGI** entry's mods: SSILVB (bounce 1000%), VBAO, Deferred Fog, Contact Shadows 0.10.0
(`sunEffects` off), Realtime Sun Shadows 1.15.0 and Celestial Orbit. All captures were headless
(`tools/steamos/capture.sh`) with setting overrides only; the user's `config.json` and `mods-ssgi`
were not touched.

## Summary

- **Symptom.** In cutscenes, faces and necks look like a set of separately shaded triangles. The
  user saw it worst in the Kakariko reunion with the village kids.
- **Cause: Realtime Sun Shadows.** With it off, the faces are smooth. With SSILVB, VBAO or Contact
  Shadows off, they are not. The normals are not the problem (debug view 13 is smooth). Frame
  interpolation is not the problem (the same with it off).
- **Mechanism.** The game's characters are low-poly, and the game lights them per vertex. This mod
  shades per pixel, so a close-up exposes the triangles twice over:
  1. **The shadow map sees the polygons.** On the sun side of the terminator, each triangle
     shadows itself or not depending on its own tilt.
  2. **The terminator follows the triangles.** The smooth normal is interpolated linearly, so
     `n·L` is linear across each triangle, and the default ±0.1 band draws a straight edge through
     it.
- **Fix: Smooth Curved Surfaces** (Realtime Sun Shadows 1.16.0, on by default). Only on tightly
  curved surfaces, measured per pixel: the map ignores occluders within 30 world units toward the
  sun, the terminator band widens to ±0.5, and the receiver-plane bias is faded out. World shadows
  are unchanged.
- **Second artifact, fixed by the same change.** Stippled triangles on Talo's eye and eyebrow
  decals came from the receiver-plane bias, built from a depth-derived normal that is noise where
  the decals z-fight with the face.

Before and after, Realtime Sun Shadows 1.15.0 against 1.16.0 (the final build), same frozen shots:

![Renado, Talo and Link, 1.15.0 and 1.16.0](face-faceting/8-before-after.jpg)

Two small marks remain on Talo: a few dark specks at the left temple and between the eyebrows,
where the curvature mask has holes (decal edges).

## How the scenes were reproduced

Faces are tiny in gameplay and seen from behind, and a headless run cannot press A, so cutscenes
stop at their first text box. A test-only mod, `mods/capture_pilot` (not built by CI), presses A on
a timer and can stop after N presses, which freezes a cutscene on one shot. Stills with different
settings then show the same frame. Scenes and settings are in `docs/steamos-dev-loop.md`
("Cutscenes and close-ups").

| Shot | Slot | Stage | `pressCount` |
| :-- | :-- | :-- | :-- |
| Link, full-screen close-up, Faron spring at dusk (opening) | 1 | `F_SP108,1,21,13` | 12 |
| Talo, Kakariko reunion | 2 | `F_SP109,0,30,-1` | 6 |
| Renado, Kakariko reunion | 2 | `F_SP109,0,30,-1` | 16 |

## Evidence

### 1. Isolation

Renado, one effect changed at a time (crop of the 2560×1440 frame):

![Renado: all on, RSS off, Shadow Terms, Receiver Normal](face-faceting/1-renado-isolation.jpg)

- All on: triangles of light and dark across the cheeks and nose.
- Realtime Sun Shadows off: smooth.
- Debug view 15 (Shadow Terms): most of the face is green (the `n·L` term, the sun is behind him),
  with red (map) and black (lit) patches whose edges are triangle edges.
- Debug view 13 (Receiver Normal): smooth. The authored normals reach the mod correctly.

The Faron close-up of Link agrees. Every effect off except Realtime Sun Shadows still shows the
triangles; Realtime Sun Shadows off leaves only the game's own faint shading:

![Faron: all on, RSS off, SSILVB off, VBAO off, all off, Contact Shadows off](face-faceting/0-faron-isolation.jpg)

### 2. What did not fix it

Every existing setting was tried on the Renado shot. None removed the triangles:

| Change | Result |
| :-- | :-- |
| `attachedShadows` off | triangles remain (the map's) |
| `terminatorSoftness` 100 | triangles remain |
| `normalOffset` 300% | triangles remain |
| `receiverPlaneBias` off | triangles remain |
| `linkCascade` on | no change (it covers Link only) |
| `bias` 10 / 30 / 60 | fewer map triangles, straight-edged lit triangles remain |
| `game.enableFrameInterpolation` 0 | the same triangles |
| `shadowMapEnabled` off | smooth, but no sun shadows at all |

![Frame interpolation off, and the map alone](face-faceting/2-interpolation-off.jpg)

![Bias sweep](face-faceting/3-bias-sweep.jpg)

The map-only view (attached shadows off, debug view 3) shows the face almost entirely in the
head's own shadow, broken by triangles that read partly lit, some with an acne stipple.

### 3. The two halves together

A ±0.5 band and a 60-unit bias **together** gave a smooth face, and view 15 shows why: the face is
then shaded by the `n·L` term alone, as a gradient.

![Softness 100 plus bias 60](face-faceting/4-band-and-bias.jpg)

That pair cannot be the fix as it stands: a 60-unit bias detaches every world shadow, and a ±0.5
band softens every terminator. So the fix applies both only where they are needed.

### 4. A first fix that failed

The first attempt faded the map on triangles whose **face** normal turns away from the sun while
the smooth normal still faces it (the textbook "shadow terminator" case). On Renado it made the
face **worse**: more lit triangles appeared and the shadowed ones stayed. The shadowed triangles
are not the back-facing ones. The debug view 16 (**Facing**) added for this showed that on the
sun-grazed cheek, triangles whose two normals both face the sun alternate between lit and
shadowed in the map. The attempt was replaced.

## The fix: Smooth Curved Surfaces

In `mods/realtime_sun_shadows/res/shadow.wgsl`:

- **`curvature_mask`.** The change of the smooth normal over about 4 world units, divided by the
  distance: 0 at radii above 250 units, 1 below 50. It is not built on the angle between the
  smooth and face normals: that angle restarts at every triangle edge, so a mask on it would
  redraw the edges. A hard crease (a plank edge) is excluded, because there the smooth normal
  equals the face normal: the mask also needs the two to differ by 2–4.5° somewhere in the sample.
- **On the masked surface:**
  - The map receiver moves toward the sun by `curved × curvedPush` (30 world units).
  - The terminator band becomes `mix(band, 0.5, curved)`.
  - The receiver-plane bias is scaled by `1 − curved`.

Options: `curvedSurfaces` (on) and `curvedPush` (30, 0–200). Debug view 17 (**Curvature**) shows
the mask.

![Renado: fix off, fix on (reach 60), mask, fix on (reach 30)](face-faceting/5-renado-fix.jpg)

![Talo and Link, fix off and on](face-faceting/6-talo-link-fix.jpg)

### The stipple on Talo's decals

Talo's eye, eyebrow and forehead decals showed a fine stipple over whole triangles, with the fix on
or off. It goes away with Realtime Sun Shadows off, with the shadow map off, and with
**receiver-plane bias off**. It stays with the mod's screen-space term, VBAO or SSILVB off. The
normal buffer is smooth there (view 13). The receiver-plane gradient is built from the
depth-derived face normal, which is noise where the decal layers z-fight with the face. On a curved
surface the push already ignores the surface itself, so the bias is faded out there.

![Stipple: fix on, mask, RSS off, all off, fog off, fix off](face-faceting/7-decal-stipple.jpg)

### Regression check: Ordon Village at 5 pm

| Measure | Value |
| :-- | :-- |
| Pixels changed by > 10/255 | 0.9% (0.6% brighter, 0.3% darker) |
| Mean absolute change | 0.6/255 |
| Mask coverage | 21% of the frame |

- **Ground and world cast shadows are unchanged.** The changes are on Link (his back no longer
  shadows itself in the map) and on lanterns that swing between the two captures.
- **The mask covers the log fences, log walls and tree trunks.** These are round low-poly logs,
  the same kind of surface as a face, so this is intended. Excluding hard creases changed the
  coverage only from 21.0% to 20.8%.

## Trade-offs

- **Self-shadow from the map is gone on curved surfaces** within 30 units toward the sun: a hat
  brim on the face, an arm on the torso, Link's back when he is back-lit. The `n·L` term still
  darkens what faces away from the sun. Casters farther away still shadow characters. Lower
  `curvedPush` keeps more self-shadow; too low brings the triangles back (bias 30 alone was not
  enough, but with the wide band 30 and 60 looked the same).
- **Softer terminator on characters.** It reads like the game's own per-vertex lighting.
- **Cost.** `curvature_mask` adds two normal fetches and two face-normal reconstructions per pixel.
  Not measured; it is small next to the PCF loop.

## Not yet checked

- In-game on the user's machine. The headless captures above are the only test so far.
- Indoor cutscenes: the map is off indoors by default, so Realtime Sun Shadows does not shade there.
- The test build was linux-only (`tools/steamos/local_build.sh`). A release build comes from CI.
