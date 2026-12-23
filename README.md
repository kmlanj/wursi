<p align="center">
  <img src="logo.png" width="120" alt="Wursi logo">
</p>

<h1 align="center">Wursi</h1>

<p align="center">
  <b>A A vibecoded slop context-aware radial menu for After Effects.</b><br>
  Hold <kbd>Shift</kbd>+<kbd>Space</kbd>, flick to a tool, let go.
</p>

<p align="center">
  <a href="https://github.com/kmlanj/wursi/releases/latest"><img src="https://img.shields.io/github/v/release/kmlanj/wursi?color=2680eb&label=download" alt="Latest release"></a>
  <img src="https://img.shields.io/badge/After%20Effects-2024%2B-2680eb" alt="After Effects 2024 or later">
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-0078d4" alt="Windows 10 or 11">
</p>

<p align="center">
  <img src="docs/hero.gif" width="460" alt="Wursi opening with a staggered bounce over a shape layer and unfolding the Operators group">
</p>

## Features

### It changes with your selection

Select a text layer and you get text tools; select keyframes and you get eases; with nothing selected you get **Create**, **Organize**, **Fold**, and **Settings**. There are wheels for layers, text, shapes, solids, precomps, cameras, keyframes, masks, effects, and empty selection.

<p align="center"><img src="docs/contexts.png" width="620" alt="Four wheels: Text, Shape, Mask and Nothing selected"></p>

### Groups unfold into floating petals

Point at a group and its tools unfold as rounded outer petals. Let go over a tool to run it. A group with a single tool runs straight away, and **Anchor** opens as a 3×3 grid. The wheel clamps cleanly inside the screen so outer petals and the anchor grid never clip at monitor edges.

<p align="center">
  <img src="docs/ring.png" width="400" alt="The Operators group on the shape wheel, unfolded into Trim, Repeater, Round, Offset, Zig Zag and Wiggle">
  <img src="docs/anchor.png" width="360" alt="The Anchor group as a 3 by 3 grid">
</p>

### Ease wheel, normalized Copy/Paste & Kease presets

Select keyframes and every slice is an ease drawn as its curve. Hover one and the hub plays the live Bezier curve with handles and an area fill.
- **Normalized Copy / Paste Ease:** Copies all selected keyframe segments as normalized velocity ratios (with spatial arc-length sampling for curved motion paths), so pasting reproduces the same curve across different durations, value deltas, directions, and property types.
- **Kease presets:** Wursi reads your Kease presets straight from Kease's folder. Add a whole Kease folder as one group or single presets as slices—overshoot and anticipation presets add the in-between keyframes for you.

<p align="center"><img src="docs/ease.png" width="420" alt="The ease wheel with In Med highlighted and its live graph in the middle"></p>

### Built to stay fast and out of your way

- **Native C++ Direct2D:** Draws on its own thread at ~2–6 ms a frame with cached geometry, cached text layouts, and zero background polling while closed.
- **Flick filter & strict hit bounds:** Moving fast across a slice on the way to another doesn't trigger it, and clicking anywhere outside visible slices/petals cleanly dismisses the wheel.
- **One undo per action:** Every tool is a single <kbd>Ctrl</kbd>+<kbd>Z</kbd>.
- **Adaptive accent & custom center image:** Defaults to Adobe Spectrum blue (`#2680EB`) to match After Effects natively, or upload any photo / animated GIF in **Settings → Prefs** and the wheel adapts its accent color automatically.

## Install

1. Download `Wursi-*.zip` from [Releases](https://github.com/kmlanj/wursi/releases/latest) and unzip it.
2. Close After Effects. Right-click `install.cmd` and choose **Run as administrator**.
   It finds the newest After Effects under `Program Files`. If yours is somewhere else, open a terminal in the folder and run `install.cmd "D:\path\to\Adobe After Effects 2024"`.
3. Start After Effects, open a comp and hold <kbd>Shift</kbd>+<kbd>Space</kbd>.

## Using it

| Do this | What happens |
|---|---|
| Hold <kbd>Shift</kbd>+<kbd>Space</kbd>, move to a tool, let go | Runs the tool |
| Tap <kbd>Shift</kbd>+<kbd>Space</kbd> quickly | Keeps the wheel open in click mode |
| Press <kbd>Shift</kbd>+<kbd>Space</kbd> again, <kbd>Esc</kbd>, right-click, or click outside | Closes the wheel |
| Hold <kbd>Shift</kbd>+<kbd>Space</kbd> with nothing selected → **Settings** | Opens the Wursi settings panel |

## Settings (Interactive Wheel Studio)

Open them from **Window → Extensions → Wursi** (or via the **Settings** slice when nothing is selected).

<p align="center">
  <img src="docs/panel.png" width="500" alt="Wursi Interactive Wheel Studio showing the clickable wheel and selected slice inspector">
  <img src="docs/prefs.png" width="240" alt="Wursi Prefs tab with circular center image cropper and animation controls">
</p>

- **Wheel view (click-to-edit):** Click any slice directly on the wheel to fan out its outer petals and edit it in the inspector—rename, toggle on/off, rotate `◀ CCW` / `CW ▶`, drag tools to reorder, or click `+` to add a group, direct tool, custom ease curve, or Kease folder via the searchable picker.
- **List view:** Overview of every slice (including hidden ones) with drag-and-drop to reorder groups or move tools between groups.
- **Prefs view:** Customize your **Center image** (drag-to-pan + zoom cropper supporting PNG, JPG, WebP, and animated GIFs), **Animation speed**, **Bounce amount**, **Staggered entrance**, **Hotkey**, **Wheel scale**, **Hold threshold**, and **Accent color**. Animation, scale, hold time, accent, and center image apply immediately on the next <kbd>Shift</kbd>+<kbd>Space</kbd>; hotkey changes apply after restarting After Effects.

All preferences are stored in `wursi.ini` next to the plugin (`Support Files\Plug-ins\Wursi`):

| Key | Default | Description |
|---|---|---|
| `hotkey` | `Shift+Space` | Ctrl, Shift or Alt plus Space, Tab, Tilde, A–Z, 0–9 or F1–F24 |
| `holdMs` | `250` | Release past this duration to close; quicker tap stays in click mode |
| `scale` | `0.7` | Size multiplier on top of Windows display scaling |
| `animSpeed` | `1.0` | Animation speed multiplier (`0` = instant/off, lower = slower) |
| `animBounce` | `1.55` | Spring bounce overshoot (`0` = smooth ease, higher = bouncier) |
| `animStagger` | `1` | `1` = clockwise staggered entrance, `0` = simultaneous |
| `accent` | from image (`#2680EB`) | `#RRGGBB` override |
| `debug` | `0` | `1` writes `%TEMP%\wursi.log` |

## Build from source

Needs Visual Studio 2022 (C++ build tools) and the [After Effects SDK](https://developer.adobe.com/after-effects/) unzipped into `sdk\`.

```
build.cmd        :: builds Wursi.aex and installs it (close After Effects first)
build.cmd demo   :: only overlay_demo.exe, which renders the wheel to a BMP (no SDK needed)
```

It installs into the newest After Effects under `Program Files`. If yours is somewhere else, run `setx AE_PLUGINS "D:\path\to\Adobe After Effects 2024\Support Files\Plug-ins"` once and open a new terminal. The build also links `panel\` as a CEP extension. Unsigned panels need `PlayerDebugMode=1` under `HKCU\Software\Adobe\CSXS.11`; `install.cmd` sets it for you.

| Path | What |
|---|---|
| `native/Wursi.cpp` | AEGP plugin: reads the selection, runs actions through `wursi.jsx` |
| `native/Overlay.cpp` | The wheel: hooks, layered window, Direct2D drawing, animations |
| `native/Layout.h`, `native/Config.cpp` | Built-in wheels and the `layout.txt` reader |
| `wursi.jsx` | Every action (ExtendScript), normalized Copy/Paste Ease, one undo step per tool |
| `panel/` | Interactive Wheel Studio settings panel (CEP) |
| `test/selftest.jsx` | Run it in a new project via File → Scripts → Run Script File |

## License

[MIT](LICENSE). Icons are from [Lucide](https://lucide.dev); see [THIRD-PARTY-LICENSES.txt](THIRD-PARTY-LICENSES.txt).
