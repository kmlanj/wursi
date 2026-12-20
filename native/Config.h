// The wheels as the user arranged them: layout.txt next to the plugin (written by the AE Wheel settings panel, or by
// hand), else the built-in layout from Layout.h. Also writes catalog.txt (every tool, for the panel) and
// layout.default.txt (the built-in layout in the same format) so the panel can offer and restore them.
#pragma once
#define NOMINMAX
#include <windows.h>
#include <string>
#include <vector>
#include "Layout.h"

namespace config {
// (Re)load from dir if layout.txt changed since the last load (or on the first call). Returns true if it reloaded:
// pointers from an earlier WheelFor() are then invalid.
bool Load(const std::wstring& dir);
const Wheel& WheelFor(int ctx);
// A unit cubic-Bezier ease tool: "curve:x1,y1,x2,y2" (value over time, from (0,0) to (1,1)).
bool ParseCurve(const char* id, float& x1, float& y1, float& x2, float& y2);

// An ease as keyframes on unit time/value, like a Kease preset: AE's eases, speed in value per unit time.
// "curve:..." is two keys; "kease:<folder>/<name>" is %APPDATA%\Kease\Presets\<folder>\<name>.kease (any number of
// keys, values may over/undershoot); "linear" and "hold" are two keys of that interpolation.
struct Key { float t, v, inInf, inSpeed, outInf, outSpeed; int inType, outType; };  // types: 0 bezier 1 linear 2 hold
bool CurveOf(const char* id, std::vector<Key>& keys);
std::wstring KeasePresets();  // Kease's preset folder in %APPDATA%, with a trailing backslash
}  // namespace config
