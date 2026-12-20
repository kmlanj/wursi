# Wursi

A radial menu for After Effects 2024+ (Windows). Hold **Shift+Space**, flick to a tool, release.

- **Context-aware:** the wheel changes with what's selected: text, shape, solid, precomp, camera, keyframes, masks or effects.
- **Ease wheel:** with keyframes selected, pick an ease from its curve. The hub previews the curve, and your Kease presets work too.
- **Fast:** the wheel is native C++ and Direct2D, drawn on its own thread. Frames take 2–7 ms.
- **Flick filter:** moving fast across a slice doesn't light it, so you don't fire what you passed on the way.
- **Your picture in the hub:** Ctrl+right-click the hub to set a picture; the wheel's accent colour comes from it.
- **Customizable:** in Window > Extensions > Wursi you can add, remove, rename, hide and reorder groups and tools, and edit ease curves.

## Install

1. Download `Wursi-*.zip` from [Releases](https://github.com/kmlanj/wursi/releases) and unzip it.
2. Close After Effects, then right-click `install.cmd` > **Run as administrator**. It finds the newest After Effects under Program Files. For another folder, run `install.cmd "D:\path\to\Adobe After Effects 2024"`.
3. Start After Effects and hold **Shift+Space** over a comp. Settings are in Window > Extensions > Wursi.

Needs Windows 10 or 11 and After Effects 2024 or later.

## Build

Needs Visual Studio 2022 (C++ build tools) and the [After Effects SDK](https://developer.adobe.com/after-effects/) unzipped into `sdk\`.

```
build.cmd        :: builds Wursi.aex and installs it (close After Effects first)
build.cmd demo   :: only overlay_demo.exe, which renders the wheel to a BMP (no SDK needed)
```

`build.cmd` installs into the path in its `AE_PLUGINS` line: edit it to match your After Effects folder. It also links `panel\` as a CEP extension. Unsigned panels need `PlayerDebugMode=1` under `HKCU\Software\Adobe\CSXS.11`.

## Files

| Path | What |
|---|---|
| `native/Wursi.cpp` | AEGP plugin: reads the selection, runs actions through `wursi.jsx` |
| `native/Overlay.cpp` | The wheel: hooks, layered window, Direct2D drawing, animation |
| `native/Layout.h`, `native/Config.cpp` | Built-in wheels and the `layout.txt` reader |
| `wursi.jsx` | Every action (ExtendScript), each one undo step |
| `panel/` | Settings panel (CEP) |
| `wursi.ini` | Hotkey, hold time, scale |
| `test/selftest.jsx` | Run it in After Effects (File > Scripts > Run Script File) |
