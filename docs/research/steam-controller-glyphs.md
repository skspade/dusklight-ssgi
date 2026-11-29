# Steam Controller button glyphs in Dusklight (research)

Research only, 2026-11-28. Nothing was built or installed. Game source citations are to the
read-only v2.0.3 tree (`~/Projects/ssilvb-phase2/dusklight-v2.0.3`, commit `40457c6`), which
matches the user's build. SDL citations are to SDL `release-3.4.10`, the version aurora pins
(`extern/aurora/cmake/AuroraDependencyVersions.cmake:20`). Anything not checked is marked
**unverified**.

## Summary

- **Dusklight has no per-controller glyph system for anything drawn by the game.** The HUD button
  cluster and the button icons inside text boxes are the original GameCube art, loaded from the
  disc. There is no setting for it (`src/dusk/settings.h` has none), and the port says so itself
  in the controller settings: "The glyphs shown for in game actions will not change"
  (`src/dusk/ui/controller_config.cpp:999`). Only Dusklight's own menus (the RmlUi windows and
  toasts) name buttons per controller family, as **text**, for Xbox, PlayStation and GameCube pads.
- **The Steam Controller reaches the game as an "unknown" pad (type 0).** Steam Input presents its
  virtual pad. SDL reads Steam's `virtualgamepadinfo.txt`, which says `type=steam`, and SDL 3.4.10
  has no Steam gamepad type, so the type becomes `SDL_GAMEPAD_TYPE_UNKNOWN`. Even if Dusklight had
  per-family glyphs, nothing would pick a Steam set.
- **The letters already match.** With the default mapping for an unknown pad, the controller's
  A/B/X/Y press the GameCube A/B/X/Y, so the HUD's letters are correct. What does not match:
  - **Layout.** B is drawn lower-left and X to the right (GameCube positions); on the controller,
    B is on the right and X on the left.
  - **Other buttons.** The GameCube names **Z, L, R, C-stick, Control Stick and START** stand for
    RB, LT, RT, the right stick, the left stick and the Menu button.
- **Recommendation:** a small **texture-replacement mod** using the runtime texture service, with
  original or CC0 art (not Valve's files). It covers the HUD cluster and the in-text prompts. Start
  with a Luau script mod with an on/off toggle (no compiler, no game linking). Add a native
  auto-detect only if wanted later. A small upstream change would fix the text names in
  Dusklight's own menus. Details in "Recommendation" below.

## 1. What Dusklight draws today

### 1a. The HUD cluster (upper right)

- `dMeter2Draw_c` builds the cluster from the J2D screen `zelda_game_image.blo` in the HUD
  archive (`src/d/d_meter2_draw.cpp:119`). The action labels ("Attack", "Dig", …) are text panes
  `cont_at*`, `cont_bt*`, `cont_xt*`, `cont_yt*`, `cont_zt*`/`cont_rt`
  (`src/d/d_meter2_draw.cpp:162-166`), filled from the game's message data. The buttons are
  picture panes (`abtn_n`, `bbtn_n`, `b_btn`, …) with textures from the same archive.
- **The PC build always loads the GameCube layout archives, even from a Wii disc.** The code that
  would pick `/res/LayoutRevo/main2DR.arc` for Wii discs is disabled (`#if TARGET_PC && 0`,
  `src/d/d_s_logo.cpp:128-133`), so `/res/Layout/main2D.arc` is used (`:143`, mounted at `:1668`).
  The user's disc is **RZDP01** (Wii PAL), according to the game log, and the HUD shows the
  GameCube cluster: a big green A, a red B at lower left, X to the right, Y on top and a Z
  bumper. Confirmed by a headless capture (Ordon Village, slot 1, no mods from this repo).
- On Wii-derived builds older than Wii JPN (which includes RZDP01), the port tints the B button
  red to match the GameCube look (`src/d/d_meter2_draw.cpp:212-217`). **Button art is greyscale
  and tinted by the pane's colours.** That matters for replacement art (see 3b).
- Each button is drawn as **two textures**: a tinted shape and a separate white letter. The
  TPDE+ texture pack replaces them separately (its `4 - UI & HUD/Menus/Buttons/` folder has
  separate `A`, `B`, `X`, `Y`, `Z`, `L`, `R` letter textures and the shape textures). Which hash is
  which piece was judged by eye from a contact sheet of the pack's files: **unverified** per hash.

### 1b. Button icons inside text (text boxes, tutorials, item descriptions)

- Message text uses control tags `MSGTAG_ABTN`, `BBTN`, `XBTN`, `YBTN`, `ZBTN`, `LBTN`, `RBTN`,
  `CSTICK`, `DPAD`, `STICK_*` (`include/d/d_msg_class.h:729` onward). The renderer draws each as
  an icon picture: `do_outfont(0, 0)` for A, `do_outfont(1, 0)` for B, …
  (`src/d/d_msg_class.cpp:3157`, `jmessage_tRenderingProcessor::do_outfont` at `:3769`).
- The icons are textures `font_00.bti`, `font_01.bti`, … from the same HUD archive
  (`COutFont_c::getBtiName`, `src/d/d_msg_out_font.cpp:745`; loaded at `:98-100`). TPDE+ replaces
  them too (its `Buttons/Tut buttons/` folder: round A/B/X/Y, L/R/Z keys, sticks, D-pad).
- The Wii-only tags (`MSGTAG_WII_*`, `src/d/d_msg_class.cpp:1627-1646`) do not apply: the PC
  build uses the GameCube message archives.

### 1c. Dusklight's own menus (RmlUi)

- `native_button_name` (`src/dusk/ui/controller_config.cpp:1239`) asks SDL for the face-button
  label (`SDL_GetGamepadButtonLabel`: A/B/X/Y or Cross/Circle/…), then a per-type table
  `kGamepadButtonNames` (`:65-112`) that lists only PS3/PS4/PS5, Xbox 360/One and GameCube. For
  anything else it falls back to SDL's mapping strings (`PADGetNativeButtonName` →
  `SDL_GetGamepadStringForButton`, `extern/aurora/lib/dolphin/pad/pad.cpp:1543`).
- So for this controller: face buttons read "A/B/X/Y" (SDL's default face style for an unknown
  type is ABXY, SDL `SDL_gamepad.c:1875-1891`), bumpers read `leftshoulder`/`rightshoulder`,
  Back/Start read `back`/`start`, and the stick clicks read `leftstick`/`rightstick` (SDL
  `SDL_gamepad.c:1574`).
- The "open menu" toast uses `back_button_name()` (`src/dusk/ui/overlay.cpp:151`) and shows
  "Back" for an unknown type. The button is called View on this controller.
- These are text, not images. No glyph art exists for any family.

### 1d. Did something "support this out of the box"?

Not Dusklight: no setting and no code path for controller-specific in-game glyphs (1a, 1b).
Games built on Steamworks' **Steam Input API** get Steam Controller glyphs from Steam
automatically (`ISteamInput::GetGlyphPNGForActionOrigin` and similar). That is the most likely
source of the "out of the box" memory. Which other port the user meant is **unverified**.

## 2. How this controller is identified

| Evidence | Value |
| :-- | :-- |
| Game log (every session) | `Added controller 'Steam Controller' (instance N, vid 28de, pid 1302, type 0)` (logged at `extern/aurora/lib/input.cpp:354`) |
| Same instance on removal | `Removed controller 'Microsoft X-Box 360 pad 0'`: the Steam Input virtual pad's own device name |
| `~/.local/share/Steam/config/virtualgamepadinfo.txt` | `name=#SettingsController_SteamController`, `VID=0x28de`, `PID=0x1302`, `type=steam`, `handle=…` |
| Steam Input config for the shortcut (`Steam Controller Configs/<id>/config/dusklight/controller_neptune.vdf`) | `controller_type controller_triton`, template "Gamepad With Joystick Trackpad"; A/B/X/Y, bumpers, Start/Select and D-pad bound to the same xinput buttons |

How SDL arrives at type 0:

- SDL reads the file named by the `SteamVirtualGamepadInfo` environment variable and replaces the
  virtual pad's name, VID/PID and type (SDL `SDL_steam_virtual_gamepad.c`, the `name`/`VID`/`PID`/
  `type`/`handle` keys).
- `type=steam` goes through `SDL_GetGamepadTypeFromString`, whose table is `unknown, standard,
  xbox360, xboxone, ps3, ps4, ps5, switchpro, joyconleft, joyconright, joyconpair, gamecube`
  (SDL `SDL_gamepad.c:1480-1494`). There is no Steam entry, so it returns `UNKNOWN`, and
  `SDL_GetRealGamepadTypeForID` returns the virtual-pad info's type unchanged (`:3164-3176`).
- SDL 3.4.10's built-in controller table has no entry for 28de:1302 (no `de2800000213` GUID among
  the mapping strings in the game binary). SDL does have a HIDAPI driver for this controller
  family ("Triton", `SDL_hidapi_steam_triton.c`) for use without Steam Input. Even then the type
  could not be "Steam", because the enum has no such value.

What the game then does with it:

- `__PADSetDefaultMapping` (`extern/aurora/lib/dolphin/pad/pad.cpp:475`) falls to `default:` and
  uses `g_defaultButtonsStandard` (`:21-33`): South→A, East→B, West→X, North→Y, RB→Z, Start→Start,
  D-pad→D-pad. The analogue triggers drive L/R (`g_defaultAxes`, `:232-245`).
- No `.controller` mapping file exists in the user directory, so the defaults are in effect.
  Combined with Steam's identity template, the physical mapping is:

| Game (GameCube) | Steam Controller |
| :-- | :-- |
| A / B / X / Y | A / B / X / Y (same letters; GameCube *positions* differ) |
| Z | RB (right bumper) |
| L / R | LT / RT |
| Control Stick | left stick |
| C-stick | right stick |
| D-pad | D-pad |
| START | Menu (☰) |
| (Dusklight menu) | View (⧉) |

  The Xbox 360/One mappings, by contrast, are positional (East→X, West→B, `pad.cpp:39-67`). Steam
  Input set to emulate an Xbox pad would make the letters *mismatch*. The current "unknown" path
  is the better one for this controller.

**Mapping the controller to a glyph set.** Inside the game, a mod can recognise the controller by
**vendor 0x28de** plus the name "Steam Controller" or PID 0x1302, because the type is useless.
The game binary exports `PADGetIndexForPort`, `PADGetSDLGamepadForIndex`,
`PADGetControllerTypeForIndex`, `SDL_GetGamepadVendor`, `SDL_GetGamepadProduct`,
`SDL_GetGamepadName` and `SDL_GetGamepadSteamHandle` as dynamic symbols (checked with `nm -D` on
the AppImage's `usr/bin/dusklight`). On Linux, a game-linked mod (`--allow-shlib-undefined`,
`cmake/ModSDK.cmake:270`) resolves them at load. Whether the Windows import library exports the
aurora and SDL symbols is **unverified**. No mod *service* exposes the controller type
(`sdk/include/mods/svc/*.h`).

**Steam Input's own glyph API is not reachable.** It needs the Steamworks client library
initialised in-process with an app ID. Dusklight does not link `steam_api`: no `SteamAPI_*` or
`SteamInput*` symbols. The one `libsteam_api.so` string is an optional dlopen note for Steam
storage. As a non-Steam shortcut it has no app ID to initialise with. `SDL_GetGamepadSteamHandle`
returns the Steam Input handle, but without the Steamworks API there is nothing to pass it to.

## 3. Options

Coverage key: **HUD** = upper-right cluster; **Text** = icons inside text boxes and tutorials;
**Menus** = Dusklight's own RmlUi menus and toasts. The game's pause and collection screens
(map, items) use the same HUD-archive button textures where they show buttons: **unverified**
screen by screen.

### (a) A mod using the texture service (recommended)

`TextureService` registers and unregisters replacements **at runtime**, keyed by the same
Dolphin-style hash as `texture_replacements/` (`sdk/include/mods/svc/texture.h:66-81`). Mod
replacements beat the user's `texture_replacements/` (TPDE+) (`docs/modding.md:1462`). The service
is byte-identical in v2.0.0 (this repo's pin) and v2.0.3, and it needs no game headers or hooks.

Two ways to write it:

1. **Luau script mod** (`runtime: dev.twilitrealm.luau@1.0`; the Luau runtime ships inside the
   AppImage). It uses `dusklight.texture` plus `dusklight.config` for an on/off toggle
   (`docs/modding.md:242`). No compiler and no game linking, so it runs on every platform. It
   cannot detect the controller, so it is a manual toggle. That is fine here: this is the only
   controller the user has used with Dusklight.
2. **Native mod** with the same replacements, plus auto-switching. Each frame or on a hotplug, it
   checks port 1's pad through the exported `PADGetSDLGamepadForIndex` / `SDL_GetGamepadVendor`,
   registers the Steam set on 28de, and unregisters it otherwise. This needs game linking for the
   PAD/SDL symbols. Windows linkage is unverified (section 2).

- **Covers:** HUD (letters and shapes), Text (all the `font_*` icons), and the same textures on
  other game screens.
- **Does not cover:** Menus (RmlUi text), or HUD *positions*. The cluster stays in the GameCube
  arrangement (B at lower left, X at right). Moving panes needs either hooks on `dMeter2Draw_c`
  (game-linked, fragile) or an edited `main2D.arc` through the overlay service. Shipping that
  would redistribute Nintendo data; patching it at runtime is possible but a much larger job.
  Not recommended.
- **Effort:** small for the Luau mod (about 20 textures plus a script). The art is the work.
  Medium for the native auto-detect.
- **Risk:**
  - The hashes must be right. Release builds cannot dump textures (`config.allowTextureDumps =
    false`, `src/m_Do/m_Do_main.cpp:710`), so take the keys from TPDE+'s file names and confirm
    each one with a headless capture.
  - Replacement art is still **tinted by the pane colours** (green A, red B; 1a). Design white or
    neutral art that reads correctly under the tint, or accept the game's colours. Overriding the
    tint needs a game-linked hook.
  - The letter and shape textures are separate. A one-piece "RB" glyph means putting the bumper
    shape on the Z-shape texture and "RB" on the Z-letter texture (or leaving the letter texture
    transparent).
  - Some textures may be shared with non-button uses: check each in a capture.

### (b) Texture replacement only (no mod)

Drop Dolphin-named files into `texture_replacements/`, in effect editing TPDE+'s `Buttons/`
folder.

- **Covers:** the same as (a), HUD and Text.
- **Limits:** static. There is no toggle, and the files stay active for every controller. The
  folder is the user's pack, which an update to TPDE+ would overwrite. Files in
  `texture_replacements/` lose to any mod's replacements.
- **Effort:** smallest. **Risk:** as (a). A mod is barely more work and adds a toggle, ownership
  and clean removal, so (a) is preferred.

### (c) Upstream change in Dusklight

- **Menus (small, worth sending):** extend `kGamepadButtonNames`
  (`src/dusk/ui/controller_config.cpp:65-112`) and `back_button_name`
  (`src/dusk/ui/overlay.cpp:151`) with a Steam family: LB/RB, LT/RT, View/Menu, L3/R3. SDL cannot
  report a Steam type, so the code needs a "Valve VID 0x28de" check (or
  `SDL_GetGamepadSteamHandle != 0` for any Steam Input pad, but then it describes the virtual pad,
  not the physical controller). This would also stop the raw `rightshoulder`/`back` strings.
- **HUD and Text (large):** a "button prompt style" setting that swaps the HUD and `font_*`
  textures per controller family. The texture service already makes swapping cheap. The cost is
  shipping art for every family, and moving HUD panes for non-GameCube layouts. That is a design
  decision for upstream; nothing in the tree suggests it is planned (**unverified**).
- **Effort/risk:** small and low for the Menus part. Large for HUD and Text, and the timing is up
  to the maintainers.

### (d) Steam Input configuration on the user's side

- Steam Input can change **what each physical button does**, not what the game draws. No setting
  changes the HUD or text art.
- Switching the virtual pad to emulate an Xbox or PlayStation pad would *hurt*. Dusklight's Xbox
  mapping is positional (East→X), so the letters would stop matching. A PlayStation type would
  make Dusklight's menus say Cross/Circle.
- One useful thing it can do: if the GameCube *positions* matter more than the letters, remap the
  face buttons so the physical positions match the HUD (right button → GameCube X, left → GameCube
  B). That trades away the printed letters, so it is a taste call, not a fix.
- **Covers:** nothing visual. **Effort:** none. **Risk:** none.

## 4. Art and licensing

- **Valve's glyphs** are on this machine under
  `~/.local/share/Steam/controller_base/images/api/{dark,light,knockout}/` as SVG plus
  `_sm`/`_md`/`_lg` PNGs (256 px for `_lg`). The `sc_*` set is the Steam Controller: bumpers
  `sc_lb`/`sc_rb`, triggers `sc_lt`/`sc_rt`, `sc_l4`/`sc_l5`/`sc_r4`/`sc_r5` (dated 2026-05-12, so
  the new controller), trackpads, D-pad and Steam button. Face buttons come from `shared_*`
  (`shared_button_a` dark, `shared_color_button_a` coloured); sticks from
  `shared_lstick`/`shared_rstick`; Menu and View from `sd_button_menu`/`sd_button_view`. **Nothing
  was copied.**
  - **Licensing:** no licence file ships with them. They are offered to Steamworks developers for
    their own games through the Steam Input API. No grant to redistribute them in a third-party
    mod was found. **Do not commit or release them.**
  - A native mod could read and decode them from the user's own Steam install at runtime and pass
    them to `register_data`, without redistributing anything. That works only where Steam is
    installed, needs an image decoder in the mod, and is still a grey area. Not recommended as
    the default.
- **CC0 alternatives (safe to ship):**
  - **Kenney "Input Prompts"** 1.5, CC0. Lists "Steam Controller" (added in 1.5) and "Steam Deck",
    with PNG and SVG. Whether its Steam Controller set is the 2026 controller is **unverified**:
    check the files.
  - **Xelu's free controller and key prompts**, CC0. Has Steam Deck and the original Steam
    Controller.
  - Either way, the HUD pieces need art cut to the game's texture shapes (shape and letter
    separately, tint-friendly). Drawing our own simple glyphs (dark rounded shapes with white
    "RB", "LT" and so on) is about as fast and has no licensing question.

## Recommendation

1. **Build a Luau texture mod, "Steam Controller Glyphs"**, with one toggle, default on:
   - Replace the **Z** HUD shape and letter with an RB bumper, and the **L/R** and **C-stick /
     Control Stick / START / D-pad** text icons with LT/RT, right and left stick, Menu and D-pad
     glyphs.
   - Optionally restyle A/B/X/Y in the controller's style, keeping them legible under the game's
     tint.
   - Use our own art, or Kenney CC0 art adapted to the texture sizes. Take the texture keys from
     TPDE+'s `Buttons/` file names and confirm every one with `tools/steamos/capture.sh` before
     installing.
   - This covers the HUD cluster and every text prompt. It does not move the HUD buttons and does
     not touch Dusklight's own menus.
2. **If automatic switching is wanted later,** port the same replacements to a native mod that
   checks for vendor 0x28de on port 1. Linux linkage is confirmed; Windows is not.
3. **Optionally send upstream** the small Menus fix (section 3c): proper LB/RB/View/Menu names
   instead of `rightshoulder`/`back` for Valve pads.
4. **Leave Steam Input as it is.** Its current "unknown pad" path is the one where the letters
   match.

Open questions before building:
- Which TPDE+ hash is which HUD piece. Check them in captures.
- Whether each texture is reused elsewhere.
- How this repo's CI would package a Luau-only `.dusk`: `add_mod` is built around compiled mods;
  a Luau mod may simply be zipped. **Unverified.**
