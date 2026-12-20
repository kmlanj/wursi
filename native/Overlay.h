// Radial wheel popup: a layered, per-pixel-alpha Direct2D window that runs on its own thread.
// The thread watches the hotkey (only while After Effects is the active app), shows the wheel at the cursor,
// tracks the pointer and calls `fire` with the chosen action id. It never touches AE APIs itself.
#pragma once
#include <windows.h>

namespace overlay {
struct Config {
  UINT vk;
  bool ctrl, shift, alt;
  DWORD holdMs;  // released on nothing after holding longer than this = close; quicker tap = click mode
  float scale;   // size multiplier on top of display scaling
};
typedef void (*FireFn)(const char* actionId);  // called on the overlay thread; ids are static strings
typedef void (*LogFn)(const char* fmt, ...);
typedef void (*WantContextFn)();  // overlay thread asks AE (via the idle hook) for a fresh SetContext now

void Start(HINSTANCE inst, const Config& cfg, FireFn fire, LogFn log, WantContextFn wantContext);
// What is selected (Layout.h Ctx), the hub's name for it ("Text", "Mixed") and a detail line ("2 text layers").
// Called from AE's thread whenever it changes; an open wheel that hasn't been browsed yet switches to it.
void SetContext(int ctx, const wchar_t* name, const wchar_t* detail);
void SetMainWindow(HWND aeMain);  // lets the overlay skip opening while an AE modal dialog is up
void Stop();
}
