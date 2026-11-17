---
name: Delta Downloader 2.0
description: A download manager whose web UI is one stage above one ledger, in two owner-approved worlds, Midnight (ink-navy, calm, kinetic) and Caramella (blush candy, plum ink, pop concert).
colors:
  midnight-canvas: "#071426"
  midnight-panel: "#0b1d35"
  midnight-panel-raised: "#102640"
  midnight-sheet: "#0c1f38"
  midnight-menu: "#10253f"
  midnight-toast: "#14304f"
  midnight-selected: "#15304f"
  midnight-tile: "#11284a"
  midnight-text: "#e4eefc"
  midnight-text-2: "#a0b4ce"
  midnight-text-3: "#8ea2be"
  midnight-accent: "#bcd8ff"
  midnight-accent-hover: "#d3e5ff"
  midnight-accent-ink: "#06203f"
  midnight-packet: "#ecd3a4"
  midnight-ok: "#8fdcb8"
  midnight-warn: "#e6c48c"
  midnight-wait: "#f0b47a"
  midnight-err: "#ffa3a3"
  midnight-danger: "#ff9d9d"
  midnight-fill-paused: "#cdb084"
  midnight-focus: "#ffffff"
  midnight-line: "rgba(188, 216, 255, .11)"
  midnight-field-line: "rgba(188, 216, 255, .42)"
  midnight-line-strong: "rgba(188, 216, 255, .58)"
  midnight-track: "rgba(188, 216, 255, .13)"
  caramella-ink: "#351149"
  caramella-canvas: "#ffe2f7"
  caramella-panel: "#fff8fe"
  caramella-panel-2: "#ffeefb"
  caramella-selected: "#ffe6f7"
  caramella-selected-row: "#ffe9f8"
  caramella-plum: "#45195e"
  caramella-plum-deep: "#3a1450"
  caramella-plum-select: "#5a2478"
  caramella-plum-line: "#8a4bb0"
  caramella-text: "#351149"
  caramella-text-2: "#6c3f80"
  caramella-text-3: "#85589a"
  caramella-accent: "#e0189a"
  caramella-magenta: "#ff4fc2"
  caramella-magenta-light: "#ff8fdc"
  caramella-violet: "#9c52f6"
  caramella-mint: "#98f0d3"
  caramella-track: "#e6c5ff"
  caramella-info: "#7a33e6"
  caramella-ok: "#0a7556"
  caramella-warn: "#9a5300"
  caramella-wait: "#b0470f"
  caramella-err: "#c8173f"
  caramella-fill-paused: "#a77fcf"
  caramella-fill-error: "#f2506c"
  caramella-fill-waiting: "#f7a95c"
  caramella-focus: "#c8128a"
  caramella-focus-on-plum: "#ff8fdc"
typography:
  numeral-midnight:
    fontFamily: "Segoe UI Variable Display, Segoe UI, system-ui, sans-serif"
    fontSize: "46px"
    fontWeight: 300
    lineHeight: 1
    letterSpacing: "-0.03em"
  numeral-caramella:
    fontFamily: "Delta Round, Segoe UI Variable Display, Segoe UI, sans-serif"
    fontSize: "30px"
    fontWeight: 700
    lineHeight: 1
    letterSpacing: "0"
  stage-title:
    fontFamily: "Segoe UI Variable Display, Segoe UI, system-ui, sans-serif"
    fontSize: "21px"
    fontWeight: 600
    lineHeight: 1.2
    letterSpacing: "-0.01em"
  sheet-title:
    fontFamily: "Segoe UI Variable Display, Segoe UI, system-ui, sans-serif"
    fontSize: "18px"
    fontWeight: 600
    lineHeight: 1.3
  body:
    fontFamily: "Segoe UI Variable Text, Segoe UI, system-ui, sans-serif"
    fontSize: "13.5px"
    fontWeight: 400
    lineHeight: 1.45
    fontFeature: "tnum"
  meta:
    fontFamily: "Segoe UI Variable Text, Segoe UI, system-ui, sans-serif"
    fontSize: "12px"
    fontWeight: 400
    lineHeight: 1.45
  caps-label:
    fontFamily: "Segoe UI Variable Text, Segoe UI, system-ui, sans-serif"
    fontSize: "11px"
    fontWeight: 600
    lineHeight: 1.45
    letterSpacing: "0.06em"
  mono:
    fontFamily: "Cascadia Mono, Consolas, monospace"
    fontSize: "11.5px"
    fontWeight: 400
    lineHeight: 1.45
rounded:
  control: "8px"
  panel: "12px"
  sheet: "14px"
  pill: "99px"
  caramella-control: "12px"
  caramella-row: "14px"
  caramella-panel: "18px"
  caramella-floor: "20px"
  caramella-sheet: "20px"
  tile: "5px"
  caramella-tile: "7px"
spacing:
  gutter: "20px"
  stage-top: "16px"
  workspace-top: "14px"
  panel-gap: "10px"
  row-inline: "14px"
  column-gap: "14px"
  sheet-inline: "22px"
  control-gap: "6px"
  midnight-control-height: "34px"
  caramella-control-height: "36px"
  midnight-row-height: "58px"
  caramella-row-height: "56px"
  midnight-stage-height: "232px"
  caramella-stage-height: "286px"
  inspector-height: "176px"
components:
  button-primary-midnight:
    backgroundColor: "{colors.midnight-accent}"
    textColor: "{colors.midnight-accent-ink}"
    rounded: "{rounded.control}"
    height: "{spacing.midnight-control-height}"
    padding: "0 16px"
  button-primary-midnight-hover:
    backgroundColor: "{colors.midnight-accent-hover}"
  button-primary-caramella:
    backgroundColor: "{colors.caramella-magenta}"
    textColor: "{colors.caramella-ink}"
    rounded: "{rounded.pill}"
    height: "{spacing.caramella-control-height}"
    padding: "0 16px"
  button-subtle-midnight:
    backgroundColor: "rgba(188, 216, 255, .05)"
    textColor: "{colors.midnight-text}"
    rounded: "{rounded.control}"
    height: "{spacing.midnight-control-height}"
    padding: "0 14px"
  button-subtle-caramella:
    backgroundColor: "#ffffff"
    textColor: "{colors.caramella-ink}"
    rounded: "{rounded.pill}"
    height: "{spacing.caramella-control-height}"
    padding: "0 14px"
  ledger-row-midnight:
    backgroundColor: "{colors.midnight-canvas}"
    textColor: "{colors.midnight-text}"
    height: "{spacing.midnight-row-height}"
    padding: "0 14px"
  ledger-row-midnight-selected:
    backgroundColor: "{colors.midnight-selected}"
  ledger-row-caramella:
    backgroundColor: "{colors.caramella-panel}"
    textColor: "{colors.caramella-ink}"
    rounded: "{rounded.caramella-row}"
    height: "{spacing.caramella-row-height}"
    padding: "0 14px"
  ledger-row-caramella-selected:
    backgroundColor: "{colors.caramella-selected-row}"
  stage-midnight:
    backgroundColor: "{colors.midnight-panel-raised}"
    textColor: "{colors.midnight-text}"
    rounded: "{rounded.panel}"
    height: "{spacing.midnight-stage-height}"
  stage-console-caramella:
    backgroundColor: "#ffffff"
    textColor: "{colors.caramella-ink}"
    rounded: "20px"
    padding: "13px 18px 14px"
  workspace-floor-caramella:
    backgroundColor: "{colors.caramella-plum}"
    textColor: "#ecd2f4"
    rounded: "{rounded.caramella-floor}"
    padding: "8px 6px 0 12px"
  inspector-midnight:
    backgroundColor: "{colors.midnight-panel}"
    textColor: "{colors.midnight-text}"
    rounded: "{rounded.panel}"
    height: "{spacing.inspector-height}"
  sheet-midnight:
    backgroundColor: "{colors.midnight-sheet}"
    textColor: "{colors.midnight-text}"
    rounded: "{rounded.sheet}"
  sheet-caramella:
    backgroundColor: "{colors.caramella-panel}"
    textColor: "{colors.caramella-ink}"
    rounded: "{rounded.caramella-sheet}"
---

# Design System: Delta Downloader 2.0

Derived from the shipped `ui\` source (`index.html`, `css\base.css`, `css\midnight.css`, `css\caramella.css`, `js\app.js`, `js\scene-*.js`) after the owner approved both themes on 2026-11-17. The frontmatter is normative for values; this prose says where and why they are used. The 1.x native Win32 record is kept as history in `docs\DESIGN_1.x.md`.

## Overview

**Creative North Star: "The Stage and the Ledger"**

One live **stage** above one dense **ledger**. The ledger lists every transfer; the stage shows the selected one at work (its name, percentage, speed, time left, size, connections or peers, a progress bar, and the actions for it). With nothing selected the stage follows the first downloading job, then the first active job, then the last job. **Real state only:** every number, bar, packet, dancer and meter comes from the engine snapshot (polled every 500 ms); the page is a view and invents no history, no progress and no motion that data does not cause. Status is always a word plus an icon, never colour alone.

The structure is shared (`base.css` owns layout, rhythm and behaviour) and each theme supplies every colour and the stage art. Neither theme is a recolour of the other.

- **Midnight** is the calm world: ink-navy canvas, a raised navy stage with a hairline divider, an isometric transfer sculpture drawn on a canvas, ice-blue actions, light numerals, champagne used only for data packets. Depth is tonal layering and hairlines.
- **Caramella** is the pop world: blush candy chrome, plum ink outlines and hard ink offset shadows, pressable capsule buttons, a raster concert (art plus sprite dancers) with the selected transfer floating on it as a candy console, and a plum floor holding the tabs and white paper rows. Depth is outline plus offset shadow.

**Key Characteristics:**
- Fixed first-viewport order: masthead, stage, filter tabs, ledger, status bar (a details panel slots in above the status bar).
- Status words always carry an icon; tabular numerals everywhere (`font-variant-numeric: tabular-nums` on body).
- The theme is painted before the first frame by an inline script reading `localStorage["delta-theme"]`; the host also receives the theme's caption colours.
- Windows-native utility: Segoe UI Variable carries the interface; no web fonts are bundled.

## Colors

Two separate palettes selected by `html[data-theme]`. Token names below are the CSS custom properties; hex values are the frontmatter keys above.

### Midnight (dark)

- **Canvas** `--canvas` (#071426), **panel** `--panel` (#0b1d35) for the details panel and torrent card, **raised** `--panel-2` (#102640) and the stage gradient `#0f2643` to `#0b1d36` with a 9% ice radial wash at the top right, **sheet** `--sheet` (#0c1f38), **menu** `--menu` (#10253f), **toast** `--toast` (#14304f).
- **Text** `--text` (#e4eefc), `--text-2` (#a0b4ce) for secondary lines, `--text-3` (#8ea2be) for caps labels and hints (kept at least 5.2:1 on the lightest stage area). Big stage numeral is #f4f8ff.
- **Ice-blue accent** `--accent` / `--primary` / `--fill` / `--info` (#bcd8ff); hover #d3e5ff; ink on it #06203f. Focus ring is white (#ffffff) so it never competes with the accent.
- **Champagne** `--packet` (#ecd3a4) is reserved for transfer packets and the logo mark on the core while active.
- **Status:** ok #8fdcb8, warn #e6c48c, waiting #f0b47a, error #ffa3a3; danger button #ff9d9d with ink #3a0a12. Bar fills: paused #cdb084, done #8fdcb8, error #ff9d9d, waiting #f0b47a, piece-partial rgba(188,216,255,.5).
- **Lines:** hairline `--line` rgba(188,216,255,.11); control boundary `--field-line` rgba(188,216,255,.42); hover boundary `--line-strong` rgba(188,216,255,.58); `--track` rgba(188,216,255,.13); `--hover` .06, `--hover-strong` .11, `--chip` .10; field fill `--field` .05.
- **Selected row** `--selected` (#15304f) with a 3px accent edge.
- **File-tile base** #11284a; category label colours: default #9db0c9, Videos #9cbcff, Music #c9adff, Documents #9fe0cb, Programs #f3bd8f, Archives #e6c88f, Images #f5aecd, torrent #86d9ea.
- **Switch:** off outline #8296b3 with knob #a0b4ce on a transparent track; on track #bcd8ff with knob #071426.

### Caramella (light, with a plum floor)

- **Ink** `--ink` (#351149) is both the text colour and the outline colour: every border, offset shadow, bar outline and cap uses it.
- **Canvas** (#ffe2f7) with two soft radial washes (#fff3fc top left, #f3dcff top right); **panel / paper** (#fff8fe), `--panel-2` (#ffeefb), sheet foot #ffe9f8, error background #ffe3e9; masthead gradient #fff6fd to #ffd9f3.
- **Plum floor** (#45195e to #3a1450 gradient) holds the filter tabs, column heads and rows; plum select #5a2478 with border #8a4bb0; text on plum #ecd2f4 (tabs, icons), #fff3fc (empty text), #d7b7e6 (column heads).
- **Magenta** accent `--accent` (#e0189a) for the percentage, focus borders, selected rings, switch-on, checked choice. **Candy fill** for primary buttons and selected tabs: gradient #ff8fdc to #ff4fc2 (hover #ffa6e4 to #ff63ca). Danger gradient #ff8f9f to #f2506c.
- **Progress:** track `--track` (#e6c5ff); fill gradient #9c52f6 to 55% then to mint #98f0d3 (sized to the fill, so a partial bar ends in mint); done gradient #5fd9b4 to #98f0d3; paused #a77fcf; error #f2506c; waiting #f7a95c; piece-partial #c79cf2.
- **Status text (all at least 4.5:1 on paper):** info #7a33e6, ok #0a7556, warn #9a5300, waiting #b0470f, error #c8173f. Text `--text-2` #6c3f80, `--text-3` #85589a.
- **Selected row** background #ffe9f8, ring #e0189a. Hover `--hover` rgba(224,24,154,.08), `--hover-strong` .14. Scrollbar thumb rgba(53,17,73,.30), on the floor rgba(255,220,245,.42).
- **File stickers** (ink label on a pastel): default #c79cf2, Videos #ff9bd8, Music #c9a4ff, Documents #a6f0d8, Programs #ffd08a, Archives #fff3a1, Images #ffb3c4, torrent #9be4f5; fold rgba(255,255,255,.6).
- **Switch:** off = white track, 2px ink outline, knob #85589a; on = #e0189a track, 2px ink outline, white knob.

### Named Rules

**The Real-State Rule.** A colour or glyph that says "moving", "done" or "failed" must come from a status in the snapshot. Nothing decorative may imply data.
**The Own-Palette Rule.** Themes never share a literal colour in component CSS; components read tokens, and a theme file overrides them. New surfaces take tokens first, then a per-theme override.
**The Ink Rule (Caramella).** Anything with an edge in Caramella is outlined in `--ink`, 2px on chrome and 1.5px on bars, and is never outlined in a lighter colour.
**The One-Champagne Rule (Midnight).** Champagne appears only on packets and the active core mark.

## Typography

**Interface face (both themes):** Segoe UI Variable Text, then Segoe UI, system-ui, sans-serif (`--font-ui`), 13.5px/1.45, weight 400, tabular numerals.
**Display face:** Midnight uses Segoe UI Variable Display, then Segoe UI (`--font-display`). Caramella overrides it with **Delta Round**, declared with `@font-face { src: local("Arial Rounded MT Bold"), local("ArialRoundedMTBold"); font-weight: 400 900 }` so the browser never smears a synthetic bold over the one heavy face; if Arial Rounded is not installed the stack falls back to Segoe UI Variable Display. No font file is bundled.
**Mono:** Cascadia Mono, Consolas (links, info hash, peer addresses), 11.5px; in Midnight coloured `--text-2` because Consolas renders heavier than Segoe on navy.

**Character:** Midnight is light and precise (a 300-weight numeral, small tracked caps). Caramella is round and heavy (700 everywhere display is used, tabs and buttons included).

### Hierarchy (sizes and weights as shipped)

- **Stage numeral:** Midnight 46px/300, -0.03em, with a "%" at 18px/400 in `--text-2`; 38px with details open, 36px in windows 700px tall or less. Caramella 30px/700 in #e0189a with a 15px "%".
- **Stage title (h1):** 21px/600, -0.01em (Caramella 17px/700 Delta Round); one line, ellipsis, full name in `title`.
- **Empty-stage title:** 24px/600. **Sheet title (h2) and empty-list title:** 18px/600. **About title:** 17px/600. **Drop title:** 18px/600.
- **Stat value (dd):** 17px/400 with 12px unit in `--text-2` (Caramella 14.5px/600 Segoe UI Variable Text). **Stat label (dt):** 10.5px caps, .09em, `--text-3` (Caramella weight 700, .05em).
- **Body / row names:** 13.5px; file names 600, status words 500, secondary line 12px `--text-2`.
- **Buttons:** 600 (Caramella 700 Delta Round, .01em). **Tabs:** 500, selected 600 (Caramella 700). **Small tabs (details):** 12.5px.
- **Hints, field labels, table text, now-source:** 12px or 12.5px. **Column heads and details-table heads:** 11px/600 caps .06em (table heads 10.5px). **Kbd:** 10.5px or 11px/600.
- **Brand:** "Delta" 15px/700 caps .16em over "Downloader" 9.5px caps .24em (hidden at 960px wide and below). Caramella: 19px/700, mixed case, .04em; sub-line .12em/700.
- **File-tile label:** 8.5px/800 caps .04em.

### Named Rules

**The Weight-Ladder Rule.** In a row the file name is the heaviest thing (600); the status word is 500 so it does not compete with it.
**The Tabular Rule.** Numbers that change (speed, percent, ETA, sizes) render in tabular figures and are right-aligned in their column.

## Layout

**Frame.** `.app` is a full-height grid with explicit rows: `auto auto minmax(0, 1fr) auto auto`, and each part is pinned to its row (`masthead` 1, `stage` 2, `workspace` 3, `inspector` 4, `statusbar` 5). The pinning is load-bearing: hiding the stage or the details must leave the other parts in their rows. `html` and `body` never scroll; the ledger body scrolls (always-visible 12px scrollbar, so the column head reserves `padding-right: 26px`).

**Gutter and rhythm.** Side gutter 20px (`--gutter`) for masthead, stage, workspace, details and status bar. Vertical gaps in use: stage top 16px, workspace top 14px, details and status bar top 10px; masthead padding 12px, gap 18px. Row grid padding 14px, column gap 14px. Dialog padding 22px sides, body gap 14px. Smaller gaps in use: 6px (control groups), 8px, 12px. Spacing is not on one scale (see Known gaps).

**Ledger columns (default).** `minmax(220px, 2fr) 92px 148px minmax(130px, 1fr) 96px 96px 76px` for Name, Size, Status, Progress, Speed, Time left, actions. The name column and the progress column share spare width (2fr : 1fr), so names stay near their data on wide windows. Size, Speed and Time left are right-aligned, and their column heads are right-aligned too. Row height 58px (Caramella 56px; 52px in Midnight in windows 700px tall or less).

**Stage geometry.**
- Midnight: stage 232px tall (186px with details open), radius 12px. The card is `min(56%, 760px)` wide with padding 20/26/18 (14/24/12 with details open); the scene canvas fills the rest; a 1px hairline divides them at the card edge.
- Caramella: stage 286px tall (200px with details open), radius 18px, 2px ink border. The concert fills it; the console is `min(580px, 58%)`, centred, aligned to the bottom, padded 13/18/14. The console is the same data as Midnight's card (title, source, numeral, stats, bar, state, actions).

**Breakpoints (as shipped, by width).**
- 1080px and below: the Time left column goes (six columns: `minmax(200px, 1fr) 84px 132px minmax(110px, 150px) 88px 68px`). Midnight's stage card widens to 64% (padding-inline 22px), the scene shrinks to 36%, the divider moves to 64%, stat gap drops to 22px and stats from the fifth on (torrent "Uploaded") are hidden. A clipped stat is better than a lost action row, so `.now-stats` never wraps (`flex-wrap: nowrap; overflow: hidden`).
- 1000px and below (Caramella): dancers shrink to 78% of the stage height; console width `min(520px, 62%)`.
- 960px and below: the brand sub-line hides and the Size column goes too (five columns: `minmax(180px, 1fr) 130px minmax(100px, 140px) 84px 64px`).
- Wide windows (the 1920px capture): the ledger takes the full width with the 2fr/1fr split; Midnight's card stays capped at 760px and the scene takes the rest.

**Breakpoints (by height).**
- With the details open, **at 760px of height and below the stage is hidden** (`html[data-inspector="on"] .stage { display: none }`): the stage and the details describe the same download, so the details win and the list keeps its rows. The scenes stop while the stage is hidden.
- 700px and below: `--stage-height` 186px, `--row-height` 52px (Midnight; Caramella keeps 56px), details panel 150px, stage numeral 36px (Caramella stays 30px). Caramella stage 236px and its sign 44px tall.
- 640px and below (Caramella): stage 200px, concert sign hidden, console bottom padding 12px.
- With details open Caramella also hides the sign and uses a 200px stage; Midnight's stage card tightens its padding.
- The window host's minimum client area is about 884 by 561; at that size both themes keep the action row, the tabs and at least three rows with details open.

**Details panel.** Between workspace and status bar: 176px tall, 1px `--line` border, radius 12px, panel fill. Its tab strip is small (30px tabs; Caramella 28px) with a close chevron at the right. The body scrolls with scroll shadows (cover gradients with `local` attachment over shaded edges), padding 8/16/14.

**Stage hide.** The button after the file-type select toggles `html[data-stage]` (`delta-stage` in localStorage). When the stage is off and the list is empty, the empty state carries an Add download button so the action does not vanish with the stage.

## Elevation & Depth

Two systems, one per world, and neither borrows from the other.

**Midnight: tonal layering.** Surfaces step lighter as they come forward (canvas, panel, raised navy, menu and toast). The only soft shadows are on the stage and on popovers.
- Stage: `0 14px 34px rgba(0, 6, 18, .34), 0 1px 0 rgba(255, 255, 255, .04) inset`
- Popover (menu, toast, sheet): `--shadow-pop` = `0 22px 54px rgba(0, 5, 16, .6), 0 3px 10px rgba(0, 5, 16, .45)`
- Backdrop `rgba(2, 8, 18, .62)` with 2px blur (3px for the drop overlay).

**Caramella: ink outline plus offset shadow.** Raised things are outlined in ink and sit on a hard ink offset that shortens when pressed. This is the world's own material (stickers and capsule buttons), approved by the owner; it applies only inside Caramella.
- Stage: `0 4px 0 ink, 0 16px 28px rgba(53, 17, 73, .22)`; console `0 5px 0 ink, 0 18px 26px rgba(53, 17, 73, .4), inset 0 2px 0 #fff`; floor `0 4px 0 ink, 0 14px 24px rgba(53, 17, 73, .2)`; details panel `0 3px 0 ink`.
- Primary/danger capsule: `0 3px 0 ink, inset 0 2px 0 rgba(255,255,255,.6)`; pressed `0 1px 0 ink` and `translateY(2px)`. Subtle capsule `0 2px 0 ink`; pressed `0 1px 0 ink`, `translateY(1px)`.
- Paper rows: 2px ink border, `inset 0 2px 0 #fff` highlight.
- Popover `--shadow-pop` = `0 5px 0 #351149, 0 20px 40px rgba(53, 17, 73, .34)`; backdrop `rgba(53, 17, 73, .46)` with 2px blur.

**The Pressed-State Rule.** In Caramella a pressed capsule moves down by the amount its offset shadow shrinks.
**The Tonal Rule.** In Midnight, depth comes from surface value and hairlines; do not add outlines in ink or hard offsets.

## Shapes

- **Midnight:** 8px controls (`--radius-control`), 12px panels (stage, details), 14px dialogs, 10px menu and toast, 6px menu items and tab count chips, 99px bars, 5px file tiles and kbd, 8px scrollbar thumbs, 18px drop card.
- **Caramella:** capsule (99px) for buttons, search, tabs, file-type select and settings nav; 12px for inputs and choice cards (`--radius-control`); 14px for paper rows, menu and toast; 18px stage; 20px console, plum floor and dialogs; 7px sticker tiles.
- **File tile:** a 34 by 40px sheet with a 10px folded top-right corner (clip-path), carrying the extension (or "tor" for multi-file torrents) in 8.5px caps; category sets the label and fold colour. Midnight: one navy tile with a coloured label, fold and 30% hairline edge. Caramella: pastel sticker with an ink label.
- **Borders:** hairline 1px `--line` in Midnight; 2px ink on Caramella chrome; control border `--border-control` 1px (Caramella 2px ink). Dividers inside Caramella sheets are 2px at 16% ink.
- **Icons:** one SVG sprite (`#i-*`) on a 24-unit grid, stroke style, `currentColor`; default 18px, 15px in status words, selects and file tiles, 16px in menus, 14px in the stage source line and status bar, 30px in the drop card. Stroke width is tuned per rendered size (2 at 18px, 2.4 at 15px, 2.25 in menus, 2.6 at 14px, 1.5 in the drop card) to land near 1.5px lines. Play and pause are filled; everything else is stroked.

## Components

### Masthead
Brand mark (26px triangle) and wordmark at the left; a centred search field (flex 260 to 420px, 34px tall; Caramella a 36px ink-outlined pill) with a `Ctrl F` kbd hint that hides on focus; at the right Resume all, Pause all, a 1px rule, Theme, Settings (quiet square icon buttons) and the primary **Add download**. Masthead has a 1px `--line` bottom border (Caramella: 2px ink, blush gradient). Resume all is disabled unless something is paused, queued or failed; Pause all is disabled unless something is running. The pause-all glyph (two bars plus two thin strokes, `#i-pause-all`) is the owner-approved glyph.

### Buttons
- **Primary:** accent fill, accent-ink label, padding 0 16px, 34px tall. Midnight hover #d3e5ff; Caramella candy gradient, hover lighter gradient, ink outline, capsule.
- **Subtle:** field fill, `--field-line` border, `--text` label; hover raises the border to `--line-strong` and fills `--hover`. Caramella: white, 2px ink border, `0 2px 0 ink`, hover #ffeffb.
- **Quiet:** transparent, `--text-2` label, hover fill `--hover` and `--text`. Square variant is 34px (stage actions 30px, row actions 32px).
- **Danger:** `--danger` fill with `--danger-ink` label (Remove only); hover `brightness(1.06)`.
- **Disabled:** opacity .45, default cursor, no hover or press.
- **Stage toggle (Pause, Resume, Retry, Open, Stop seeding):** Midnight subtle with accent label and a rgba(188,216,255,.34) border; Caramella wears the primary candy treatment with ink outline.

### Stage
Head: file tile, title with a source line below it (link or magnet icon plus host or "Torrent · n files"), numeral at the far right. Stats (`dl`, nowrap): Speed (or Upload while seeding), Time left (or Next try while waiting), Size ("n of total" while partial), and Connections for HTTP or Peers plus Uploaded for torrents; missing values show "–" with an accessible "none" label. Foot: progress bar, then the state word, a one-line note (completed shows the path and "Checksum verified"; paused explains resume; queued explains the wait) and the action group (Change link when relevant, toggle, Details, Show in folder, ⋯).
- **Failed, or waiting with retries:** the reason replaces the stats row as a two-line-clamped alert with a 2px inset edge in the status colour; the note hides; HTTP jobs get a subtle **Change link** button beside the toggle. This is the outage-handling surface: it shows the real server message and "Retry in 18 s" in the state word.
- **Empty stage:** "Your next download starts here", one sentence, and a primary Add download button (Caramella: centred inside the console, 17px title).
- Switching the selected download never slides the bar from the previous job's value (the fill's transition is suppressed for two frames on a job change).

### Filter tabs
Status words (All, Active, Queued, Paused, Completed, Failed) with a count chip; Queued and Failed appear only while they have jobs (or are the active filter). 36px tall, 12px padding, count chip 11px/700 in a 6px-radius chip. Selected: Midnight = brighter text, weight 600, filled accent chip with ink label, and a 2px accent underline 3px below the tab; Caramella = candy pill (ink label) with an ink chip count, on the plum floor where unselected tabs are #ecd2f4. The strip clips overflow but has 4px padding (and -4px margin) so underline and focus ring are not cut. At the right: the file-type select (Videos, Music, Documents, Programs, Archives, Images, Other, Torrents) and the stage toggle button.

### Ledger rows
Grid row with the file tile and two-line name cell (name 600, source or reason 12px), size, status word, progress bar with a 38px percentage, speed (full `--text` while downloading, `--text-2` otherwise; seeding shows "↑ rate"), time left, and a toggle plus ⋯ action pair (opacity .78, full on hover or selection). Each row carries `data-status` which colours the status word and bar. Sort heads are text buttons with a CSS triangle for direction.
- **Midnight:** 1px `--line` bottom border on a flat canvas; hover `--hover`; selected `--selected` with a 3px accent edge plus a 1px rgba(188,216,255,.28) hairline.
- **Caramella:** each row is a white-ish paper card (fill `--panel`, 2px ink border, 14px radius, 6px gap, white inset highlight). Hover turns white and lifts 1px; selected turns #ffe9f8 with a 2px #e0189a inset ring.

### Status words
Always icon plus word, in the status colour: Queued (clock), Connecting and Downloading (a 8px pulse dot, info colour), Paused (pause, warn), Completed (check, ok), Failed (alert, error), Waiting for server (clock, wait colour; the word becomes the live countdown "Retry in 18 s"; "Reconnecting" while connecting after retries), Seeding (up arrow, ok). The pulse dot animates only in full-motion mode.

### Progress bars
6px high (4px thin in the Files table), 99px radius, track `--track`. The fill's width is `--p` with a 0.6s linear ease between snapshots; its colour follows status (default, paused, done, error, waiting).
- **Unknown size** while connecting or downloading: a 34% fill sweeping back and forth (1.4s); in reduced motion a static diagonal hatch in the paused colour says "size unknown" without implying progress.
- **Caramella:** the stage bar is 12px with a 2px ink border; row, table and connection-lane bars are 11px with a 1.5px ink border, white track and a 1.5px ink cap on the leading edge of the fill (`box-shadow: 1.5px 0 0 ink`), so the point reached is the most visible part. Fill is violet to mint; done is mint-green.

### File tiles
See Shapes. In the Add dialog's torrent card and in the stage head the same tile is used.

### Details panel and its tabs
HTTP downloads: Overview, Connections, Sources. Torrents: Overview, Files, Peers, Trackers. Tabs are the small tab style (Midnight underline; Caramella pill). Overview is a facts grid (92px label column, 7/14px gaps, copy and reveal buttons inline, 26px tall); a torrent also gets a 60-cell piece map (9px cells, 2px gaps; done = ok colour, partial = `--fill-partial`). Connections shows one lane per segment (26px index, bar, "done of size" at 150px; lanes max 760px). Sources is a table of Original and mirrors with an "In use" marker and a Change link or mirrors button. Files is a table with a checkbox (native `accent-color` = accent), thin bar and percent per file; its DOM persists between updates so clicks are never lost. Peers and Trackers are tables with the text column wide and numeric columns right-aligned. Tables use sticky 10.5px caps heads and 1px row rules.

### Dialogs
Native `<dialog>`, top-anchored (`margin-block: max(40px, 9vh) auto`, max-height to the viewport) so the sheet grows downward instead of re-centring when fields appear. Widths: default 620px (Add), narrow 480px (Use a new link, Remove confirmation), wide 780px (Settings), all capped at the viewport minus 48px. Structure: fixed head (18px title and a close button), scrolling body (8/22/18 padding, 14px gap), fixed foot with actions at the right on a darker (Midnight rgba(4,12,26,.35)) or pink (#ffe9f8) strip. Caramella heads reuse the masthead gradient with a 2px ink rule. Errors are inline `role="alert"` boxes (`--error-bg`, `--err`). The Add dialog's "File name" and "More options" appear only for a single web link; a loaded torrent shows a card with a checkable file list (max 176px).
- **Fields:** 34px (36px in Caramella) minimum height, `--field` fill, `--field-line` border (Caramella white fill, 2px ink border), radius 8px (12px); textarea in mono 12.5px; placeholder `--text-3`; labels 12.5px/600 with a lighter "optional" tag; disabled dependents drop to opacity .5.
- **Remove confirmation:** Cancel is first in focus order so Enter or Escape keeps the download.

### Settings layout
Wide sheet; a 148px nav (General, Transfers, Recovery, Torrents, Schedule, Network, About; 32px buttons, 7px radius, Caramella pills; current item uses `--selected`, Caramella #ffd9f3) beside scrolling panes (fixed `height: min(440px, 100vh - 200px)`, 22px gap, the pane has 4px padding and -4px margin so focus rings are not clipped). General holds download folder, theme and motion choice cards, "Offer copied links" and the list export and import buttons. Switch-dependent fields (schedule times, give-up minutes, incoming port) are disabled while their switch is off. About shows the mark, version, a sentence, and a two-column shortcut list of 11px kbd chips.

### Switches
A 36 by 20px pill. **Off** = outlined track (1.5px; Caramella 2px ink) on a transparent or white fill with a small 12px knob; **on** = filled track with a 14px knob that slides 16px (`.2s`, ease-out). Label bold with a 12px description below. Both states pass 3:1 for UI parts (see Accessibility).

### Choice cards
Two-column grid (8px gap) of radio cards: 10/12px padding, field border, radius control. Checked = accent border plus 1px inset accent ring on `--selected` (Caramella #ffe9f8). Theme cards add a 56 by 36px swatch (6px radius): Midnight #071426 with a #0f2643 lower band, 1px ice edge and a 16 by 5px #bcd8ff bar; Caramella #ffe2f7 with a 2px ink border, a #45195e floor strip and a #ff4fc2 pill. Motion cards: Full ("Live scene and dancers") and Reduced ("Still scene, quiet updates").

### The ⋯ menu
Fixed popover, min-width 216px, padding 6px, 10px radius (Caramella 14px, 2px ink border), entry `pop` .14s. 32px items with a 16px icon in `--text-2`, grouped by 1px rules; Remove is the danger item in `--err`. Items by state: Pause or Resume or Retry, Retry now (waiting), Open (completed or seeding), Details, Show in folder, Copy link (or Copy magnet or name), Change link or mirrors (unfinished HTTP), Remove from list. Opened by the row or stage ⋯ button or the context menu; dismissed by Escape, outside pointer, blur, resize or scroll.

### Toasts
Bottom-right (20px from the right, 46px above the bottom), stacked, max-width 440px, `--toast` fill and `--toast-ink`, 10px radius (Caramella 14px, 2px ink), icon coloured info or ok or err, optional subtle action button (28px). Enter `toast-in` .28s from 10px below; leave `toast-out` .2s sliding right, then removed on `animationend`. Default timeout 5.2s (2.2 to 20s by case). `role="status"` live region.

### Empty state
No jobs: the stage shows its empty message, the column head hides, three ghost rows (the real row grid, a tile plus two bars in `--chip`, dashed bottom rules, 35% opacity; Caramella a plum dashed rule at 50%) stand above one line "Paste a link anywhere with Ctrl V, drop a .torrent file, or press Ctrl N." The ghosts show the list's shape without inventing history. Only Add download is offered when the stage is off. A filter that matches nothing instead shows "Nothing matches" and a Clear search and filters button.

### Drop overlay
Full-window fixed layer (z 80) with the backdrop and blur, centring a card: 2px dashed accent border, 18px radius, 34/46px padding, 30px down-arrow icon in the accent, "Drop to add" (18px/600) and "A .torrent file, a web link or a magnet link". It ignores pointer events and shows only while a relevant drag (files, URI or text) is over the window.

### States per theme

| State | Midnight | Caramella |
|---|---|---|
| Hover (row) | `--hover` rgba(188,216,255,.06) | white card, lifts 1px (not in reduced motion) |
| Hover (button) | quiet gains `--hover`; subtle border to `--line-strong`; primary #d3e5ff | subtle #ffeffb; primary lighter gradient; quiet `--hover` rgba(224,24,154,.08); details tabs `rgba(224,24,154,.10)`; filter tabs on the floor `rgba(255,255,255,.10)` with white text |
| Active/pressed | `translateY(1px)` on all buttons | primary/danger `translateY(2px)` with `0 1px 0 ink`; subtle `translateY(1px)` |
| Focus (keyboard) | 2px #ffffff outline, 2px offset; fields: accent border plus 3px rgba(188,216,255,.22) ring | 2px #c8128a outline, 2px offset; on the plum floor, column heads and empty state #ff8fdc; fields: #e0189a border plus 3px rgba(122,51,230,.22) ring; file-type select 2px #ff8fdc outline |
| Selected (row) | #15304f, 3px accent edge, 1px hairline | #ffe9f8, 2px #e0189a ring |
| Selected (tab) | bold, accent chip, 2px underline | candy pill with ink chip |
| Selected (choice, nav) | accent border, `--selected` fill | #e0189a border, #ffe9f8 fill; nav #ffd9f3 |
| Row cursor (keyboard) | 2px focus outline inset by 2px while the list has focus | same, #c8128a (#ff8fdc on the floor when nothing has the cursor) |
| Menu item focus | `--hover-strong` plus inset 1.5px #ffffff | `--hover-strong` plus inset 1.5px #c8128a |
| Disabled | opacity .45 (buttons), .5 (field groups); menu items `--text-3` | same; no hover, no press |

The list takes focus as a listbox. With no row cursor yet, the whole list shows the focus outline (inset by 2px).

## Do's and Don'ts

### Do:
- **Do** let the selected download own the stage, and keep the ledger as the one list of everything.
- **Do** pair every status colour with its word and icon, and keep the status words from the snapshot (the live "Retry in n s" wording included).
- **Do** read colours from the tokens, and override per theme; check a new text pair against the Accessibility table before shipping it.
- **Do** write only what changed to the DOM (`put()`), keep the Files table DOM between updates, and keep two-line name cells with ellipsis and a `title`.
- **Do** keep dialogs top-anchored with fixed head and foot, and put the primary action at the right.
- **Do** give Caramella anything new an ink outline, an ink offset on raised capsules, and a pressed state; give Midnight tonal steps and a hairline.
- **Do** show failure in the stage (reason in place of stats, Retry and Change link) as well as in the row.

### Don't:
- **Don't** show motion, packets, dancers, meters, sweeping or sliding bars without data behind them.
- **Don't** show progress for a different download: switching selection must not animate the bar.
- **Don't** put `animation: none` on `.toast`: toasts are removed on `animationend`.
- **Don't** let a stage stat row wrap in narrow windows; hide trailing stats before losing an action.
- **Don't** hide the stage with `display: none` without keeping the explicit grid rows.
- **Don't** use colour alone for state, or low-alpha boundaries for fields (field lines are .42 alpha in Midnight for 3:1).
- **Don't** carry Caramella's ink offsets, capsules or concert into Midnight, or Midnight's hairline-and-tonal depth into Caramella.
- **Don't** invent history in empty states; the ghost rows show shape only.

## Motion

**What moves, and only with real data.**
- **Midnight scene** (canvas, `requestAnimationFrame`, delta capped at 50ms, device pixel ratio capped at 2): the core block fills to the selected download's progress; orbiting nodes equal segments, peers (max 8) or connections; **champagne packets run along the channels only while the selected job is downloading with a rate above 0**, at a rate that grows with speed; done recolours the sculpture mint, failed red. A slow idle spin continues while the scene is running, with or without data (ambient, accepted).
- **Caramella concert:** dancers step through four poses on a 164 BPM beat and bounce, beams sweep, only while **any** job is downloading with a rate above 0; when data stops they **hold pose and bounce phase** (animation paused, not reset) and resume from there. The floor meters show the last 26 one-second total-speed samples normalised to their peak, and read zero when motion is off.
- **Bars** ease 0.6s linear between 500ms snapshots (smoothing real values) and the status pulse dot beats at 1.6s while downloading or connecting.
- UI motion is short and structural: menu pop .14s, toast in .28s and out .2s, dialog `sheet-in` .22s with a fade backdrop, tab and button colour .12 to .15s, switch knob .2s, Caramella row lift .14s. Easing `--ease-out` = `cubic-bezier(.16, 1, .3, 1)`.

**Pausing the decoration is not pausing downloads.** Hiding the stage, choosing Reduced, opening a dialog or minimising stops the scene only.

**Scenes run only when all of these hold** (`applyMotion()`): the app motion setting is Full; the page is visible; the stage is on and actually displayed (not auto-hidden by the 760px rule); no dialog is open; the Windows reduced-motion preference is off; and the scene belongs to the current theme. It re-evaluates on dialog open and close, visibility change, stage toggle, details toggle, theme change and when the `(max-height: 760px)` or `(prefers-reduced-motion: reduce)` media queries change, so switching the Windows animation setting while Delta runs takes effect.

**Reduced motion has two sources.**
- **App setting** (Settings, General, Motion = Reduced; `html[data-motion="reduced"]`): scenes stop (Midnight draws one still frame; the concert stops and meters go to zero); the pulse dot, the bar-width ease and Caramella's row lift are off; unknown-size bars become the static hatch; dancers and beams have `animation: none`.
- **Windows setting** (`prefers-reduced-motion: reduce`): all animation and transition durations become **.001ms** with iteration count 1 (`!important`), the unknown-size bar becomes the static hatch, Caramella's row lift is off, and the scenes stop through `applyMotion()`.

**The .001 ms technique, and why.** Reduced motion shortens animations to .001ms instead of removing them with `animation: none`. A toast is removed from the DOM on `animationend`; with `animation: none` that event never fires and toasts would stay forever. Anything else that waits on an animation end must follow the same rule. The one exception is the unknown-size sweep, where `animation: none` is correct because nothing listens for its end. The app setting does not alter the short menu, toast and dialog entry animations; only the Windows setting shortens them.

## Accessibility

**Contrast (WCAG 2.x, alpha colours composited over the surface they sit on). Thresholds: 4.5:1 normal text, 3:1 large text and UI parts. Values are from `build\design-fix\contrast.txt`, recomputed after the fix passes, plus the review's passes for pairs the fixes did not touch.**

| Theme | Pair | Ratio | Need | Result |
|---|---|---|---|---|
| Midnight | `--text-3` #8ea2be on the lightest stage area #182f4c | 5.20 | 4.5 | pass |
| Midnight | `--text-3` on canvas | 7.09 | 4.5 | pass |
| Midnight | `--text-3` on selected #15304f | 5.14 | 4.5 | pass |
| Midnight | `--text-2` #a0b4ce on stage | 6.40 | 4.5 | pass |
| Midnight | `.mono` `--text-2` on panel #0b1d35 | 7.99 | 4.5 | pass |
| Midnight | field line .42 on sheet / on canvas | 3.11 / 3.17 | 3 | pass |
| Midnight | hover line .58 on sheet / on canvas | 4.70 / 4.94 | 3 | pass |
| Midnight | switch off outline #8296b3 / off knob #a0b4ce on sheet | 5.49 / 7.81 | 3 | pass |
| Midnight | switch on: knob #071426 on track #bcd8ff | 12.67 | 3 | pass |
| Midnight | selected accent edge #bcd8ff on #15304f | 9.19 | 3 | pass |
| Midnight | selected 1px hairline (.28) on #15304f | 2.04 | 3 | **fail (accepted)**: the 3px accent edge carries the selection |
| Midnight | selected fill vs hover fill | 1.23 | 1.0 | pass (indicator only) |
| Midnight | menu focus ring #ffffff on menu #10253f | 15.46 | 3 | pass |
| Midnight | tile labels on #11284a: Videos 7.75, Music 7.65, Documents 9.82, Programs 8.75, Archives 9.13, Images 8.29, torrent 9.20, default 6.65 | 6.65 to 9.82 | 4.5 | pass |
| Midnight | focus ring #ffffff on canvas / on selected row | 18.5 / 14.6 | 3 | pass (review) |
| Midnight | primary label 11.2, subtle 12.7, danger 8.6, status colours 7.6 to 12.7, body 11.5 to 15.8, `--text-2` 6.3 to 8.7 | | 4.5 | pass (review, unchanged tokens) |
| Caramella | `--ok` #0a7556 on row / selected row / stage card | 5.45 / 4.95 / 5.28 | 4.5 | pass |
| Caramella | `--warn` #9a5300 on row / selected row | 5.57 / 5.06 | 4.5 | pass |
| Caramella | `--focus` #c8128a on row or white / sheet / canvas / masthead low | 5.37 / 5.14 / 4.47 / 4.21 | 3 | pass |
| Caramella | plum focus #ff8fdc on #45195e / #3a1450 | 6.57 / 7.32 | 3 | pass |
| Caramella | select focus outline #ff8fdc on #5a2478 | 5.22 | 3 | pass |
| Caramella | selected ring #e0189a on #ffe9f8 | 3.83 | 3 | pass |
| Caramella | switch off outline ink on #fff8fe / off knob #85589a on white | 15.15 / 5.44 | 3 | pass |
| Caramella | switch on: white knob on #e0189a / on-track vs sheet | 4.41 / 4.22 | 3 | pass |
| Caramella | ink cap and outline on track #e6c5ff | 10.39 | 3 | pass |
| Caramella | `--fill-paused` #a77fcf on a white track | 3.19 | 3 | pass |
| Caramella | sheet-head ink rule vs gradient #ffd9f3 | 12.41 | 3 | pass |
| Caramella | body 12.4 to 15.2, `--text-2` 6.2 to 7.6, `--text-3` 4.53 to 5.21, info 5.30 to 5.84, waiting 4.86 to 5.36, error 5.00 to 5.51, plum tabs 9.71, plum counts 6.94, column heads 7.60 | | 4.5 | pass (review, unchanged tokens) |
| Caramella | magenta 30px numeral #e0189a on console | 4.09 | 3 (large) | pass |

Disabled controls (opacity .45) are exempt. Review notes not acted on: Midnight `--text-3` on the toast fill is 4.45:1 but no toast uses it; Caramella `--text-3` on the masthead's lower gradient is 4.27:1 but nothing uses that pair.

**Keyboard model.**
- Global: **Ctrl+N** Add download; **Ctrl+V** anywhere (outside a field, no dialog open) with a web or magnet link on the clipboard opens Add with it; **Ctrl+F** focuses and selects Search; **Ctrl+,** Settings; **Ctrl+Enter** in the Add links box adds and starts.
- List (when focus is not in a field): **Up/Down** move the row cursor and selection (Shift extends the range; the row scrolls into view); **Ctrl+A** select all; **Space** pause or resume the selection (not when a button has focus); **Enter** open a completed download or pause/resume otherwise; **Delete** asks to remove the selection.
- **Escape**: closes the ⋯ menu first; leaves a dialog to the dialog; otherwise clears Search, then the selection.
- ⋯ menu (`role="menu"`, items `role="menuitem"`): opening moves focus to the first item; **Up/Down/Home/End** move among enabled items and wrap, without touching the list selection behind it.
- The list is a multi-select `listbox` (`tabindex="0"`) with `option` rows and `aria-selected`; filter and details tabs are `tablist` buttons with `aria-selected`; icon buttons have visually hidden labels (`.sr`); dialogs are labelled by their titles; error boxes are `role="alert"`; toasts live in a polite `role="status"` region; search kbd hints are decorative.

**Focus-return rules.**
- Closing the ⋯ menu by keyboard or by choosing an entry returns focus to what opened it (if it is still in the page); a pointer dismissal does not move focus.
- Dialogs are native modal `<dialog>` elements; on close, focus returns to the control that was focused when they opened. The in-app keyboard test (`tests\app\README.md`, case `keyboard`) asserts focus returns to the opener after every dialog and after the row menu.
- Initial focus: Add focuses the links box; Use a new link selects the address; Settings focuses the dialog itself; Remove confirmation focuses Cancel (the first focusable).
- Focus rings are never clipped: tab strips and Settings panes pad their scroll boxes; Caramella uses a light ring on the plum floor.

## Owner-Approved Decisions

Approved by the owner on 2026-11-17 after the design review and two fix passes; they are not open fixes.
- **Stage auto-hide:** with details open, the stage hides at 760px of height and below.
- **Caramella's stage is 286px at the default window** (it leaves about 4.5 rows; the 256px alternative was declined).
- **The current pause-all glyph** (`#i-pause-all`) stays.
- Both themes, as built, including Caramella's ink offsets and concert art.

## Known Gaps

- **Font sizes are not consolidated into tokens.** About 18 sizes are in use (8.5, 9.5, 10.5, 11, 11.5, 12, 12.5, 13.5, 14.5, 15, 17, 18, 19, 21, 24, 30, 36, 38, 46px) with near-duplicates (10.5 and 11; 12 and 12.5; 17, 18 and 19). The review's proposed `--fs-*` scale (11, 12, 13.5, 15, 18, 21, 46) is not applied.
- **Spacing is not on one scale.** Off-grid values remain (3.5, 5, 7, 9, 11, 13px) and the gaps between the main blocks differ (16, 14, 10, 10). The review's 4-point scale is not applied.
- **Caramella's concert art exists only at 1x.** `ui\assets\concert-stage.webp` is a 1672 by 941 master drawn with `cover`; it is sharp at the default 1240 CSS px at 100% scaling and softens at 150% scaling, at 1920px wide and on a maximised 1440p window. A 2x master (at least 3344 by 1882) with `image-set()` is not made. The dancers and sign are also single-resolution.
- **The real-keyboard Tab check at the end of the page is not done.** The test suite drives focus with DevTools events; when Tab leaves the last control the synthetic behaviour is one press out of the page and then back at the top. With a real keyboard the hand-over goes through WebView2's `MoveFocusRequested`, which the host does not handle, so a Tab trap cannot be ruled out until it is checked by hand.
- Icon sizes are not reduced to two (16 and 18px); stroke width is tuned per size instead.
- Caramella's display face (Arial Rounded MT Bold via `local()`) is not bundled or guaranteed on Windows; without it the fallback is Segoe UI Variable Display.
- The two optional review ideas are not applied: anchoring Caramella's violet-to-mint gradient to the track, and a static champagne cap on Midnight bars that are receiving data.
- Checkboxes in the Files table and the Add dialog's torrent list are native (`accent-color`), the one native-looking control left.
- The status bar's "Saving to ..." looks like a link titled "Open the download folder" but reveals the selected download; it does nothing with an empty list.
- The seeding speed shows a text arrow ("↑ 820 KiB/s") rather than the sprite's up icon.
- Reduced mode does not shorten the menu, toast and dialog entry animations (only the Windows setting does).

## Screenshots

`evidence\release-2.0\ui\` holds 28 captures, 14 per theme (`index.json` records theme, state, window size and time). Window sizes: 1280 by 800 unless noted.

| State | Midnight | Caramella |
|---|---|---|
| Main (ten jobs, first selected on stage) | `midnight-main.png` | `caramella-main.png` |
| Empty (ghost rows, empty stage) | `midnight-empty.png` | `caramella-empty.png` |
| Compact, details closed (960 by 640) | `midnight-compact.png` | `caramella-compact.png` |
| Compact, details open, stage auto-hidden (960 by 640) | `midnight-compact-details.png` | `caramella-compact-details.png` |
| Add download dialog | `midnight-add-dialog.png` | `caramella-add-dialog.png` |
| Settings, General | `midnight-settings-general.png` | `caramella-settings-general.png` |
| Settings, Torrents | `midnight-settings-torrents.png` | `caramella-settings-torrents.png` |
| Settings, About (shortcuts) | `midnight-settings-about.png` | `caramella-settings-about.png` |
| Details, Files (torrent) | `midnight-details-files.png` | `caramella-details-files.png` |
| Details, Peers | `midnight-details-peers.png` | `caramella-details-peers.png` |
| Waiting download selected (alert and Change link) | `midnight-waiting-selected.png` | `caramella-waiting-selected.png` |
| Failed download selected | `midnight-failed-selected.png` | `caramella-failed-selected.png` |
| Stage hidden | `midnight-stage-hidden.png` | `caramella-stage-hidden.png` |
| Wide (1920 by 1080) | `midnight-wide.png` | `caramella-wide.png` |

The captures show ten simulated jobs from the preview engine (`ui\js\mock.js`), not real history.
