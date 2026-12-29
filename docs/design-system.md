# Lumen design system — v0.1 (draft for review)

Lumen's own visual identity (PLAN.md §5.11). Plasma's layout and features, none of Breeze's look, and
deliberately unlike Windows, macOS and GNOME. The rendered style sheet is [images/lumen-stylesheet-v0.1.png](images/lumen-stylesheet-v0.1.png) (regenerate: `build/design/stylesheet.png`
via `make stylesheet`), drawn by LVGL from the same tokens the theme code uses (`shared/include/lumen/design.h`).

## 1. Idea: ink and paper, lit by amber

*Lumen* means light. The palette is a single warm light source on calm neutrals:

- **Paper** — warm off-white surfaces in the light theme (not stark white, not grey).
- **Ink** — deep indigo-navy surfaces in the dark theme, and the text colour in the light theme.
- **Amber** — the only accent: the glow from the boot screen. It marks the focused, the selected and the
  primary, and nothing else.

Everyone else's default accent is blue (Breeze, Windows, macOS, GNOME); Lumen's is amber.

## 2. Signature details

1. **The wick.** The active window carries a short amber bar (36 × 3 px, rounded) centred at the top of its title
   bar. Inactive windows don't. It's how you find focus at a glance.
2. **Glow focus.** Keyboard focus is a 2 px amber ring plus a soft 8 px amber glow, on every focusable control.
3. **Integrated title bars.** The title bar is the window's own surface colour (no separate band). The title is
   Inter Medium; window controls are monochrome glyphs in rounded-square hit targets on the right. Close turns
   ember red on hover.
4. **The lantern.** The launcher button in the panel is a glowing amber disc — the boot logo.
5. **Soft light, cool shadow.** Shadows are low-opacity and tinted with ink, never grey or black, so elevation
   reads as depth rather than dirt.

## 3. Colour

### Ramps
| Ink | 50 `#F4F4F8` · 100 `#E7E8F0` · 200 `#CFD2E1` · 300 `#A9AEC8` · 400 `#7C82A3` · 500 `#5A6084` · 600 `#424868` · 700 `#2C3256` · 800 `#1F2440` · 900 `#171B34` · 950 `#10132A` |
|---|---|
| Paper | 0 `#FFFFFF` · 50 `#FBFAF7` · 100 `#F7F5F0` · 200 `#EFECE5` · 300 `#E2DDD2` · 400 `#C9C2B4` |
| Amber | 100 `#FFF1D6` · 200 `#FFDFA3` · 300 `#FFD27A` (glow) · 400 `#FFB84D` · 500 `#F2A12A` · 600 `#D98A0B` · 700 `#B86E00` · 800 `#9A5A00` |
| Signals | Ember (danger) `#D63E43` / dark `#FF6B6F` · Copper (warning) `#E0702A` · Jade (success) `#2E9466` / `#4CC48D` · Sky (info) `#3B78E7` / `#7AA7FF` |

### Roles (light / dark)
| Role | Light | Dark | Use |
|---|---|---|---|
| `bg` | `#F7F5F0` | `#10132A` | window background, title bar |
| `surface` | `#FFFFFF` | `#171B34` | cards, lists, fields |
| `raised` | `#FFFFFF` | `#1F2440` | menus, popovers, the panel |
| `sunken` | `#EFECE5` | `#0C0F22` | sidebars, wells, track backgrounds |
| `border` | `#E2DDD2` | `#2C3256` | dividers, card outlines (decorative) |
| `control_border` | `#86827A` | `#6A729C` | input outlines (≥ 3:1) |
| `text` | `#171A2B` | `#ECEDF4` | primary text |
| `text2` | `#575C74` | `#A3A9C6` | secondary text |
| `text3` | `#7E8399` | `#7C82A3` | hints, disabled labels (≥ 3:1) |
| `accent` | `#F2A12A` | `#FFB84D` | primary buttons, switches on, selection marks |
| `accent_text` | `#9A5A00` | `#FFC56B` | links and accent-coloured text |
| `on_accent` | `#1C1405` | `#1C1405` | text on accent fills (dark ink on amber in both themes) |
| `accent_tint` | `#FFF1D6` | `#3A3021` | selected row background |
| `focus` | `#B86E00` | `#FFB84D` | focus ring |

**Contrast (WCAG 2.2, measured):** text 15.8–17.2:1; secondary text ≥ 6.0:1; hints ≥ 3.7:1; accent text ≥ 5.0:1;
text on accent 8.6–10.6:1; focus ring ≥ 3.6:1 against every surface; input outlines ≥ 3.5:1. Nothing relies on
colour alone (selection also has the wick/indicator bar; errors have an icon).

### Themes
**Lumen Light** (paper), **Lumen Dark** (ink), **Lumen Twilight** (ink shell — panel, menus, title bars — with
light app content). The accent can be changed by the user; the default is Amber 500.

## 4. Type

Inter (UI) and JetBrains Mono (code), both SIL OFL. Sizes are for 100 % scale.

| Token | Face | Size / line | Use |
|---|---|---|---|
| `display` | Inter Display SemiBold | 40 / 48 | welcome screens, the lock-screen clock |
| `headline` | Inter Display SemiBold | 28 / 36 | page titles |
| `title` | Inter SemiBold | 20 / 28 | section titles, dialog titles |
| `body` | Inter Regular | 15 / 22 | default text |
| `body_strong` | Inter Medium | 15 / 22 | labels, buttons, window titles |
| `small` | Inter Regular | 13 / 18 | secondary text, list subtitles |
| `caption` | Inter Medium | 11 / 14 | tags, overlines (+4 % tracking) |
| `mono` | JetBrains Mono Regular | 14 / 20 | terminal, editor, code |

## 5. Space, shape, elevation, motion

- **Spacing:** 4 px base — 4, 8, 12, 16, 24, 32, 48, 64. Controls are 36 px tall (compact density 30 px).
- **Radius:** windows 12, cards and menus 10, controls 8, small items (tags, list highlights) 6; switches,
  chips, progress and sliders are pills. Tiled and maximized windows have square corners.
- **Elevation:** 0 flat · 1 cards (blur 8, y 2, 10 %) · 2 menus/popovers (blur 24, y 8, 18 %) · 3 active window
  (blur 40, y 12, 28 %) · 4 dialogs/overlays (blur 56, y 16, 36 %). Inactive windows drop to level 2. Shadow colour
  is Ink 950.
- **Motion:** fast 120 ms (hover, press), normal 200 ms (open/close, toggle), slow 320 ms (window maps,
  workspace slides). Curve: ease-out `cubic-bezier(0.2, 0.8, 0.2, 1)`; windows open with a 96 %→100 % scale and
  fade. "Reduce motion" turns every duration to 0 except fades (60 ms).

## 6. Iconography (guide for S9)

24 px grid, 1.75 px stroke, round caps and joins, 2 px inner corner radius, one colour (`text` or `text2`);
active states fill with `accent`. App icons are rounded squares (22 % radius) with a soft vertical gradient and
a single white glyph. Icons are generated as SVG from a spec (`tools/icongen/`, S9).

## 7. Open questions for review

1. Amber as the one accent — or keep amber for the brand (lantern, wick, boot) and default the accent to
   something else?
2. Warm paper light theme vs a neutral grey light theme.
3. The wick on the active title bar — keep, make it subtler, or drop.
