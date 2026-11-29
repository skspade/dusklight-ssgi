# Diamond Button Layout

Game-linked mod (`mods/button_layout`). It redraws the button cluster in the upper right with A,
B, X and Y where they sit on a Steam Controller, Steam Deck or Xbox-style pad: Y north, X west,
B east, A south. The GameCube arrangement has a big A in the middle, B lower left, X right and
Y on top. Only the picture moves. Controls are untouched, and with Dusklight's default mapping for
these pads the letters already match (`docs/research/steam-controller-glyphs.md`).

## Options

| Option | Config name | Default | Effect |
| :-- | :-- | :-- | :-- |
| Diamond Layout | `diamondLayout` | on | Off draws the original arrangement, and the mod touches nothing. |
| Button Spacing | `buttonSpacing` | 40 (25–60) | Distance of each button from the centre of the cluster, in HUD units. |

Config keys are `mod.dev_automata_button__layout.<name>`.

## How it works

The cluster is the pane `cont_n` in `zelda_game_image.blo` (in `/res/Layout/main2D.arc`, which
the PC build loads even from a Wii disc). Each button is a set of sibling panes under it:

| Button | Button pane | Item icon | Action label |
| :-- | :-- | :-- | :-- |
| A | `abtn_n` (4, 10) | none | `a_text_n` |
| B | `bbtn_n` (-20, 38) | `item_b_n` | `b_text_n` |
| X | `xbtn_n` (41, 7) | `item_x_n` | `x_text_n` |
| Y | `ybtn_n` (-9, -26) | `item_y_n` | `y_text_n` |

The game places these every frame through `CPaneMgr::paneTrans`, some only when a tuning value
changes. A permanent move would be overwritten or would accumulate, so the mod moves them for one
draw only:

- A pre-hook on `dMeter2Draw_c::draw` records the HUD screen (`getMainScreenPtr()`).
- A pre-hook on `J2DScreen::draw`, for that screen only, saves each pane's translation and moves
  it. The button and its item shift by `target − authored position`, starting from the live
  position, so talk-mode and tuning offsets still apply.
- A post-hook on `J2DScreen::draw` restores the saved translations.

The global matrices computed during that draw keep the moved positions. Whatever the game draws
afterwards from them (item counts, the button sparkle) therefore follows the buttons.

**Labels.** Each label pane holds five stacked text boxes (fill, outline, shadow) anchored at
their top-right corner and right-aligned, so text runs leftwards from the anchor:

- The north (Y) and south (A) labels keep their original relation to their button.
- The west (X) label goes left of X, in the relation Y's label has in the original layout.
- The east (B) label has its text boxes switched to left-aligned (`J2DTextBox::mFlags` bits 2–3)
  for that draw only, and is placed to the right of B. Otherwise "Attack" ran back across the
  ring.

The diamond is centred on the ornamental ring (`uzu_n`, centre ≈ (3, 11)). The authored positions
above were read from the disc's BLO and agree with the live values the mod logs once at startup
(`button_layout: … button at …`).

## Verified

Headless captures on 2026-11-28, v2.0.3, Wii PAL disc:
- Ordon Village, slot 1: diamond layout.
- Kakariko, slot 2, wolf: Dig/Y, Sense/X, Attack/B labels on the outer side.
- Toggle off: identical to vanilla.

Not yet seen: the A label in the south slot, talk mode (where the game moves A and B itself),
the item wheel's ring HUD, and long labels near the right screen edge with a large HUD scale.
