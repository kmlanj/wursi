<p align="center">
  <img src="logo.png" width="120" alt="Wursi logo: a pink stool">
</p>

<h1 align="center">Wursi</h1>

<p align="center">
  <b>A radial menu for After Effects that knows what you selected.</b><br>
  Hold <kbd>Shift</kbd>+<kbd>Space</kbd>, flick to a tool, let go.
</p>

<p align="center">
  <a href="https://github.com/kmlanj/wursi/releases/latest"><img src="https://img.shields.io/github/v/release/kmlanj/wursi?color=ff00f0&label=download" alt="Latest release"></a>
  <img src="https://img.shields.io/badge/After%20Effects-2024%2B-9999ff" alt="After Effects 2024 or later">
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-0078d4" alt="Windows 10 or 11">
</p>

<p align="center">
  <img src="docs/hero.gif" width="460" alt="The wheel opening over a layer, with the Arrange group unfolding its tools">
</p>

## Features

### It changes with your selection

Select a text layer and you get text tools; select keyframes and you get eases. There are wheels for layers, text, shapes, solids, precomps, cameras, keyframes, masks and effects. The middle names the wheel and the pill below says what's selected.

<p align="center"><img src="docs/contexts.png" width="620" alt="Four wheels: Text, Shape, Mask and Effect"></p>

### Groups unfold into tools

Point at a group and its tools open as an outer ring. Let go over a tool to run it. The pill shows what the tool does. A group with a single tool runs it straight away. Anchor opens as a 3×3 grid.

<p align="center">
  <img src="docs/ring.png" width="400" alt="The Operators group on the shape wheel, unfolded into Trim, Repeater, Round, Offset, Zig Zag and Wiggle">
  <img src="docs/anchor.png" width="360" alt="The Anchor group as a 3 by 3 grid">
</p>

### An ease wheel for keyframes

Select keyframes and every slice is an ease, drawn as its curve. Point at one and the middle shows the graph with its handles and a dot playing it. Hold, Copy, Paste and Loop sit on the same wheel.

<p align="center"><img src="docs/ease.png" width="420" alt="The ease wheel with In Med highlighted and its graph in the middle"></p>

### Your Kease presets

Wursi reads your Kease presets straight from Kease's own folder. Add a whole Kease folder as one group, or single presets as slices. Presets with overshoot or anticipation add the in-between keyframes for you.

<p align="center"><img src="docs/kease.png" width="420" alt="A group of Kease overshoot presets unfolded on the ease wheel"></p>

### Built not to get in your way

- **Flick filter:** moving fast across a slice on the way to another doesn't light it up or open it.
- **One undo per action:** every tool is a single <kbd>Ctrl</kbd>+<kbd>Z</kbd>.
- **Light:** the wheel is native C++ drawing on its own thread, at 2–7 ms a frame. After Effects only does any work when you open it.
- **Your picture in the middle:** <kbd>Ctrl</kbd>+right-click the middle of the wheel to pick a photo or GIF. The wheel takes its accent colour from it.

## Install

1. Download `Wursi-*.zip` from [Releases](https://github.com/kmlanj/wursi/releases/latest) and unzip it.
2. Close After Effects. Right-click `install.cmd` and choose **Run as administrator**.
   It finds the newest After Effects under `Program Files`. If yours is somewhere else, open a terminal in the folder and run `install.cmd "D:\path\to\Adobe After Effects 2024"`.
3. Start After Effects, open a comp and hold <kbd>Shift</kbd>+<kbd>Space</kbd>.

## Using it

| Do this | What happens |
|---|---|
| Hold <kbd>Shift</kbd>+<kbd>Space</kbd>, move to a tool, let go | Runs the tool |
| Tap <kbd>Shift</kbd>+<kbd>Space</kbd> quickly | The wheel stays open: click a tool |
| Click outside the wheel, or right-click | Closes it |
| <kbd>Ctrl</kbd>+right-click the middle | Choose the picture in the middle |

## Settings

Open them in After Effects from **Window → Extensions → Wursi**.

<p align="center">
  <img src="docs/panel.png" width="330" alt="The Wursi settings panel showing the shape wheel's groups and tools">
  <img src="docs/curve.png" width="250" alt="The ease curve editor with two handles">
</p>

1. Pick a wheel at the top, for example **Keyframes** or **Text layer**. The preview shows it as it will open.
2. Change it:
   - **Groups:** add with **+ Group**, rename by typing over the name, hide with the checkbox, delete with ✕, drag ⋮⋮ to reorder.
   - **Tools:** add with **+ Tool…** at the bottom of a group, rename, hide, delete, or drag ⋮⋮ to reorder them or move them to another group. <kbd>Alt</kbd>+<kbd>↑</kbd>/<kbd>↓</kbd> moves the focused row.
   - **Ease curves:** **+ Tool… → New ease curve…**, or ✎ on an ease, opens the editor. Drag the two handles, or type the numbers.
   - **Kease:** **+ Kease folder…** adds a whole folder as a group. Single presets are in **+ Tool…**.
3. Press **Save**. The wheel uses your changes the next time you open it, with no restart.

**Reset wheel** puts the shown wheel back to the built-in one, and **Revert** drops unsaved changes. Aim for 8 slices: up to 12 still works, and the panel warns you past that.

The hotkey, size and hold time are in `wursi.ini`, in the plugin folder (`Support Files\Plug-ins\Wursi`). Restart After Effects after editing it.

| Key | Default | |
|---|---|---|
| `hotkey` | `Shift+Space` | Ctrl, Shift or Alt plus Space, Tab, Tilde, A–Z, 0–9 or F1–F24 |
| `holdMs` | `250` | Let go on nothing after holding longer than this and the wheel closes. A quicker tap keeps it open. |
| `scale` | `0.7` | Size, on top of Windows display scaling |
| `accent` | from your picture | `#RRGGBB` to choose the colour yourself |
| `debug` | off | `1` writes `%TEMP%\wursi.log` |

## Build from source

Needs Visual Studio 2022 (C++ build tools) and the [After Effects SDK](https://developer.adobe.com/after-effects/) unzipped into `sdk\`.

```
build.cmd        :: builds Wursi.aex and installs it (close After Effects first)
build.cmd demo   :: only overlay_demo.exe, which renders the wheel to a BMP (no SDK needed)
```

Change the `AE_PLUGINS` line in `build.cmd` to your After Effects folder. The build also links `panel\` as a CEP extension. Unsigned panels need `PlayerDebugMode=1` under `HKCU\Software\Adobe\CSXS.11`; `install.cmd` sets it for you.

| Path | What |
|---|---|
| `native/Wursi.cpp` | AEGP plugin: reads the selection, runs actions through `wursi.jsx` |
| `native/Overlay.cpp` | The wheel: hooks, layered window, Direct2D drawing, animation |
| `native/Layout.h`, `native/Config.cpp` | Built-in wheels and the `layout.txt` reader |
| `wursi.jsx` | Every action (ExtendScript), each one undo step |
| `panel/` | The settings panel (CEP) |
| `test/selftest.jsx` | Run it in a new project via File → Scripts → Run Script File |
