// Radial wheel popup on its own thread. The thread polls the hotkey, cursor and mouse buttons (~100 Hz, a few Win32
// calls each), so the wheel opens and tracks instantly even while AE's UI thread is busy. Which wheel shows depends
// on what is selected in AE (SetContext, from the idle hook). It draws while something animates (opening, hover fades,
// a slice's tools unfolding into the outer ring) or changes, plus each frame of an animated GIF hub picture.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellscalingapi.h>
#include <shlwapi.h>
#include <d2d1_3.h>
#include <dwrite.h>
#include <wincodec.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>
#include "Overlay.h"
#include "Config.h"

LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

using Microsoft::WRL::ComPtr;
using namespace D2D1;

namespace {
// Logical px (scaled by monitor DPI x ini scale).
const float PI = 3.14159265f;
const float R_BORDER = 224, R_OUT = 214, R_IN = 94, SLICE_LIFT = 5.5f;
const float R_HUB = 76, R_HUBRING = 78.5f, HUBRING_W = 1.4f, SEP_W = 7.0f, R_CONTENT = 154;
const float SLICE_CR = 11.0f, SUB_CR = 9.0f;
// Outer ring: a slice's tools unfold just outside it, one rounded petal per tool, SUB_ANG wide, centred on the slice.
const float R_SUB_IN = 232, R_SUB_OUT = 316, SUB_ANG = 19 * PI / 180, SUB_GAP = 6.5f, SUB_LIFT = 3.5f;
const float GRID_DIST = 352, PANEL = 226, TILE = 60, GAP = 7;
const float PILL_Y = R_BORDER + 32, PILL_H = 32, PILL_MAXW = 380;
// Animation lengths, ms (divided by wursi.ini animSpeed; 0 = instant).
const float T_ASK = 60;  // ms the wheel waits for AE to say what's selected before opening anyway
const float T_HUB_IN = 175, T_SLICE_IN = 215, T_OPEN_STAGGER_MAX = 24, T_OPEN_SPREAD = 150;
const float T_HOVER = 115, T_SUB = 165, T_SUB_STAGGER = 22;
// Flick filter: faster than this (logical px/ms) a newly crossed slice waits FLICK_DWELL ms before it lights.
const float FLICK_SPEED = 1.0f, FLICK_DWELL = 70;

const UINT32 C_HUB = 0x0A0A0E, C_TEXT = 0xEFEFF5, C_MUTED = 0xAAAAB8;
UINT32 C_SLICE_TOP = 0x16161C, C_SLICE_BOT = 0x0C0C10, C_SUB_TOP = 0x191920, C_SUB_BOT = 0x0E0E13;
// Accent (default: Adobe Spectrum Dark UI blue #2680EB) and its glass shades; SetAccent() derives them from the hub picture.
UINT32 C_ACTIVE = 0x2680EB, C_ACTIVE_BRIGHT = 0x67A6F1, C_ACTIVE_TOP = 0x20579B, C_ACTIVE_BOT = 0x163965;
UINT32 C_HUBRING = 0x72ACF2, C_PANEL = 0x0E0E13, C_PANELLINE = 0x184F92, C_DARK = 0x0A0A0A;
bool DARK_ON_ACTIVE = true;
const float LOGO_BOX = 108;  // logical px the hub logo fits into (inside the hub ring)


// Geometry & cached text layouts for the shown wheel, built once when it changes (zero per-frame text shaping).
struct SliceGeo {
  ComPtr<ID2D1PathGeometry> wedge;
  ComPtr<IDWriteTextLayout> label;
  float labelHalf = 0;
  std::vector<ComPtr<ID2D1PathGeometry>> sub;
  std::vector<ComPtr<IDWriteTextLayout>> subLabel;
};

struct State {
  HWND hwnd = nullptr;
  HINSTANCE inst = nullptr;
  overlay::FireFn fire = nullptr;
  overlay::LogFn log = nullptr;
  overlay::Config cfg{};
  HANDLE thread = nullptr;
  std::atomic<bool> quit{false};
  std::atomic<HWND> aeMain{nullptr};
  // Low-level hooks run on this thread while it pumps messages; they only set these flags for Tick().
  HHOOK kbHook = nullptr, mouseHook = nullptr;  // mouse hook only while the wheel is open
  bool down = false, closeDown = false;         // a hotkey press the wheel owns (its key events are swallowed)
  DWORD downTick = 0;
  bool wantOpen = false, wantRelease = false, wantClose = false, wantClick = false;
  POINT cursor{}, clickPt{};
  // Hot-reloaded animation & ini state (from wursi.ini on Open(), zero restart needed).
  float animSpeed = 1.0f;   // 0 = instant/off, 0.5 = slow, 1.0 = default, 2.0 = snappy
  float animBounce = 1.55f; // 0 = smooth no overshoot, 1.55 = default subtle bounce, 2.6 = bouncy
  bool animStagger = true;  // true = clockwise cascade, false = simultaneous
  FILETIME iniTime{}, picTime{};
  bool iniLoaded = false;
  ComPtr<ID2D1Factory> d2d;
  ComPtr<IDWriteFactory> dw;
  ComPtr<IDWriteTextFormat> fSlice, fHub, fBub, fPill;
  ComPtr<IDWriteInlineObject> ellipsis;
  ComPtr<ID2D1DCRenderTarget> rt;
  ID2D1RenderTarget* cur = nullptr;  // what the draw helpers draw on: rt, or `base` while it is rebuilt
  // The wheel at rest (border, slices, rims, labels, hub picture), drawn once per wheel/scale/accent and copied
  // under each frame, so a frame only draws what moves. Icons are rasterised once per size the same way.
  ComPtr<ID2D1BitmapRenderTarget> base;
  bool baseOk = false;
  struct IconBmp { const char* src; bool dark; int px; ComPtr<ID2D1Bitmap> bmp; };
  std::vector<IconBmp> icons;
  ComPtr<ID2D1DeviceContext5> dc5;  // SVG icons; null -> icons skipped
  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<ID2D1Bitmap> logo;     // logo.png next to the plugin; null -> "Wursi" text
  // The user's own hub picture (wursi.ini picture=), shown instead of the logo: one bitmap, or an animated GIF's frames.
  std::vector<ComPtr<ID2D1Bitmap>> frames;
  std::vector<UINT> delays;  // ms each frame shows
  size_t frame = 0;
  DWORD frameTick = 0;
  std::wstring dir;            // plugin folder (or overlay_demo.exe's folder)
  ComPtr<IWICImagingFactory> wic;
  HDC memDC = nullptr;
  HBITMAP dib = nullptr;
  HGDIOBJ oldBmp = nullptr;
  void* bits = nullptr;
  int w = 0, h = 0;
  POINT pos{};                  // window top-left, screen px
  RECT work{};                  // current monitor work area, screen px (for edge clamping)
  float k = 1, cx = 0, cy = 0;  // scale, wheel centre in window px
  float minX = 0, minY = 0, maxX = 0, maxY = 0;  // logical bounds around the centre
  int slice = -1, item = -1;
  bool open = false;
  bool asked = false;  // hotkey down, waiting for AE's answer (T_ASK at most) before opening
  LONG askSeq = 0;
  double askedAt = 0;
  // Selection context: AE's thread writes `shared` (under `lock`); the overlay copies it when opening.
  SRWLOCK lock = SRWLOCK_INIT;
  struct Ctx { int ctx = CTX_NONE; wchar_t name[32] = L"Nothing"; wchar_t detail[64] = L"Nothing selected"; LONG seq = 0; };
  Ctx shared, ctx;
  overlay::WantContextFn wantContext = nullptr;
  const Wheel* wheel = &kWheels[CTX_NONE];  // the shown one: config::WheelFor(context)
  std::vector<SliceGeo> geo;
  // Reusable glass material brushes & round stroke style (built once per accent/wheel, zero per-frame allocations).
  ComPtr<ID2D1LinearGradientBrush> restFillBrush, subFillBrush, activeFillBrush, bevelBrush;
  ComPtr<ID2D1RadialGradientBrush> hubVigBrush, wheelShadowBrush, hubShadowBrush;
  ComPtr<ID2D1StrokeStyle> roundCap;
  bool browsed = false;                        // a slice was hovered since opening: don't swap wheels under the pointer
  // Animation clocks (ms, Now()): opening, and when the current slice's tools started unfolding.
  double openAt = 0, subAt = 0, itemAt = 0, lastAnim = 0;  // itemAt: when the hovered tool changed
  std::vector<float> level;  // per slice: 0 rest .. 1 hovered, eased toward the target each frame
  float ptrAngle = -PI / 2, ptrAlpha = 0;  // hub directional indicator arc tracking the hovered slice
  // Flick filter: a fast pointer that crosses a slice it isn't aiming for doesn't light it. A new slice is taken once
  // the pointer slows down or has stayed on it for a moment (a release or click always takes where it is).
  int pending = -1;
  double pendingAt = 0, moveAt = 0;
  POINT movePt{};
  float speed = 0;  // logical px per ms, smoothed
  bool animating = false;
} S;

double Now() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q; }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart * 1000.0 / f.QuadPart;
}
float Clamp01(float t) { return t < 0 ? 0 : t > 1 ? 1 : t; }
float EaseOut(float t) { t = 1 - Clamp01(t); return 1 - t * t * t; }
float EaseOutBack(float t, float s = 1.55f) {
  t = Clamp01(t) - 1.f;
  return 1.f + t * t * ((s + 1.f) * t + s);
}
float Dur(float base) { return S.animSpeed <= 0.05f ? 0.f : base / S.animSpeed; }
float Bounce(float t, float scale = 1.f) {
  return S.animBounce <= 0.01f ? EaseOut(t) : EaseOutBack(t, S.animBounce * scale);
}
float OpenStagger(int n) {
  if (!S.animStagger || n <= 1 || S.animSpeed <= 0.05f) return 0.f;
  return std::min(T_OPEN_STAGGER_MAX, T_OPEN_SPREAD / (n - 1)) / S.animSpeed;
}
float OpenTotalMs(int n) {
  if (S.animSpeed <= 0.05f) return 0.f;
  return std::max(Dur(T_HUB_IN), Dur(T_SLICE_IN) + std::max(0, n - 1) * OpenStagger(n));
}

float SliceAng(const Wheel* w) { return 2 * PI / w->count; }
float SliceAngle(const Wheel* w, int i) { return -PI / 2 + i * SliceAng(w); }
float SliceAngle(int i) { return SliceAngle(S.wheel, i); }
D2D1_POINT_2F Polar(float r, float a) { return Point2F(r * cosf(a), r * sinf(a)); }

// Tools of slice s in the outer ring: each SubStep wide (narrower when many must fit round), tool j's centre angle.
float SubStep(const Wheel* w, int s) { return std::min(SUB_ANG, 1.9f * PI / std::max(1, w->slices[s].count)); }
float SubStep(int s) { return SubStep(S.wheel, s); }
float SubAngle(const Wheel* w, int s, int j) {
  return SliceAngle(w, s) + (j - (w->slices[s].count - 1) / 2.0f) * SubStep(w, s);
}
float SubAngle(int s, int j) { return SubAngle(S.wheel, s, j); }
D2D1_POINT_2F RawPanelCenter(const Wheel* w, int s) { return Polar(GRID_DIST, SliceAngle(w, s)); }
// Safety clamp inside the monitor work area when an ultra-small display or huge scale can't fit full wheel bounds.
D2D1_POINT_2F PanelCenter(const Wheel* w, int s) {
  D2D1_POINT_2F c = RawPanelCenter(w, s);
  if (S.work.right > S.work.left && S.k > 0) {
    float wx = S.pos.x + S.cx, wy = S.pos.y + S.cy, half = PANEL / 2 + 12;
    float loX = (S.work.left - wx) / S.k + half, hiX = (S.work.right - wx) / S.k - half;
    float loY = (S.work.top - wy) / S.k + half, hiY = (S.work.bottom - wy) / S.k - half;
    if (loX <= hiX) c.x = std::max(loX, std::min(hiX, c.x));
    if (loY <= hiY) c.y = std::max(loY, std::min(hiY, c.y));
  }
  return c;
}
D2D1_POINT_2F TileCenter(int s, int j) {
  D2D1_POINT_2F c = PanelCenter(S.wheel, s);
  return Point2F(c.x + (j % 3 - 1) * (TILE + GAP), c.y + (j / 3 - 1) * (TILE + GAP));
}

int SliceAt(float a) {
  int n = S.wheel->count;
  int i = (int)floorf((a - SliceAngle(0) + SliceAng(S.wheel) / 2) / SliceAng(S.wheel) + 0.0001f);
  return ((i % n) + n) % n;
}

float Wrap(float a) { return a - 2 * PI * floorf((a + PI) / (2 * PI)); }  // to [-PI, PI)

// Tool under (x,y) (logical, outside the main ring) for slice s: strictly inside its tile or outer-ring petal.
int ItemAt(int s, float x, float y) {
  const Slice& sl = S.wheel->slices[s];
  if (sl.grid) {
    for (int j = 0; j < sl.count; j++) {
      D2D1_POINT_2F c = TileCenter(s, j);
      if (fabsf(x - c.x) <= TILE / 2 && fabsf(y - c.y) <= TILE / 2) return j;
    }
    return -1;
  }
  float d = hypotf(x, y);
  if (d < R_SUB_IN - 3 || d > R_SUB_OUT + SUB_LIFT + 2) return -1;
  float rel = Wrap(atan2f(y, x) - SliceAngle(s)), step = SubStep(s);
  float halfSpan = sl.count * step / 2.0f;
  if (fabsf(rel) > halfSpan) return -1;
  int j = (int)floorf((rel + halfSpan) / step);
  return j >= 0 && j < sl.count ? j : -1;
}

// Logical bounds around the centre for one specific wheel (main ring, its outer petals, any anchor panel, pill).
void WheelBounds(const Wheel* w, float& mnX, float& mnY, float& mxX, float& mxY) {
  float r = R_OUT + 24;
  mnX = mnY = -r;
  mxX = mxY = r;
  auto growPt = [&](D2D1_POINT_2F p, float pad) {
    mnX = std::min(mnX, p.x - pad); mxX = std::max(mxX, p.x + pad);
    mnY = std::min(mnY, p.y - pad); mxY = std::max(mxY, p.y + pad);
  };
  bool anyDown = false;
  for (int s = 0; s < w->count; s++) {
    const Slice& sl = w->slices[s];
    if (sl.grid) {
      D2D1_POINT_2F c = RawPanelCenter(w, s);
      growPt(c, PANEL / 2 + 16);
      if (c.y > 0) anyDown = true;
    } else if (sl.count > 0) {
      float h = SubStep(w, s) / 2;
      for (int j = 0; j < sl.count; j++) {
        float a = SubAngle(w, s, j);
        growPt(Polar(R_SUB_OUT + SUB_LIFT + 8, a), 14);
        growPt(Polar(R_SUB_OUT + SUB_LIFT + 8, a - h), 10);
        growPt(Polar(R_SUB_OUT + SUB_LIFT + 8, a + h), 10);
        if (sinf(a) > 0.45f) anyDown = true;
      }
    }
  }
  mxY = std::max(mxY, PILL_Y + PILL_H / 2 + 12);
  if (anyDown) mnY = std::min(mnY, -PILL_Y - PILL_H / 2 - 12);
}

// Logical bounds around the centre that fit every wheel's outer ring, anchor panels, shadows and the hint pill.
void ComputeBounds() {
  float r = R_SUB_OUT + 22;
  S.minX = S.minY = -r;
  S.maxX = S.maxY = r;
  for (int c = 0; c < CTX_COUNT; c++) {
    float x0, y0, x1, y1;
    WheelBounds(&config::WheelFor(c), x0, y0, x1, y1);
    S.minX = std::min(S.minX, x0); S.maxX = std::max(S.maxX, x1);
    S.minY = std::min(S.minY, y0); S.maxY = std::max(S.maxY, y1);
  }
  S.minX = std::min(S.minX, -PILL_MAXW / 2 - 14), S.maxX = std::max(S.maxX, PILL_MAXW / 2 + 14);
  S.minY = std::min(S.minY, -PILL_Y - PILL_H - 12), S.maxY = std::max(S.maxY, PILL_Y + PILL_H + 16);
}

ComPtr<IDWriteTextFormat> Font(float size, bool trim, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_SEMI_BOLD) {
  ComPtr<IDWriteTextFormat> f;
  S.dw->CreateTextFormat(L"Inter", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                         DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
  f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  if (trim) {
    if (!S.ellipsis) S.dw->CreateEllipsisTrimmingSign(f.Get(), &S.ellipsis);
    DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    f->SetTrimming(&t, S.ellipsis.Get());
  }
  return f;
}

std::wstring ModuleDir() {
  HMODULE mod = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&ModuleDir), &mod);
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(mod, path, MAX_PATH);
  std::wstring dir(path);
  return dir.erase(dir.find_last_of(L"\\/") + 1);
}

// ---------- hub picture ----------
IWICImagingFactory* Wic() {
  if (!S.wic) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&S.wic));
  return S.wic.Get();
}

UINT Meta(IWICMetadataQueryReader* q, const wchar_t* name) {
  PROPVARIANT v;
  PropVariantInit(&v);
  UINT r = 0;
  if (q && SUCCEEDED(q->GetMetadataByName(name, &v))) r = v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI1 ? v.bVal : 0;
  PropVariantClear(&v);
  return r;
}

// Calls each(canvas, delayMs, index, count) for every frame of an animated GIF, composited onto its full canvas the
// way browsers do (frame offsets, transparency, disposal); stops when each returns false. False if not an animated GIF.
template <class F> bool ForEachGifFrame(const std::wstring& file, F each) {
  IWICImagingFactory* wic = Wic();
  ComPtr<IWICBitmapDecoder> dec;
  ComPtr<IWICMetadataQueryReader> gq;
  GUID fmt{};
  UINT n = 0;
  if (!wic ||
      FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
      FAILED(dec->GetContainerFormat(&fmt)) || fmt != GUID_ContainerFormatGif || FAILED(dec->GetFrameCount(&n)) || n < 2)
    return false;
  dec->GetMetadataQueryReader(&gq);
  UINT W = Meta(gq.Get(), L"/logscrdesc/Width"), H = Meta(gq.Get(), L"/logscrdesc/Height");
  std::vector<UINT32> canvas, saved;
  for (UINT i = 0; i < n; i++) {
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICMetadataQueryReader> q;
    ComPtr<IWICFormatConverter> conv;
    ComPtr<IWICBitmap> bmp;
    UINT fw = 0, fh = 0;
    if (FAILED(dec->GetFrame(i, &fr))) break;
    fr->GetSize(&fw, &fh);
    if (!W || !H) W = fw, H = fh;  // no canvas size in the file: use the first frame's
    if (canvas.empty()) canvas.assign((size_t)W * H, 0);
    fr->GetMetadataQueryReader(&q);
    UINT left = Meta(q.Get(), L"/imgdesc/Left"), top = Meta(q.Get(), L"/imgdesc/Top");
    UINT disposal = Meta(q.Get(), L"/grctlext/Disposal"), delay = Meta(q.Get(), L"/grctlext/Delay") * 10;
    std::vector<UINT32> px((size_t)fw * fh);
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)) ||
        FAILED(conv->CopyPixels(nullptr, fw * 4, (UINT)px.size() * 4, reinterpret_cast<BYTE*>(px.data()))))
      break;
    if (disposal == 3) saved = canvas;  // "restore previous" after this frame
    for (UINT y = 0; y < fh && top + y < H; y++)
      for (UINT x = 0; x < fw && left + x < W; x++)
        if (UINT32 p = px[(size_t)y * fw + x]; p >> 24) canvas[(size_t)(top + y) * W + left + x] = p;
    if (FAILED(wic->CreateBitmapFromMemory(W, H, GUID_WICPixelFormat32bppPBGRA, W * 4, (UINT)canvas.size() * 4,
                                           reinterpret_cast<BYTE*>(canvas.data()), &bmp)) ||
        !each(bmp.Get(), delay <= 10 ? 100 : delay, i, n))  // 0-10 ms plays as 100 ms, like browsers
      break;
    if (disposal == 2 && left < W)  // "restore to background" = clear this frame's area
      for (UINT y = top; y < std::min(H, top + fh); y++) std::fill_n(&canvas[(size_t)y * W + left], std::min(fw, W - left), 0u);
    else if (disposal == 3) canvas.swap(saved);
  }
  return true;
}

// Any image WIC can decode (PNG, JPEG, WebP, GIF, BMP, TIFF, ICO, JPEG XR; HEIC/AVIF/JPEG XL/RAW with Windows'
// codecs) as a 32bpp PBGRA bitmap in memory, upright per its EXIF orientation, longer side at most maxSide px.
// An animated GIF gives its first frame.
ComPtr<IWICBitmap> DecodeImage(const std::wstring& file, UINT maxSide) {
  ComPtr<IWICBitmap> out;
  IWICImagingFactory* wic = Wic();
  ComPtr<IWICBitmapDecoder> dec;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!wic ||
      FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
      FAILED(dec->GetFrame(0, &frame)))
    return out;
  ComPtr<IWICBitmapSource> src = frame;
  ComPtr<IWICBitmap> first;  // on the GIF's full canvas, so the editor's crop lines up with every frame
  if (ForEachGifFrame(file, [&](IWICBitmap* b, UINT, UINT, UINT) { first = b; return false; }) && first) src = first;
  UINT w = 0, h = 0;
  src->GetSize(&w, &h);
  if (std::max(w, h) > maxSide) {
    float f = (float)maxSide / std::max(w, h);
    ComPtr<IWICBitmapScaler> sc;
    if (SUCCEEDED(wic->CreateBitmapScaler(&sc)) &&
        SUCCEEDED(sc->Initialize(src.Get(), std::max(1u, (UINT)(w * f)), std::max(1u, (UINT)(h * f)),
                                 WICBitmapInterpolationModeFant)))
      src = sc;
  }
  // EXIF orientation 2..8 (phone photos) -> flip/rotate so the picture shows upright.
  static const WICBitmapTransformOptions kOrient[9] = {
      WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal,
      WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
      (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
      WICBitmapTransformRotate90,
      (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
      WICBitmapTransformRotate270};
  ComPtr<IWICMetadataQueryReader> meta;
  PROPVARIANT v;
  PropVariantInit(&v);
  UINT orient = 1;
  if (SUCCEEDED(frame->GetMetadataQueryReader(&meta)) &&
      (SUCCEEDED(meta->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) ||
       SUCCEEDED(meta->GetMetadataByName(L"/ifd/{ushort=274}", &v))) &&
      v.vt == VT_UI2)
    orient = v.uiVal;
  PropVariantClear(&v);
  if (orient >= 2 && orient <= 8) {
    ComPtr<IWICBitmapFlipRotator> rot;
    if (SUCCEEDED(wic->CreateBitmapFlipRotator(&rot)) && SUCCEEDED(rot->Initialize(src.Get(), kOrient[orient])))
      src = rot;
  }
  ComPtr<IWICFormatConverter> conv;
  if (SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
      SUCCEEDED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                 WICBitmapPaletteTypeMedianCut)))
    wic->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, &out);
  return out;
}

ComPtr<ID2D1Bitmap> ToD2D(ID2D1RenderTarget* rt, IWICBitmapSource* src) {
  ComPtr<ID2D1Bitmap> b;
  if (src) rt->CreateBitmapFromWicBitmap(src, nullptr, &b);
  return b;
}

UINT32 Shade(UINT32 c, float f) {
  auto ch = [&](int s) { return (UINT32)std::min(255.f, ((c >> s) & 0xFF) * f) << s; };
  return ch(16) | ch(8) | ch(0);
}

UINT32 Mix(UINT32 a, UINT32 b, float t) {
  auto ch = [&](int s) { return (UINT32)(((a >> s) & 0xFF) * (1 - t) + ((b >> s) & 0xFF) * t) << s; };
  return ch(16) | ch(8) | ch(0);
}

// The accent and its deep obsidian glass shades; high contrast over AE's gray timeline and dark comps alike.
void SetAccent(UINT32 a) {
  C_ACTIVE = a;
  float lum = (0.2126f * ((a >> 16) & 0xFF) + 0.7152f * ((a >> 8) & 0xFF) + 0.0722f * (a & 0xFF)) / 255;
  UINT32 tint = lum > 0.62f ? Shade(a, 0.70f) : a;  // keep active glass high-contrast with white ink on bright accents
  C_ACTIVE_BRIGHT = Mix(a, 0xFFFFFF, 0.30f);
  C_ACTIVE_TOP = Mix(0x191822, tint, 0.60f);
  C_ACTIVE_BOT = Mix(0x0D0D13, tint, 0.38f);
  C_HUBRING = Mix(0xFFFFFF, a, 0.65f);
  C_PANELLINE = Shade(a, 0.62f);
  C_PANEL = Mix(0x0E0E13, a, 0.03f);
  C_SLICE_TOP = Mix(0x16161C, a, 0.03f);
  C_SLICE_BOT = Mix(0x0C0C10, a, 0.02f);
  C_SUB_TOP = Mix(0x191920, a, 0.04f);
  C_SUB_BOT = Mix(0x0E0E13, a, 0.03f);
  S.restFillBrush.Reset();
  S.subFillBrush.Reset();
  S.activeFillBrush.Reset();
  S.bevelBrush.Reset();
  S.baseOk = false;
  DARK_ON_ACTIVE = lum > 0.42f;
  C_DARK = DARK_ON_ACTIVE ? 0x0A0A0A : 0xFFFFFF;
}

// Most vivid dominant colour inside the picture's circle, at full brightness; silver for grey pictures.
UINT32 AccentOf(IWICBitmap* bmp) {
  UINT w = 0, h = 0;
  bmp->GetSize(&w, &h);
  std::vector<BYTE> px((size_t)w * h * 4);
  WICRect all{0, 0, (INT)w, (INT)h};
  if (FAILED(bmp->CopyPixels(&all, w * 4, (UINT)px.size(), px.data()))) return 0x2680EB;
  float wt[36] = {}, rs[36] = {}, gs[36] = {}, bs[36] = {};
  float r0 = std::min(w, h) / 2.f;
  for (UINT y = 0; y < h; y += 2) {
    for (UINT x = 0; x < w; x += 2) {
      float dx = x - w / 2.f, dy = y - h / 2.f;
      if (dx * dx + dy * dy > r0 * r0) continue;
      const BYTE* p = &px[((size_t)y * w + x) * 4];
      if (p[3] < 128) continue;
      float b = p[0] / 255.f, g = p[1] / 255.f, r = p[2] / 255.f;
      float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b)), sat = mx > 0 ? (mx - mn) / mx : 0;
      if (sat < 0.25f || mx < 0.2f) continue;
      float hue = mx == r ? fmodf((g - b) / (mx - mn) + 6, 6) : mx == g ? (b - r) / (mx - mn) + 2 : (r - g) / (mx - mn) + 4;
      int k = (int)(hue * 6) % 36;
      float s = sat * sat * mx;  // favour vivid pixels
      wt[k] += s; rs[k] += r * s; gs[k] += g * s; bs[k] += b * s;
    }
  }
  int best = -1;
  float bestScore = 0, total = 0;
  for (int k = 0; k < 36; k++) {
    total += wt[k];
    float score = wt[k] + 0.5f * (wt[(k + 35) % 36] + wt[(k + 1) % 36]);
    if (score > bestScore) bestScore = score, best = k;
  }
  if (best < 0 || total < 1) return 0xD8D8DE;
  float r = rs[best] / wt[best], g = gs[best] / wt[best], b = bs[best] / wt[best];
  float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
  float sat = std::max(0.6f, (mx - mn) / mx);  // push to a vivid, full-brightness version of that hue
  auto ch = [&](float c) { return (UINT32)lroundf(255 * (1 - sat * (mx - c) / (mx - mn + 1e-6f))); };
  return ch(r) << 16 | ch(g) << 8 | ch(b);
}

void LoadLogo() { S.logo = ToD2D(S.rt.Get(), DecodeImage(S.dir + L"logo.png", 512).Get()); }

std::wstring IniPath() { return S.dir + L"wursi.ini"; }

std::wstring IniGet(const wchar_t* key) {
  wchar_t v[MAX_PATH] = L"";
  GetPrivateProfileStringW(L"wheel", key, L"", v, MAX_PATH, IniPath().c_str());
  return v;
}


// The square a crop (zoom, centre as a fraction of the size) covers in a w x h picture.
WICRect CropRect(UINT w, UINT h, float zoom, float nx, float ny) {
  INT s = std::max(1, (INT)lroundf(std::min(w, h) / zoom));
  INT x = (INT)lroundf(nx * w - s / 2.f), y = (INT)lroundf(ny * h - s / 2.f);
  return {std::max(0, std::min(x, (INT)w - s)), std::max(0, std::min(y, (INT)h - s)), s, s};
}

// An animated GIF source: each frame cropped like picture.png and shrunk to the hub's size on screen (~50 KB a
// frame at scale 0.7). Past the RAM budget frames are dropped evenly and their time goes to the kept ones.
void LoadAnimation(const std::wstring& file, const std::wstring& crop) {
  float zoom = 1, nx = 0.5f, ny = 0.5f;
  swscanf_s(crop.c_str(), L"%f,%f,%f", &zoom, &nx, &ny);
  // ponytail: sized for the system DPI; on a monitor with another DPI the hub brush resamples it.
  UINT side = (UINT)ceilf(2 * R_HUB * S.cfg.scale * GetDpiForSystem() / 96);
  const size_t kBudget = 16 << 20;  // bytes of frames
  IWICImagingFactory* wic = Wic();
  UINT step = 1;
  ForEachGifFrame(file, [&](IWICBitmap* canvas, UINT delay, UINT i, UINT n) {
    if (i == 0) step = (UINT)std::max<size_t>(1, ((size_t)n * side * side * 4 + kBudget - 1) / kBudget);
    if (i % step) {
      if (!S.delays.empty()) S.delays.back() += delay;
      return true;
    }
    UINT w = 0, h = 0;
    canvas->GetSize(&w, &h);
    WICRect r = CropRect(w, h, zoom, nx, ny);
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICBitmapScaler> sc;
    ComPtr<ID2D1Bitmap> b;
    if (FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(canvas, &r)) ||
        FAILED(wic->CreateBitmapScaler(&sc)) ||
        FAILED(sc->Initialize(clip.Get(), side, side, WICBitmapInterpolationModeFant)) ||
        !(b = ToD2D(S.rt.Get(), sc.Get())))
      return false;
    S.frames.push_back(b);
    S.delays.push_back(delay);
    return true;
  });
  if (S.frames.size() < 2) S.frames.clear(), S.delays.clear();
}

// The saved hub picture: picture.png (already cropped), or an animated GIF source's frames cropped the same way.
// The accent: ini "accent=#RRGGBB" overrides, otherwise it comes from the picture; with none the logo's magenta.
void LoadPicture() {
  std::wstring name = IniGet(L"picture"), source = IniGet(L"source"), accent = IniGet(L"accent");
  ComPtr<IWICBitmap> pic = name.empty() ? nullptr : DecodeImage(S.dir + name, 512);
  S.frames.clear(), S.delays.clear(), S.frame = 0;
  if (pic && !source.empty()) LoadAnimation(S.dir + source, IniGet(L"crop"));
  if (S.frames.empty())
    if (ComPtr<ID2D1Bitmap> b = ToD2D(S.rt.Get(), pic.Get())) S.frames.push_back(b), S.delays.push_back(0);
  if (accent.size() == 7 && accent[0] == L'#') SetAccent(wcstoul(accent.c_str() + 1, nullptr, 16));
  else SetAccent(pic ? AccentOf(pic.Get()) : 0x2680EB);
}

FILETIME FileMtime(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA d{};
  return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d) ? d.ftLastWriteTime : FILETIME{};
}
bool SameTime(const FILETIME& a, const FILETIME& b) {
  return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

// Hot-reload animation, scale, holdMs, accent and hub picture whenever wursi.ini or picture.png changes
// (edited from Window > Extensions > Wursi, takes effect on the next Shift+Space with no restart).
void ReloadIni(bool force = false) {
  FILETIME it = FileMtime(IniPath()), pt = FileMtime(S.dir + L"picture.png");
  if (!force && S.iniLoaded && SameTime(it, S.iniTime) && SameTime(pt, S.picTime)) return;
  S.iniLoaded = true;
  S.iniTime = it;
  S.picTime = pt;
  auto num = [](const wchar_t* k, float def, float lo, float hi) {
    std::wstring v = IniGet(k);
    if (v.empty()) return def;
    float f = (float)_wtof(v.c_str());
    return std::max(lo, std::min(hi, f));
  };
  S.animSpeed = num(L"animSpeed", 1.0f, 0.0f, 3.0f);
  S.animBounce = num(L"animBounce", 1.55f, 0.0f, 3.0f);
  std::wstring stg = IniGet(L"animStagger");
  S.animStagger = stg.empty() || _wtoi(stg.c_str()) != 0;
  std::wstring sc = IniGet(L"scale");
  if (!sc.empty()) {
    float f = (float)_wtof(sc.c_str());
    if (f >= 0.3f && f <= 3.0f) S.cfg.scale = f;
  }
  std::wstring hm = IniGet(L"holdMs");
  if (!hm.empty()) {
    int m = _wtoi(hm.c_str());
    if (m >= 50 && m <= 2000) S.cfg.holdMs = (DWORD)m;
  }
  LoadPicture();
}

bool Init(HINSTANCE inst) {
  if (S.hwnd) return true;
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, S.d2d.GetAddressOf()))) return false;
  // Software target: keeps a D3D device out of AE's process; the draw is tiny.
  D2D1_RENDER_TARGET_PROPERTIES props = RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE,
      PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
  if (FAILED(S.d2d->CreateDCRenderTarget(&props, &S.rt))) return false;
  S.rt.As(&S.dc5);
  S.cur = S.rt.Get();
  S.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  S.rt->CreateSolidColorBrush(ColorF(0), &S.brush);
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(S.dw.GetAddressOf()))))
    return false;
  S.fSlice = Font(14.5f, false, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  S.fHub = Font(16.5f, false, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  S.fBub = Font(11.5f, true, DWRITE_FONT_WEIGHT_MEDIUM);
  S.fPill = Font(12.5f, true, DWRITE_FONT_WEIGHT_MEDIUM);
  S.fPill->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  D2D1_STROKE_STYLE_PROPERTIES sp = StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  S.d2d->CreateStrokeStyle(&sp, nullptr, 0, &S.roundCap);
  S.memDC = CreateCompatibleDC(nullptr);
  S.dir = ModuleDir();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // WIC and the file dialog
  LoadLogo();
  ReloadIni(true);
  config::Load(S.dir);
  ComputeBounds();

  WNDCLASSEXW wc{sizeof(wc)};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.lpszClassName = L"WursiOverlay";
  RegisterClassExW(&wc);
  S.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           wc.lpszClassName, L"Wursi", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                           inst, nullptr);
  return S.hwnd != nullptr;
}

bool Resize(int w, int h) {
  if (w == S.w && h == S.h) return true;
  S.base.Reset(), S.baseOk = false;
  if (S.dib) SelectObject(S.memDC, S.oldBmp), DeleteObject(S.dib);
  BITMAPINFO bi{};
  bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
  S.dib = CreateDIBSection(S.memDC, &bi, DIB_RGB_COLORS, &S.bits, nullptr, 0);
  if (!S.dib) return false;
  S.oldBmp = SelectObject(S.memDC, S.dib);
  S.w = w, S.h = h;
  RECT rc{0, 0, w, h};
  return SUCCEEDED(S.rt->BindDC(S.memDC, &rc));
}

ComPtr<ID2D1SvgDocument> Svg(const char* src, bool dark) {
  ComPtr<ID2D1SvgDocument> doc;
  if (!S.dc5 || !src) return doc;
  std::string s(src);
  const char* color = dark ? "#0A0A0A" : "#ECECF1";
  for (size_t p; (p = s.find("currentColor")) != std::string::npos;) s.replace(p, 12, color);
  ComPtr<IStream> st;
  st.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(s.data()), (UINT)s.size()));
  if (st) S.dc5->CreateSvgDocument(st.Get(), SizeF(24, 24), &doc);
  return doc;
}

// An icon `size` logical px wide centred on (x,y): the SVG rasterised once at its on-screen pixel size, then a
// bitmap copy each frame (rasterising SVG paths is the costly part of a software draw).
ID2D1Bitmap* IconBitmap(const char* src, int px, bool dark) {
  if (!src || px < 1) return nullptr;
  for (auto& e : S.icons)
    if (e.src == src && e.dark == dark && e.px == px) return e.bmp.Get();
  ComPtr<ID2D1SvgDocument> doc = Svg(src, dark);
  ComPtr<ID2D1BitmapRenderTarget> brt;
  ComPtr<ID2D1DeviceContext5> dc;
  ComPtr<ID2D1Bitmap> b;
  if (!doc || FAILED(S.rt->CreateCompatibleRenderTarget(SizeF((float)px, (float)px), &brt)) || FAILED(brt.As(&dc)))
    return nullptr;
  dc->BeginDraw();
  dc->Clear(ColorF(0, 0));
  dc->SetTransform(Matrix3x2F::Scale(px / 24.f, px / 24.f));
  dc->DrawSvgDocument(doc.Get());
  if (FAILED(dc->EndDraw()) || FAILED(brt->GetBitmap(&b))) return nullptr;
  S.icons.push_back({src, dark, px, b});
  return b.Get();
}

// Rasterise one not-yet-cached tool icon of the open wheel; called while nothing moves, so the first unfold of a
// ring doesn't stall on SVG work. True if it did one (more may be left).
bool WarmIcon() {
  int px = (int)lroundf(20 * S.k);
  for (int s = 0; s < S.wheel->count; s++)
    for (int j = 0; j < S.wheel->slices[s].count; j++) {
      const char* src = S.wheel->slices[s].items[j].icon;
      if (!src) continue;
      bool have = false;
      for (auto& e : S.icons) have |= e.src == src && !e.dark && e.px == px;
      if (!have) return IconBitmap(src, px, false), true;
    }
  return false;
}

void Icon(const char* src, float x, float y, float size, bool dark, float alpha = 1.f) {
  ID2D1Bitmap* bmp = IconBitmap(src, (int)lroundf(size * S.k), dark);
  if (!bmp || alpha <= 0.01f) return;
  S.cur->DrawBitmap(bmp, RectF(x - size / 2, y - size / 2, x + size / 2, y + size / 2), alpha,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

ID2D1SolidColorBrush* Brush(UINT32 rgb, float a = 1) {
  S.brush->SetColor(ColorF(rgb, a));
  return S.brush.Get();
}

void Text(const wchar_t* s, IDWriteTextFormat* f, float x, float y, float halfW, UINT32 rgb, float alpha = 1.f) {
  if (alpha <= 0.01f) return;
  S.cur->DrawText(s, (UINT32)wcslen(s), f, RectF(x - halfW, y - 12, x + halfW, y + 12), Brush(rgb, alpha),
                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

ComPtr<ID2D1PathGeometry> Arc(float a0, float a1, float r) {
  ComPtr<ID2D1PathGeometry> g;
  ComPtr<ID2D1GeometrySink> k;
  S.d2d->CreatePathGeometry(&g);
  g->Open(&k);
  k->BeginFigure(Polar(r, a0), D2D1_FIGURE_BEGIN_HOLLOW);
  k->AddArc(ArcSegment(Polar(r, a1), SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                       a1 - a0 > PI ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
  k->EndFigure(D2D1_FIGURE_END_OPEN);
  k->Close();
  return g;
}

// A ring segment from angle a0 to a1 (clockwise) with a straight even channel of `gap` px on each side and smooth
// filleted corners of radius `cornerR` (quadratic beziers tangent to both radial edges and circular arcs).
ComPtr<ID2D1PathGeometry> RoundedGapSector(float a0, float a1, float rIn, float rOut, float gap, float cornerR) {
  ComPtr<ID2D1PathGeometry> g;
  ComPtr<ID2D1GeometrySink> k;
  S.d2d->CreatePathGeometry(&g);
  g->Open(&k);
  if (gap <= 0.01f && a1 - a0 >= 2 * PI - 0.01f) {  // single full-ring slice: two 180-deg arcs per ring
    k->BeginFigure(Polar(rOut, a0), D2D1_FIGURE_BEGIN_FILLED);
    k->AddArc(ArcSegment(Polar(rOut, a0 + PI), SizeF(rOut, rOut), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    k->AddArc(ArcSegment(Polar(rOut, a0), SizeF(rOut, rOut), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->BeginFigure(Polar(rIn, a0), D2D1_FIGURE_BEGIN_FILLED);
    k->AddArc(ArcSegment(Polar(rIn, a0 + PI), SizeF(rIn, rIn), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    k->AddArc(ArcSegment(Polar(rIn, a0), SizeF(rIn, rIn), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    return g;
  }
  float gi = gap / 2 / rIn, go = gap / 2 / rOut;
  float ai0 = a0 + gi, ai1 = a1 - gi, ao0 = a0 + go, ao1 = a1 - go;
  float crIn = std::min({cornerR, (rOut - rIn) * 0.35f, std::max(2.f, (ai1 - ai0) * rIn * 0.35f)});
  float crOut = std::min({cornerR, (rOut - rIn) * 0.35f, std::max(2.f, (ao1 - ao0) * rOut * 0.35f)});
  float dAi = crIn / rIn, dAo = crOut / rOut;
  k->BeginFigure(Polar(rIn + crIn, ai0), D2D1_FIGURE_BEGIN_FILLED);
  k->AddLine(Polar(rOut - crOut, ao0));
  k->AddQuadraticBezier(QuadraticBezierSegment(Polar(rOut, ao0), Polar(rOut, ao0 + dAo)));
  k->AddArc(ArcSegment(Polar(rOut, ao1 - dAo), SizeF(rOut, rOut), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                       ao1 - ao0 - 2 * dAo > PI ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
  k->AddQuadraticBezier(QuadraticBezierSegment(Polar(rOut, ao1), Polar(rOut - crOut, ao1)));
  k->AddLine(Polar(rIn + crIn, ai1));
  k->AddQuadraticBezier(QuadraticBezierSegment(Polar(rIn, ai1), Polar(rIn, ai1 - dAi)));
  k->AddArc(ArcSegment(Polar(rIn, ai0 + dAi), SizeF(rIn, rIn), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                       ai1 - ai0 - 2 * dAi > PI ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
  k->AddQuadraticBezier(QuadraticBezierSegment(Polar(rIn, ai0), Polar(rIn + crIn, ai0)));
  k->EndFigure(D2D1_FIGURE_END_CLOSED);
  k->Close();
  return g;
}

void BuildGeometry() {
  const Wheel* w = S.wheel;
  float ang = SliceAng(w), sep = w->count > 1 ? SEP_W : 0;
  float half = std::min(64.f, R_CONTENT * sinf(ang / 2) - 4);
  IDWriteTextFormat* sliceFmt = half < 50 ? S.fBub.Get() : S.fSlice.Get();
  S.geo.assign(w->count, SliceGeo());
  for (int s = 0; s < w->count; s++) {
    SliceGeo& g = S.geo[s];
    float a0 = SliceAngle(s) - ang / 2, a1 = a0 + ang;
    g.wedge = RoundedGapSector(a0, a1, R_IN, R_OUT, sep, SLICE_CR);
    const Slice& sl = w->slices[s];
    g.labelHalf = half;
    if (!sl.icon && sl.label && sl.label[0])
      S.dw->CreateTextLayout(sl.label, (UINT32)wcslen(sl.label), sliceFmt, half * 2, 24, &g.label);
    if (sl.grid || !sl.count) continue;
    float h = SubStep(s) / 2;
    for (int j = 0; j < sl.count; j++) {
      float c = SubAngle(s, j);
      g.sub.push_back(RoundedGapSector(c - h, c + h, R_SUB_IN, R_SUB_OUT, SUB_GAP, SUB_CR));
      ComPtr<IDWriteTextLayout> tl;
      if (sl.items[j].label && sl.items[j].label[0])
        S.dw->CreateTextLayout(sl.items[j].label, (UINT32)wcslen(sl.items[j].label), S.fBub.Get(), 88, 24, &tl);
      g.subLabel.push_back(tl);
    }
  }
}

void SetWheel(int ctx) {
  S.wheel = &config::WheelFor(ctx);
  S.level.assign(S.wheel->count, 0.f);
  S.pending = -1;
  S.slice = S.item = -1;
  S.ptrAlpha = 0;
  BuildGeometry();
  S.baseOk = false;
}

// Create the reusable glass gradient brushes once per accent/render-target (zero per-frame allocations).
void EnsureBrushes() {
  auto makeLin = [&](float y0, float y1, const D2D1_GRADIENT_STOP* st, UINT n, ComPtr<ID2D1LinearGradientBrush>& out) {
    if (out) return;
    ComPtr<ID2D1GradientStopCollection> sc;
    if (SUCCEEDED(S.rt->CreateGradientStopCollection(st, n, &sc)))
      S.rt->CreateLinearGradientBrush(LinearGradientBrushProperties(Point2F(0, y0), Point2F(0, y1)), sc.Get(), &out);
  };
  D2D1_GRADIENT_STOP restSt[] = {{0, ColorF(C_SLICE_TOP, 0.94f)}, {1, ColorF(C_SLICE_BOT, 0.96f)}};
  makeLin(-R_OUT, R_OUT, restSt, 2, S.restFillBrush);
  D2D1_GRADIENT_STOP subSt[] = {{0, ColorF(C_SUB_TOP, 0.95f)}, {1, ColorF(C_SUB_BOT, 0.97f)}};
  makeLin(-R_SUB_OUT, R_SUB_OUT, subSt, 2, S.subFillBrush);
  D2D1_GRADIENT_STOP actSt[] = {{0, ColorF(C_ACTIVE_TOP, 0.94f)}, {1, ColorF(C_ACTIVE_BOT, 0.96f)}};
  makeLin(-R_OUT, R_OUT, actSt, 2, S.activeFillBrush);
  D2D1_GRADIENT_STOP bevSt[] = {{0, ColorF(0xFFFFFF, 0.22f)}, {0.5f, ColorF(0xFFFFFF, 0.10f)}, {1, ColorF(0xFFFFFF, 0.05f)}};
  makeLin(-R_SUB_OUT, R_SUB_OUT, bevSt, 3, S.bevelBrush);
  if (!S.hubVigBrush) {
    D2D1_GRADIENT_STOP vigSt[] = {{0, ColorF(0x0E0E13, 0.42f)}, {1, ColorF(0x08080B, 0.88f)}};
    ComPtr<ID2D1GradientStopCollection> sc;
    if (SUCCEEDED(S.rt->CreateGradientStopCollection(vigSt, 2, &sc)))
      S.rt->CreateRadialGradientBrush(RadialGradientBrushProperties(Point2F(0, -6), Point2F(0, 0), R_HUB, R_HUB),
                                      sc.Get(), &S.hubVigBrush);
  }
  if (!S.wheelShadowBrush) {
    // Smooth band-free Gaussian-style radial drop shadow: flat plateau inside R_OUT (keeps COPY-mode slice
    // erasure 100% seamless) then feathers smoothly to 0 over 24 logical px outside the wheel.
    const float rSh = R_OUT + 24.f, flat = R_OUT / rSh;
    D2D1_GRADIENT_STOP shSt[] = {
        {0.00f, ColorF(0x000000, 0.40f)},
        {flat,  ColorF(0x000000, 0.40f)},
        {flat + (1 - flat) * 0.22f, ColorF(0x000000, 0.28f)},
        {flat + (1 - flat) * 0.45f, ColorF(0x000000, 0.15f)},
        {flat + (1 - flat) * 0.68f, ColorF(0x000000, 0.06f)},
        {flat + (1 - flat) * 0.86f, ColorF(0x000000, 0.015f)},
        {1.00f, ColorF(0x000000, 0.00f)},
    };
    ComPtr<ID2D1GradientStopCollection> sc;
    if (SUCCEEDED(S.rt->CreateGradientStopCollection(shSt, 7, &sc)))
      S.rt->CreateRadialGradientBrush(RadialGradientBrushProperties(Point2F(0, 0), Point2F(0, 0), rSh, rSh),
                                      sc.Get(), &S.wheelShadowBrush);
  }
  if (!S.hubShadowBrush) {
    const float rSh = R_HUB + 14.f, flat = (R_HUB - 2.f) / rSh;
    D2D1_GRADIENT_STOP hSt[] = {
        {0.00f, ColorF(0x000000, 0.42f)},
        {flat,  ColorF(0x000000, 0.36f)},
        {flat + (1 - flat) * 0.38f, ColorF(0x000000, 0.16f)},
        {flat + (1 - flat) * 0.72f, ColorF(0x000000, 0.04f)},
        {1.00f, ColorF(0x000000, 0.00f)},
    };
    ComPtr<ID2D1GradientStopCollection> sc;
    if (SUCCEEDED(S.rt->CreateGradientStopCollection(hSt, 5, &sc)))
      S.rt->CreateRadialGradientBrush(RadialGradientBrushProperties(Point2F(0, 2), Point2F(0, 0), rSh, rSh),
                                      sc.Get(), &S.hubShadowBrush);
  }
}

// Soft band-free drop shadow behind a rounded rect (fast in software D2D, no blur effect overhead).
void SoftRectShadow(const D2D1_RECT_F& r, float rx, float alpha = 1.f) {
  if (alpha <= 0.02f) return;
  static const float kPad[] = {9, 7, 5, 3, 1.5f};
  static const float kDy[]  = {6, 4.5f, 3.2f, 2, 1};
  static const float kA[]   = {0.035f, 0.055f, 0.075f, 0.095f, 0.11f};
  for (int i = 0; i < 5; i++) {
    float p = kPad[i], dy = kDy[i];
    S.cur->FillRoundedRectangle(RoundedRect(RectF(r.left - p, r.top - p + dy, r.right + p, r.bottom + p + dy),
                                            rx + p * 0.55f, rx + p * 0.55f),
                                Brush(0x000000, kA[i] * alpha));
  }
}

// The hub's backdrop: floating elevated circle with silky radial shadow, picture/logo with subtle radial vignette,
// and delicate double-hairline bezel.
void DrawHubBack(float alpha = 1.f) {
  if (alpha <= 0.01f) return;
  ID2D1RenderTarget* rt = S.cur;
  if (S.hubShadowBrush) {
    S.hubShadowBrush->SetOpacity(alpha);
    rt->FillEllipse(Ellipse(Point2F(0, 2), R_HUB + 14.f, R_HUB + 14.f), S.hubShadowBrush.Get());
  }
  rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), Brush(C_HUB, alpha));
  if (!S.frames.empty()) {  // profile-picture style: cover-fit, cropped to the hub circle
    ID2D1Bitmap* pic = S.frames[S.frame].Get();
    D2D1_SIZE_F z = pic->GetSize();
    float f = 2 * R_HUB / std::min(z.width, z.height);
    D2D1_MATRIX_3X2_F m = Matrix3x2F::Translation(-z.width / 2, -z.height / 2) * Matrix3x2F::Scale(f, f);
    ComPtr<ID2D1BitmapBrush1> hq;
    ComPtr<ID2D1BitmapBrush> pb;
    D2D1_BITMAP_BRUSH_PROPERTIES1 bp = BitmapBrushProperties1(
        D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
        S.frames.size() > 1 ? D2D1_INTERPOLATION_MODE_LINEAR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    ComPtr<ID2D1DeviceContext> dc;
    if (SUCCEEDED(rt->QueryInterface(IID_PPV_ARGS(&dc))) && SUCCEEDED(dc->CreateBitmapBrush(pic, &bp, nullptr, &hq)))
      pb = hq;
    else rt->CreateBitmapBrush(pic, &pb);
    if (pb) {
      pb->SetTransform(m);
      pb->SetOpacity(alpha);
      rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), pb.Get());
    }
    if (S.hubVigBrush) {
      S.hubVigBrush->SetOpacity(alpha);
      rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), S.hubVigBrush.Get());
    } else rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), Brush(0, 0.55f * alpha));
  } else if (S.logo) {
    D2D1_SIZE_F z = S.logo->GetSize();
    float f = LOGO_BOX / std::max(z.width, z.height), w = z.width * f, h = z.height * f;
    rt->DrawBitmap(S.logo.Get(), RectF(-w / 2, -h / 2, w / 2, h / 2), 0.28f * alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    if (S.hubVigBrush) {
      S.hubVigBrush->SetOpacity(0.55f * alpha);
      rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), S.hubVigBrush.Get());
    }
  }
  // Double-hairline bezel: 1px inner specular white + 1.4px soft accent outer ring
  if (S.bevelBrush) {
    S.bevelBrush->SetOpacity(alpha);
    rt->DrawEllipse(Ellipse(Point2F(), R_HUB, R_HUB), S.bevelBrush.Get(), 1.2f);
  }
  rt->DrawEllipse(Ellipse(Point2F(), R_HUBRING, R_HUBRING), Brush(C_HUBRING, 0.35f * alpha), HUBRING_W);
}

// Glowing directional indicator arc on the hub's outer rim pointing toward the hovered slice.
void DrawHubPointer(float alpha = 1.f) {
  if (S.ptrAlpha <= 0.02f || alpha <= 0.01f) return;
  float pa = S.ptrAlpha * alpha;
  ComPtr<ID2D1PathGeometry> arc = Arc(S.ptrAngle - 0.34f, S.ptrAngle + 0.34f, R_HUBRING);
  S.cur->DrawGeometry(arc.Get(), Brush(C_ACTIVE, 0.28f * pa), 6.5f, S.roundCap.Get());
  S.cur->DrawGeometry(arc.Get(), Brush(C_ACTIVE_BRIGHT, pa), 2.8f, S.roundCap.Get());
}

// The hovered tool's id: an outer-ring tool, or a tool-less slice; null if none.
const char* HoveredId() {
  if (S.slice < 0) return nullptr;
  const Slice& sl = S.wheel->slices[S.slice];
  return !sl.count ? sl.id : S.item >= 0 ? sl.items[S.item].id : nullptr;
}

float Bez(float a, float b, float c, float d, float u) {
  float v = 1 - u;
  return v * v * v * a + 3 * v * v * u * b + 3 * v * u * u * c + u * u * u * d;
}

// One segment of an ease (keys a -> b) as Bezier control points in (time, value).
void Segment(const config::Key& a, const config::Key& b, D2D1_POINT_2F p[4]) {
  float dt = b.t - a.t, slope = (b.v - a.v) / dt;
  float h1 = a.outType == 1 ? dt / 3 : a.outInf * dt, h2 = b.inType == 1 ? dt / 3 : b.inInf * dt;
  float s1 = a.outType == 1 ? slope : a.outSpeed, s2 = b.inType == 1 ? slope : b.inSpeed;
  p[0] = Point2F(a.t, a.v), p[1] = Point2F(a.t + h1, a.v + s1 * h1), p[2] = Point2F(b.t - h2, b.v - s2 * h2);
  p[3] = Point2F(b.t, b.v);
}

// Value at time x (x(u) rises within a segment, so bisect for u).
float EaseAt(const std::vector<config::Key>& k, float x) {
  for (size_t i = 0; i + 1 < k.size(); i++) {
    if (x > k[i + 1].t && i + 2 < k.size()) continue;
    if (k[i].outType == 2) return x >= k[i + 1].t ? k[i + 1].v : k[i].v;
    D2D1_POINT_2F p[4];
    Segment(k[i], k[i + 1], p);
    float lo = 0, hi = 1;
    for (int n = 0; n < 24; n++) (Bez(p[0].x, p[1].x, p[2].x, p[3].x, (lo + hi) / 2) < x ? lo : hi) = (lo + hi) / 2;
    return Bez(p[0].y, p[1].y, p[2].y, p[3].y, (lo + hi) / 2);
  }
  return k.empty() ? 0 : k.back().v;
}

// The hovered tool's ease, cached by id (a Kease preset is a file read).
const std::vector<config::Key>* HoveredCurve() {
  static std::string id;
  static std::vector<config::Key> keys;
  static bool ok = false;
  const char* h = HoveredId();
  if (!h) return nullptr;
  if (id != h) id = h, ok = config::CurveOf(h, keys);
  return ok ? &keys : nullptr;
}

// Ease preview in the hub: subtle grid, translucent accent fill under the curve, handles on a two-key ease,
// glowing playhead dot and rounded progress track.
void DrawEaseGraph(const std::vector<config::Key>& k, double now, float alpha = 1.f) {
  if (alpha <= 0.01f) return;
  ID2D1RenderTarget* rt = S.cur;
  rt->FillEllipse(Ellipse(Point2F(), R_HUB - 1, R_HUB - 1), Brush(C_HUB, 0.88f * alpha));  // the picture steps back
  float lo = 0, hi = 1;
  for (int i = 0; i <= 40; i++) {  // sampled: the curve may swing past its keys between them
    float v = EaseAt(k, i / 40.f);
    lo = std::min(lo, v), hi = std::max(hi, v);
  }
  const float L = -43, R = 43, B = 15, T = -37;
  auto P = [&](float x, float y) { return Point2F(L + (R - L) * x, B + (T - B) * (y - lo) / (hi - lo)); };
  // Subtle graph grid
  rt->DrawLine(P(0, 0), P(1, 0), Brush(0xFFFFFF, 0.14f * alpha), 1);
  rt->DrawLine(P(0, 1), P(1, 1), Brush(0xFFFFFF, 0.14f * alpha), 1);
  rt->DrawLine(P(0.5f, 0), P(0.5f, 1), Brush(0xFFFFFF, 0.06f * alpha), 1);
  rt->DrawLine(P(0, 0.5f), P(1, 0.5f), Brush(0xFFFFFF, 0.06f * alpha), 1);
  // Build stroke geometry and filled area under the curve
  ComPtr<ID2D1PathGeometry> g, area;
  ComPtr<ID2D1GeometrySink> sk, ask;
  S.d2d->CreatePathGeometry(&g);
  S.d2d->CreatePathGeometry(&area);
  g->Open(&sk);
  area->Open(&ask);
  D2D1_POINT_2F p0 = P(k[0].t, k[0].v);
  sk->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
  ask->BeginFigure(P(k[0].t, 0), D2D1_FIGURE_BEGIN_FILLED);
  ask->AddLine(p0);
  for (size_t i = 0; i + 1 < k.size(); i++) {
    if (k[i].outType == 2) {
      D2D1_POINT_2F a = P(k[i + 1].t, k[i].v), b = P(k[i + 1].t, k[i + 1].v);
      sk->AddLine(a), sk->AddLine(b);
      ask->AddLine(a), ask->AddLine(b);
      continue;
    }
    D2D1_POINT_2F p[4];
    Segment(k[i], k[i + 1], p);
    D2D1_BEZIER_SEGMENT bz = BezierSegment(P(p[1].x, p[1].y), P(p[2].x, p[2].y), P(p[3].x, p[3].y));
    sk->AddBezier(bz);
    ask->AddBezier(bz);
  }
  sk->EndFigure(D2D1_FIGURE_END_OPEN);
  sk->Close();
  ask->AddLine(P(k.back().t, 0));
  ask->EndFigure(D2D1_FIGURE_END_CLOSED);
  ask->Close();
  rt->FillGeometry(area.Get(), Brush(C_ACTIVE, 0.14f * alpha));
  if (k.size() == 2 && k[0].outType != 2) {  // a single curve: show its handles, like a graph editor
    D2D1_POINT_2F p[4];
    Segment(k[0], k[1], p);
    rt->DrawLine(P(p[0].x, p[0].y), P(p[1].x, p[1].y), Brush(C_ACTIVE_BRIGHT, 0.78f * alpha), 1.4f);
    rt->DrawLine(P(p[3].x, p[3].y), P(p[2].x, p[2].y), Brush(C_ACTIVE_BRIGHT, 0.78f * alpha), 1.4f);
    rt->FillEllipse(Ellipse(P(p[1].x, p[1].y), 3.2f, 3.2f), Brush(C_ACTIVE_BRIGHT, alpha));
    rt->FillEllipse(Ellipse(P(p[2].x, p[2].y), 3.2f, 3.2f), Brush(C_ACTIVE_BRIGHT, alpha));
  }
  rt->DrawGeometry(g.Get(), Brush(0xFFFFFF, alpha), 2.3f, S.roundCap.Get());
  for (size_t i = 1; i + 1 < k.size(); i++) rt->FillEllipse(Ellipse(P(k[i].t, k[i].v), 2.3f, 2.3f), Brush(0xFFFFFF, alpha));
  float x = Clamp01((float)fmod((now - S.itemAt) / 1000.0, 1.4)), y = EaseAt(k, x);
  D2D1_POINT_2F dot = P(x, y);
  rt->FillEllipse(Ellipse(dot, 7.5f, 7.5f), Brush(C_ACTIVE, 0.30f * alpha));
  rt->FillEllipse(Ellipse(dot, 4.0f, 4.0f), Brush(0xFFFFFF, alpha));
  float py = 49, px = -30 + 60 * std::max(-0.2f, std::min(1.2f, y));
  rt->DrawLine(Point2F(-30, py), Point2F(30, py), Brush(0xFFFFFF, 0.16f * alpha), 2.2f, S.roundCap.Get());
  rt->DrawLine(Point2F(-30, py), Point2F(std::max(-30.f, std::min(30.f, px)), py), Brush(C_ACTIVE_BRIGHT, 0.75f * alpha),
               2.2f, S.roundCap.Get());
  rt->FillEllipse(Ellipse(Point2F(px, py), 3.8f, 3.8f), Brush(0xFFFFFF, alpha));
  const Slice& sl = S.wheel->slices[S.slice];
  Text(sl.count ? sl.items[S.item].label : sl.label, S.fBub.Get(), 0, 32, 64, 0xE6E6EE, alpha);
}

// The hub's words: the context's name, or the hovered slice's ("← Create" when its tools are out: back to the wheel);
// over an ease tool, its curve instead.
void DrawHubLabel(double now, float alpha = 1.f) {
  if (const std::vector<config::Key>* k = HoveredCurve()) return DrawEaseGraph(*k, now, alpha);
  if (S.slice >= 0 && S.wheel->slices[S.slice].count) {
    Text(L"←", S.fBub.Get(), 0, -19, 30, 0xC6C6D4, alpha);
    Text(S.wheel->slices[S.slice].label, S.fHub.Get(), 0, 6, 70, 0xFFFFFF, alpha);
  } else Text(S.slice >= 0 ? S.wheel->slices[S.slice].label : S.ctx.name, S.fHub.Get(), 0, 0, 70, 0xFFFFFF, alpha);
}

// Progress 0..1 of tool j while the current slice's tools unfold (respects animSpeed & animStagger).
float SubProgress(int j, double now) {
  float d = Dur(T_SUB);
  if (d <= 0.f) return 1.f;
  float st = S.animStagger ? Dur(T_SUB_STAGGER) : 0.f;
  return Clamp01((float)((now - S.subAt - j * st) / d));
}

void DrawTools(double now) {
  ID2D1RenderTarget* rt = S.cur;
  const Slice& sl = S.wheel->slices[S.slice];
  if (!sl.count) return;
  D2D1_MATRIX_3X2_F base;
  rt->GetTransform(&base);
  if (sl.grid) {
    float u = SubProgress(0, now);
    if (u <= 0) return;
    float alpha = EaseOut(std::min(1.f, u * 1.4f)), pop = 0.90f + 0.10f * Bounce(u, 0.85f);
    D2D1_POINT_2F pc = PanelCenter(S.wheel, S.slice);
    rt->SetTransform(Matrix3x2F::Scale(pop, pop, pc) * base);
    D2D1_RECT_F box = RectF(pc.x - PANEL / 2, pc.y - PANEL / 2, pc.x + PANEL / 2, pc.y + PANEL / 2);
    SoftRectShadow(box, 18, alpha);
    D2D1_ROUNDED_RECT panel = RoundedRect(box, 18, 18);
    rt->FillRoundedRectangle(panel, Brush(C_PANEL, 0.96f * alpha));
    if (S.bevelBrush) {
      S.bevelBrush->SetOpacity(alpha);
      rt->DrawRoundedRectangle(panel, S.bevelBrush.Get(), 1.2f);
    }
    for (int j = 0; j < sl.count; j++) {
      D2D1_POINT_2F c = TileCenter(S.slice, j);
      bool on = j == S.item;
      D2D1_RECT_F tr = RectF(c.x - TILE / 2, c.y - TILE / 2, c.x + TILE / 2, c.y + TILE / 2);
      D2D1_ROUNDED_RECT tile = RoundedRect(tr, 11, 11);
      if (on) {
        rt->DrawRoundedRectangle(tile, Brush(C_ACTIVE, 0.22f * alpha), 5.0f);
        if (S.activeFillBrush) {
          S.activeFillBrush->SetOpacity(alpha);
          rt->FillRoundedRectangle(tile, S.activeFillBrush.Get());
        } else rt->FillRoundedRectangle(tile, Brush(C_ACTIVE_TOP, 0.9f * alpha));
        rt->DrawRoundedRectangle(tile, Brush(C_ACTIVE_BRIGHT, alpha), 1.65f);
      } else {
        rt->FillRoundedRectangle(tile, Brush(0xFFFFFF, 0.05f * alpha));
        rt->DrawRoundedRectangle(tile, Brush(0xFFFFFF, 0.10f * alpha), 1.0f);
      }
      Icon(sl.items[j].icon, c.x, c.y, 20, false, alpha);
    }
    rt->SetTransform(base);
    return;
  }
  const SliceGeo& g = S.geo[S.slice];
  float rc = (R_SUB_IN + R_SUB_OUT) / 2;
  for (int j = 0; j < sl.count; j++) {
    float u = SubProgress(j, now);
    if (u <= 0) continue;
    float alpha = EaseOut(std::min(1.f, u * 1.45f)), slide = Bounce(u, 0.8f);
    float a = SubAngle(S.slice, j);
    bool on = j == S.item;
    D2D1_POINT_2F off = Polar(-14.f * (1.f - slide) + (on ? SUB_LIFT : 0.f), a);
    rt->SetTransform(Matrix3x2F::Translation(off.x, off.y) * base);
    // Soft floating petal shadow (cheap 2-step offset fill, zero blur overhead)
    rt->SetTransform(Matrix3x2F::Translation(off.x, off.y + 4.f) * base);
    rt->FillGeometry(g.sub[j].Get(), Brush(0x000000, 0.24f * alpha));
    rt->SetTransform(Matrix3x2F::Translation(off.x, off.y) * base);
    if (on) {
      rt->DrawGeometry(g.sub[j].Get(), Brush(C_ACTIVE, 0.20f * alpha), 5.5f);
      if (S.activeFillBrush) {
        S.activeFillBrush->SetOpacity(alpha);
        rt->FillGeometry(g.sub[j].Get(), S.activeFillBrush.Get());
      } else rt->FillGeometry(g.sub[j].Get(), Brush(C_ACTIVE_TOP, 0.9f * alpha));
      rt->DrawGeometry(g.sub[j].Get(), Brush(C_ACTIVE_BRIGHT, alpha), 1.7f);
    } else {
      if (S.subFillBrush) {
        S.subFillBrush->SetOpacity(alpha);
        rt->FillGeometry(g.sub[j].Get(), S.subFillBrush.Get());
      } else rt->FillGeometry(g.sub[j].Get(), Brush(C_SUB_TOP, 0.91f * alpha));
      if (S.bevelBrush) {
        S.bevelBrush->SetOpacity(alpha);
        rt->DrawGeometry(g.sub[j].Get(), S.bevelBrush.Get(), 1.15f);
      }
    }
    D2D1_POINT_2F c = Polar(rc, a);
    Icon(sl.items[j].icon, c.x, c.y - 10.5f, 20, false, alpha);
    if (g.subLabel[j])
      rt->DrawTextLayout(Point2F(c.x - 44, c.y + 1.5f), g.subLabel[j].Get(), Brush(on ? 0xFFFFFF : C_TEXT, alpha),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    rt->SetTransform(base);
  }
}

// True when angles [b0, b1] reach within `cone` of direction `dir`.
bool Reaches(float b0, float b1, float dir, float cone) {
  float lo = Wrap(b0 - dir), hi = lo + (b1 - b0);
  return hi >= -cone && lo <= cone;
}

// The hint under the wheel: floating smoked-glass pill with a glowing accent dot when showing a tool tip.
void DrawPill(float alpha = 1.f) {
  if (alpha <= 0.01f) return;
  const wchar_t* tip = nullptr;
  bool above = false;
  if (S.slice >= 0) {
    const Slice& sl = S.wheel->slices[S.slice];
    tip = !sl.count ? sl.tip : S.item >= 0 ? sl.items[S.item].tip : nullptr;
    float a = SliceAngle(S.slice);
    if (sl.grid) above = Reaches(a, a, PI / 2, 0.9f);
    else if (sl.count)
      above = Reaches(SubAngle(S.slice, 0) - SubStep(S.slice) / 2, SubAngle(S.slice, sl.count - 1) + SubStep(S.slice) / 2,
                      PI / 2, 0.75f);
  }
  const wchar_t* s = tip ? tip : S.ctx.detail;
  UINT32 n = (UINT32)wcslen(s);
  if (!n) return;
  float dotPad = tip ? 14.f : 0.f;
  ComPtr<IDWriteTextLayout> tl;
  if (FAILED(S.dw->CreateTextLayout(s, n, S.fPill.Get(), PILL_MAXW - 32 - dotPad, PILL_H, &tl))) return;
  DWRITE_TEXT_METRICS m{};
  tl->GetMetrics(&m);
  float w = std::min(PILL_MAXW, m.width + 32 + dotPad), y = above ? -PILL_Y : PILL_Y;
  D2D1_RECT_F box = RectF(-w / 2, y - PILL_H / 2, w / 2, y + PILL_H / 2);
  SoftRectShadow(box, PILL_H / 2, alpha * 0.85f);
  D2D1_ROUNDED_RECT r = RoundedRect(box, PILL_H / 2, PILL_H / 2);
  S.cur->FillRoundedRectangle(r, Brush(C_PANEL, 0.96f * alpha));
  if (tip) S.cur->DrawRoundedRectangle(r, Brush(C_ACTIVE_BRIGHT, 0.42f * alpha), 1.15f);
  else if (S.bevelBrush) {
    S.bevelBrush->SetOpacity(alpha);
    S.cur->DrawRoundedRectangle(r, S.bevelBrush.Get(), 1.1f);
  }
  if (tip) {
    float dx = -w / 2 + 16;
    S.cur->FillEllipse(Ellipse(Point2F(dx, y), 6.0f, 6.0f), Brush(C_ACTIVE, 0.28f * alpha));
    S.cur->FillEllipse(Ellipse(Point2F(dx, y), 3.1f, 3.1f), Brush(C_ACTIVE_BRIGHT, alpha));
  }
  S.cur->DrawTextLayout(Point2F(-(PILL_MAXW - 32 - dotPad) / 2 + dotPad * 0.4f, y - PILL_H / 2), tl.Get(),
                       Brush(tip ? C_TEXT : C_MUTED, alpha), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

bool Animated() { return S.frames.size() > 1; }  // GIF hub: its frames are drawn live, not cached in the base

// One rounded smoked-glass slice with smooth radial hover lift, luminous accent glass fill, 1px specular bevel,
// and optional entrance alpha.
void DrawSlice(int i, float level, float alpha = 1.f) {
  if (alpha <= 0.01f) return;
  ID2D1RenderTarget* rt = S.cur;
  const Slice& sl = S.wheel->slices[i];
  const SliceGeo& g = S.geo[i];
  float t = EaseOut(level);
  D2D1_MATRIX_3X2_F prev;
  rt->GetTransform(&prev);
  if (t > 0.001f) {
    D2D1_POINT_2F lift = Polar(SLICE_LIFT * t, SliceAngle(i));
    rt->SetTransform(Matrix3x2F::Translation(lift.x, lift.y) * prev);
  }
  ID2D1PathGeometry* geo = g.wedge.Get();
  // Soft outer luminous glow on hover (single fast stroke, no round-cap tessellation on closed smooth wedge)
  if (t > 0.02f) rt->DrawGeometry(geo, Brush(C_ACTIVE, 0.22f * t * alpha), 6.0f);
  // Rest smoked obsidian glass fill
  if (t < 0.99f && S.restFillBrush) {
    S.restFillBrush->SetOpacity((1.f - 0.55f * t) * alpha);
    rt->FillGeometry(geo, S.restFillBrush.Get());
  }
  // Luminous accent glass fill
  if (t > 0.01f && S.activeFillBrush) {
    S.activeFillBrush->SetOpacity(t * alpha);
    rt->FillGeometry(geo, S.activeFillBrush.Get());
  }
  // 1px specular glass bevel at rest, transitioning to crisp luminous accent rim on hover
  if (t < 0.99f && S.bevelBrush) {
    S.bevelBrush->SetOpacity((1.f - t) * alpha);
    rt->DrawGeometry(geo, S.bevelBrush.Get(), 1.15f);
  }
  if (t > 0.01f) rt->DrawGeometry(geo, Brush(C_ACTIVE_BRIGHT, t * alpha), 1.75f);

  D2D1_POINT_2F c = Polar(R_CONTENT, SliceAngle(i));
  UINT32 ink = Mix(C_TEXT, 0xFFFFFF, t);
  if (sl.icon) Icon(sl.icon, c.x, c.y, 34, false, alpha);  // an ease: just its curve (the hub names it)
  else if (g.label)
    rt->DrawTextLayout(Point2F(c.x - g.labelHalf, c.y - 12), g.label.Get(), Brush(ink, alpha),
                       D2D1_DRAW_TEXT_OPTIONS_CLIP);
  rt->SetTransform(prev);
}

D2D1_MATRIX_3X2_F WheelSpace(float k) { return Matrix3x2F::Scale(k, k) * Matrix3x2F::Translation(S.cx, S.cy); }

// Draw the silky, band-free radial drop shadow behind the floating wheel (no heavy outer border circle).
void DrawBackingHalo(ID2D1RenderTarget* rt, float alpha = 1.f) {
  if (alpha <= 0.01f || !S.wheelShadowBrush) return;
  S.wheelShadowBrush->SetOpacity(alpha);
  rt->FillEllipse(Ellipse(Point2F(), R_OUT + 24.f, R_OUT + 24.f), S.wheelShadowBrush.Get());
}

// Exact straight RGBA of the shadow gradient plateau inside R_IN..R_OUT (rgba(0,0,0,0.40)), used in COPY blend
// mode to cleanly erase a single resting slice from S.base before drawing its lifted active state.
D2D1_COLOR_F BackingInteriorColor() { return ColorF(0.f, 0.f, 0.f, 0.40f); }

// The wheel at rest (shadow, halo, all resting slices, static hub), drawn once per wheel/scale/accent into S.base
// so steady-state frames only copy S.base and repaint what actually moves.
void BuildBase() {
  S.baseOk = false;
  EnsureBrushes();
  if (!S.base && FAILED(S.rt->CreateCompatibleRenderTarget(SizeF((float)S.w, (float)S.h), &S.base))) return;
  S.cur = S.base.Get();
  S.base->BeginDraw();
  S.base->SetTransform(Matrix3x2F::Identity());
  S.base->Clear(ColorF(0, 0));
  S.base->SetTransform(WheelSpace(S.k));
  DrawBackingHalo(S.base.Get(), 1.f);
  for (int i = 0; i < S.wheel->count; i++) DrawSlice(i, 0);
  if (!Animated()) DrawHubBack(1.f);
  S.baseOk = SUCCEEDED(S.base->EndDraw());
  S.cur = S.rt.Get();
}

void Draw(double now) {
  if (!S.baseOk) BuildBase();
  EnsureBrushes();
  ID2D1DCRenderTarget* rt = S.rt.Get();
  ComPtr<ID2D1Bitmap> base;
  if (S.baseOk) S.base->GetBitmap(&base);
  int n = S.wheel->count;
  double elapsed = now - S.openAt;
  bool opening = elapsed < OpenTotalMs(n);

  rt->BeginDraw();
  rt->SetTransform(Matrix3x2F::Identity());
  rt->Clear(ColorF(0, 0));

  D2D1_MATRIX_3X2_F ws = WheelSpace(S.k);

  if (opening) {
    // Backing halo fades in softly while slices pop in clockwise with an offset spring bounce
    float hubDur = std::max(1.f, Dur(T_HUB_IN)), sliceDur = std::max(1.f, Dur(T_SLICE_IN));
    float haloA = EaseOut((float)(elapsed / hubDur));
    float haloS = 0.92f + 0.08f * haloA;
    rt->SetTransform(Matrix3x2F::Scale(haloS, haloS) * ws);
    DrawBackingHalo(rt, haloA);
    float stagger = OpenStagger(n);
    for (int i = 0; i < n; i++) {
      float u = (float)((elapsed - i * stagger) / sliceDur);
      if (u <= 0.f) continue;
      float alpha = EaseOut(std::min(1.f, u * 1.45f));
      float b = Bounce(u, 1.0f);
      float sc = 0.86f + 0.14f * b;
      D2D1_POINT_2F off = Polar(-10.f * (1.f - b), SliceAngle(i));
      rt->SetTransform(Matrix3x2F::Scale(sc, sc) * Matrix3x2F::Translation(off.x, off.y) * ws);
      DrawSlice(i, S.level[i], alpha);
    }
    // Hub pops in first with a crisp subtle bounce
    float hu = Clamp01((float)(elapsed / hubDur));
    float ha = EaseOut(std::min(1.f, hu * 1.5f));
    float hs = 0.78f + 0.22f * Bounce(hu, 0.95f);
    rt->SetTransform(Matrix3x2F::Scale(hs, hs) * ws);
    DrawHubBack(ha);
    DrawHubPointer(ha);
    DrawHubLabel(now, ha);
    rt->SetTransform(ws);
    if (S.slice >= 0) DrawTools(now);
    float pu = Clamp01((float)((elapsed - hubDur * 0.35f) / hubDur));
    float pa = EaseOut(pu);
    rt->SetTransform(Matrix3x2F::Translation(0, 8.f * (1.f - pa)) * ws);
    DrawPill(pa);
  } else {
    if (base && S.dc5) {
      rt->DrawBitmap(base.Get(), RectF(0, 0, (float)S.w, (float)S.h), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
      rt->SetTransform(ws);
      // Erase only active/fading slice slots back to the uniform halo color, then draw their lifted active states
      bool anyActive = false;
      for (int i = 0; i < n; i++) anyActive |= S.level[i] > 0;
      if (anyActive) {
        S.brush->SetColor(BackingInteriorColor());
        S.dc5->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        for (int i = 0; i < n; i++)
          if (S.level[i] > 0) {
            rt->FillGeometry(S.geo[i].wedge.Get(), S.brush.Get());
            rt->DrawGeometry(S.geo[i].wedge.Get(), S.brush.Get(), 2.2f);
          }
        S.dc5->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        for (int i = 0; i < n; i++)
          if (S.level[i] > 0) DrawSlice(i, S.level[i]);
      }
      if (Animated()) DrawHubBack();
      DrawHubPointer();
    } else {
      rt->SetTransform(ws);
      DrawBackingHalo(rt, 1.f);
      for (int i = 0; i < n; i++) DrawSlice(i, S.level[i]);
      DrawHubBack();
      DrawHubPointer();
    }
    DrawHubLabel(now);
    if (S.slice >= 0) DrawTools(now);
    DrawPill();
  }
  rt->EndDraw();
  GdiFlush();
}

// Next GIF frame while nothing else moves: repaint just the circular hub interior, leaving slices untouched.
void DrawHubFrame() {
  ID2D1DCRenderTarget* rt = S.rt.Get();
  rt->BeginDraw();
  rt->SetTransform(WheelSpace(S.k));
  DrawHubBack();
  DrawHubPointer();
  DrawHubLabel(Now());
  rt->EndDraw();
  GdiFlush();
}

void Push(const RECT* dirty, BYTE alpha = 255) {
  POINT src{0, 0};
  SIZE size{S.w, S.h};
  BLENDFUNCTION bf{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
  HDC screen = GetDC(nullptr);
  UPDATELAYEREDWINDOWINFO u{sizeof(u), screen, &S.pos, &size, S.memDC, &src, 0, &bf, ULW_ALPHA, dirty};
  UpdateLayeredWindowIndirect(S.hwnd, &u);
  ReleaseDC(nullptr, screen);
}

void Present() {
  Draw(Now());
  Push(nullptr, 255);
}

void PresentHubFrame() {
  DrawHubFrame();
  float r = (R_HUBRING + 12) * S.k;
  RECT dirty{(LONG)floorf(S.cx - r), (LONG)floorf(S.cy - r), (LONG)ceilf(S.cx + r), (LONG)ceilf(S.cy + r)};
  Push(&dirty);
}

// Advance opening stagger, hover fades and hub directional pointer; true while anything is still moving.
bool Animate() {
  double now = Now();
  float dt = (float)std::min(50.0, now - S.lastAnim);
  S.lastAnim = now;
  float hoverDur = Dur(T_HOVER);
  bool moving = now - S.openAt < OpenTotalMs(S.wheel->count);
  for (int i = 0; i < S.wheel->count; i++) {
    float target = i == S.slice ? 1.f : 0.f, &l = S.level[i];
    if (hoverDur <= 0.f) l = target;
    else {
      float step = dt / hoverDur;
      l = l < target ? std::min(target, l + step) : std::max(target, l - step);
    }
    moving |= l != target;
  }
  // Smoothly track hub directional pointer arc toward the active slice
  float pTarget = S.slice >= 0 ? 1.f : 0.f;
  if (hoverDur <= 0.f) S.ptrAlpha = pTarget;
  else {
    float pStep = dt / hoverDur;
    S.ptrAlpha = S.ptrAlpha < pTarget ? std::min(pTarget, S.ptrAlpha + pStep) : std::max(pTarget, S.ptrAlpha - pStep);
  }
  moving |= S.ptrAlpha != pTarget;
  if (S.slice >= 0) {
    float want = SliceAngle(S.slice), diff = Wrap(want - S.ptrAngle);
    if (hoverDur > 0.f && fabsf(diff) > 0.005f) {
      float k = 1.f - expf(-dt * 0.020f * std::max(0.4f, S.animSpeed));
      S.ptrAngle = Wrap(S.ptrAngle + diff * k);
      moving = true;
    } else S.ptrAngle = want;
    int n = std::max(1, S.wheel->slices[S.slice].count);
    float subTot = Dur(T_SUB) + (S.animStagger ? (n - 1) * Dur(T_SUB_STAGGER) : 0.f);
    moving |= now - S.subAt < subTot;
    moving |= HoveredCurve() != nullptr;  // the hub's ease preview plays
  }
  return moving;
}

// Pointer in logical units relative to the wheel centre. Strictly hits only visible slices, outer petals, or
// anchor tiles; moving outside the menu clears selection so clicking outside always dismisses.
void Hover(float x, float y, bool force = false) {
  float d = hypotf(x, y), a = atan2f(y, x);
  const float mainOut = R_OUT + SLICE_LIFT + 3;
  int slice = -1, item = -1;
  if (d < R_HUBRING + HUBRING_W) {
    slice = -1;
  } else if (d <= mainOut) {
    slice = SliceAt(a);
    item = !S.wheel->slices[slice].count ? 0 : -1;
  } else if (S.slice >= 0 && S.wheel->slices[S.slice].count > 0) {
    const Slice& sl = S.wheel->slices[S.slice];
    int hit = ItemAt(S.slice, x, y);
    if (hit >= 0) {
      slice = S.slice;
      item = hit;
    } else if (sl.grid) {
      D2D1_POINT_2F pc = PanelCenter(S.wheel, S.slice);
      if (fabsf(x - pc.x) <= PANEL / 2 + 6 && fabsf(y - pc.y) <= PANEL / 2 + 6) slice = S.slice;
    } else if (d < R_SUB_IN) {
      // Narrow bridge between main ring and unfolded outer petals: keep the group open while crossing it
      float halfSpan = std::max(SliceAng(S.wheel) / 2, sl.count * SubStep(S.slice) / 2);
      if (fabsf(Wrap(a - SliceAngle(S.slice))) <= halfSpan) slice = S.slice;
    }
  }
  // Flick filter: crossing a slice on the way somewhere else (fast, on the ring) doesn't light it.
  if (!force && slice != S.slice && slice >= 0 && d <= mainOut && S.speed > FLICK_SPEED) {
    if (S.pending != slice) S.pending = slice, S.pendingAt = Now();
    if (Now() - S.pendingAt < FLICK_DWELL) return;
  }
  S.pending = -1;
  if (slice != S.slice) {
    if (S.slice < 0 && slice >= 0) S.ptrAngle = SliceAngle(slice);  // first slice from hub: point straight at it
    S.subAt = Now();
    if (slice >= 0) S.browsed = true;
  }
  if (slice != S.slice || item != S.item) {
    S.slice = slice, S.item = item;
    S.itemAt = Now();
    Animate();
    Present();
  }
}

LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp);

void Close() {
  if (!S.open) return;
  S.open = false;
  BOOL unhooked = S.mouseHook ? UnhookWindowsHookEx(S.mouseHook) : TRUE;
  S.mouseHook = nullptr;
  ShowWindow(S.hwnd, SW_HIDE);
  if (S.log) S.log("close (mouse hook removed: %d)", (int)unhooked);
}

void Fire() {
  const Slice& sl = S.wheel->slices[S.slice];
  const char* id = sl.count ? sl.items[S.item].id : sl.id;
  Close();
  if (S.log) S.log("fire %s", id);
  if (S.fire) S.fire(id);
}

// Take the latest selection context from AE's thread; true if it is new.
bool PullContext() {
  AcquireSRWLockShared(&S.lock);
  bool fresh = S.shared.seq != S.ctx.seq;
  if (fresh) S.ctx = S.shared;
  ReleaseSRWLockShared(&S.lock);
  return fresh;
}

// Clamp the wheel center `pt` inside monitor work area `wa` so the entire active wheel — main ring, outer petals,
// 3x3 anchor grid, and hint pill — stays completely on screen without clipping at any edge.
POINT ClampCenter(POINT pt, const Wheel* w, const RECT& wa) {
  float mnX, mnY, mxX, mxY;
  WheelBounds(w, mnX, mnY, mxX, mxY);
  int padL = (int)ceilf(-mnX * S.k) + 8, padR = (int)ceilf(mxX * S.k) + 8;
  int padT = (int)ceilf(-mnY * S.k) + 8, padB = (int)ceilf(mxY * S.k) + 8;
  int loX = wa.left + padL, hiX = wa.right - padR;
  int loY = wa.top + padT, hiY = wa.bottom - padB;
  int x = loX <= hiX ? std::max(loX, std::min((int)pt.x, hiX)) : (wa.left + wa.right) / 2;
  int y = loY <= hiY ? std::max(loY, std::min((int)pt.y, hiY)) : (wa.top + wa.bottom) / 2;
  return {x, y};
}

bool Open(POINT cur) {
  if (!Init(S.inst)) return false;
  ReloadIni();  // picks up animation, scale, holdMs, accent & hub picture edits from Settings with no restart
  HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
  UINT dpiX = 96, dpiY = 96;
  GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
  float nextK = dpiX / 96.0f * S.cfg.scale;
  if (fabsf(nextK - S.k) > 0.001f) {
    S.k = nextK;
    S.baseOk = false;
    S.icons.clear();  // drop old-DPI/scale cached icon bitmaps so RAM stays flat
  }

  if (config::Load(S.dir)) {  // layout.txt changed: wheels, bounds and cached icons are new
    S.icons.clear();
    ComputeBounds();
  }
  // ponytail: fixed surface covers every wheel's outer ring and panels (~2 MB at 100% DPI, scale 0.7).
  if (!Resize((int)ceilf((S.maxX - S.minX) * S.k) + 2, (int)ceilf((S.maxY - S.minY) * S.k) + 2)) return false;
  int ox = (int)ceilf(-S.minX * S.k) + 1, oy = (int)ceilf(-S.minY * S.k) + 1;
  S.cx = (float)ox, S.cy = (float)oy;

  PullContext();
  SetWheel(S.ctx.ctx);

  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(mon, &mi);
  S.work = mi.rcWork;
  POINT p = ClampCenter(cur, S.wheel, S.work);
  if (p.x != cur.x || p.y != cur.y) SetCursorPos(p.x, p.y);  // keep the pointer on the hub
  S.pos = {p.x - ox, p.y - oy};
  S.browsed = false;
  S.speed = 0, S.moveAt = Now(), S.movePt = p, S.cursor = p;
  S.open = true;
  S.openAt = S.lastAnim = Now();
  S.frameTick = GetTickCount();
  Present();
  SetWindowPos(S.hwnd, HWND_TOPMOST, S.pos.x, S.pos.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (!S.mouseHook) S.mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, S.inst, 0);
  return true;
}

bool Down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool ModsMatch() {
  return Down(VK_CONTROL) == S.cfg.ctrl && Down(VK_SHIFT) == S.cfg.shift && Down(VK_MENU) == S.cfg.alt;
}

// AE is the active app, no modal dialog is up, and focus isn't in a native text box.
bool AeActive() {
  DWORD pid = 0;
  HWND fg = GetForegroundWindow();
  DWORD tid = GetWindowThreadProcessId(fg, &pid);
  if (pid != GetCurrentProcessId()) return false;
  HWND ae = S.aeMain;
  if (ae && !IsWindowEnabled(ae)) return false;
  GUITHREADINFO gti{sizeof(gti)};
  wchar_t cls[32];
  return !(GetGUIThreadInfo(tid, &gti) && gti.hwndFocus && GetClassNameW(gti.hwndFocus, cls, 32) &&
           (!_wcsicmp(cls, L"Edit") || !_wcsnicmp(cls, L"RichEdit", 8)));
}

// Keyboard: claim the hotkey while AE is active and swallow it, so AE neither acts on it (Shift+Space = preview)
// nor beeps (Alt+letter with no matching menu). Pressing the hotkey again while open closes the wheel; Esc closes too.
LRESULT CALLBACK KeyHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION) {
    const KBDLLHOOKSTRUCT* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    bool press = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    if (k->vkCode == S.cfg.vk) {
      if (press && !S.down && ModsMatch() && !Down(VK_LBUTTON) && !Down(VK_RBUTTON) && AeActive()) {
        S.down = true;
        if (S.open) {
          S.closeDown = true;
          S.wantClose = true;
        } else {
          S.closeDown = false;
          S.downTick = GetTickCount();
          S.wantOpen = true;
        }
        return 1;
      }
      if (S.down) {  // autorepeat and the release of a press the wheel owns
        if (!press) {
          S.down = false;
          if (!S.closeDown) S.wantRelease = true;
          S.closeDown = false;
        }
        return 1;
      }
    } else if (k->vkCode == VK_ESCAPE && S.open) {
      if (press) S.wantClose = true;
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

// Mouse, only while the wheel is open: take every click so nothing under or outside the wheel reacts to it.
LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && S.open && wp != WM_MOUSEMOVE) {
    const MSLLHOOKSTRUCT* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
    if (S.log) S.log("mouse 0x%x swallowed at %ld,%ld", (unsigned)wp, m->pt.x, m->pt.y);
    if (wp == WM_LBUTTONUP) S.clickPt = m->pt, S.wantClick = true;
    else if (wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN) S.wantClose = true;
    return 1;
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

void HoverAt(POINT p, bool force = false) { Hover((p.x - S.pos.x - S.cx) / S.k, (p.y - S.pos.y - S.cy) / S.k, force); }

// Left click at screen point p: a tool (or direct slice) fires; hub or anywhere outside visible items closes.
void Click(POINT p) {
  HoverAt(p, true);
  float d = hypotf(p.x - S.pos.x - S.cx, p.y - S.pos.y - S.cy) / S.k;
  if (S.item >= 0) Fire();
  else if (d < R_HUBRING + HUBRING_W || d > R_OUT + SLICE_LIFT + 3) Close();
}

void Tick() {
  if (S.wantOpen) {  // ask AE what's selected, and open once it answers (it does on its next idle)
    S.wantOpen = false;
    if (!S.open && !S.asked) {
      AcquireSRWLockShared(&S.lock);
      S.askSeq = S.shared.seq;
      ReleaseSRWLockShared(&S.lock);
      S.asked = true, S.askedAt = Now();
      if (S.wantContext) S.wantContext();
    }
  }
  if (S.asked) {
    AcquireSRWLockShared(&S.lock);
    bool answered = S.shared.seq != S.askSeq;
    ReleaseSRWLockShared(&S.lock);
    // AE busy (rendering, a dialog): open with the last selection; a late answer swaps the wheel below.
    if (!answered && Now() - S.askedAt < T_ASK) return;
    S.asked = false;
    GetCursorPos(&S.cursor);
    bool ok = Open(S.cursor);
    if (S.log) S.log("open at %ld,%ld ctx %d -> %s", S.cursor.x, S.cursor.y, S.ctx.ctx, ok ? "ok" : "FAILED");
  }
  if (!S.open) {
    S.wantRelease = S.wantClose = S.wantClick = false;
    return;
  }
  if (S.wantClose || !AeActive()) {
    S.wantClose = false;
    Close();
    return;
  }
  bool redraw = false;
  int was = S.ctx.ctx;
  if (PullContext()) {  // the selection changed (or AE answered late) while open
    if (!S.browsed && S.ctx.ctx != was) {
      SetWheel(S.ctx.ctx);
      S.openAt = Now() - T_SLICE_IN / 2;
      // Re-clamp in case the new wheel has wider bounds (e.g. an Anchor grid or outer ring)
      POINT curC{(LONG)lroundf(S.pos.x + S.cx), (LONG)lroundf(S.pos.y + S.cy)};
      POINT clamped = ClampCenter(curC, S.wheel, S.work);
      if (clamped.x != curC.x || clamped.y != curC.y) {
        S.pos = {clamped.x - (LONG)lroundf(S.cx), clamped.y - (LONG)lroundf(S.cy)};
        SetCursorPos(clamped.x, clamped.y);
        S.movePt = S.cursor = clamped;
        SetWindowPos(S.hwnd, HWND_TOPMOST, S.pos.x, S.pos.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
      }
    }
    redraw = true;
  }
  POINT p;
  GetCursorPos(&p);
  double now = Now();
  if (p.x != S.movePt.x || p.y != S.movePt.y) {  // pointer speed, smoothed over a couple of ticks
    float dt = (float)std::max(1.0, now - S.moveAt);
    S.speed = 0.5f * S.speed + 0.5f * hypotf((float)(p.x - S.movePt.x), (float)(p.y - S.movePt.y)) / S.k / dt;
    S.moveAt = now, S.movePt = p;
  } else if (now - S.moveAt > 40) S.speed = 0;  // stopped
  if (p.x != S.cursor.x || p.y != S.cursor.y || S.pending >= 0) S.cursor = p, HoverAt(p);
  if (S.wantClick) {
    S.wantClick = false;
    Click(S.clickPt);
  }
  if (S.wantRelease && S.open) {
    S.wantRelease = false;
    HoverAt(p, true);  // a flick released mid-move: take where the pointer is
    if (S.item >= 0) Fire();
    else if (GetTickCount() - S.downTick > S.cfg.holdMs) Close();  // quick tap: stay open and pick by clicking
  }
  if (!S.open) return;
  bool gif = S.frames.size() > 1 && GetTickCount() - S.frameTick >= S.delays[S.frame];  // animated hub picture
  if (gif) S.frame = (S.frame + 1) % S.frames.size(), S.frameTick = GetTickCount();
  bool moving = Animate();
  if (moving || redraw || S.animating) Present();  // S.animating: one more frame so the last lands on target
  else if (gif) PresentHubFrame();
  else if (!S.animating) WarmIcon();  // idle tick: get the next ring's icons ready
  S.animating = moving;
}

DWORD WINAPI ThreadMain(void*) {
  // Low-level hooks are called on this thread through its message queue, so it must keep pumping.
  S.kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyHook, S.inst, 0);
  if (S.log) S.log("keyboard hook %s", S.kbHook ? "on" : "FAILED");
  while (!S.quit) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, S.asked ? 4 : S.open ? 8 : 100, QS_ALLINPUT);
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    Tick();
  }
  Close();
  S.frames.clear();
  S.logo.Reset();
  S.wic.Reset();  // COM objects go before the thread (and COM) does
  if (S.kbHook) UnhookWindowsHookEx(S.kbHook);
  if (S.hwnd) DestroyWindow(S.hwnd);
  if (S.dib) SelectObject(S.memDC, S.oldBmp), DeleteObject(S.dib);
  if (S.memDC) DeleteDC(S.memDC);
  return 0;
}
}  // namespace

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
  if (msg == WM_DPICHANGED) return 0;  // size/position are recomputed on every open
  return DefWindowProcW(hwnd, msg, wp, lp);
}

namespace overlay {
void Start(HINSTANCE inst, const Config& cfg, FireFn fire, LogFn log, WantContextFn wantContext) {
  if (S.thread) return;
  S.inst = inst, S.cfg = cfg, S.fire = fire, S.log = log, S.wantContext = wantContext;
  S.quit = false;
  S.thread = CreateThread(nullptr, 0, ThreadMain, nullptr, 0, nullptr);
}

void SetMainWindow(HWND aeMain) { S.aeMain = aeMain; }

void SetContext(int ctx, const wchar_t* name, const wchar_t* detail) {
  AcquireSRWLockExclusive(&S.lock);
  S.shared.ctx = ctx;
  wcsncpy_s(S.shared.name, name, _TRUNCATE);
  wcsncpy_s(S.shared.detail, detail, _TRUNCATE);
  S.shared.seq++;
  ReleaseSRWLockExclusive(&S.lock);
}

void Stop() {
  if (!S.thread) return;
  S.quit = true;
  WaitForSingleObject(S.thread, 2000);
  CloseHandle(S.thread);
  S.thread = nullptr;
}
}  // namespace overlay

#ifdef OVERLAY_DEMO
// overlay_demo.exe out.bmp DX DY [SCALE [FRAME]] -> render with the pointer at centre+(DX,DY) logical px over the
//   reference background at SCALE (default 1), save as BMP, print the draw time, exit. With FRAME: draw the wheel at
//   GIF frame 0, then repaint only the hub at frame FRAME (the animation path) 50 times.
//   Env WURSI_CTX = context number (Layout.h Ctx), WURSI_T = ms since opening/hovering (default: settled).
#include <cstdio>
#include <cstdlib>
int main(int argc, char** argv) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (argc < 4) {
    printf("usage: overlay_demo out.bmp DX DY [SCALE]\n");
    return 2;
  }
  S.cfg.scale = argc > 4 ? (float)atof(argv[4]) : 1.0f;
  if (!Init(GetModuleHandleW(nullptr))) return 1;
  printf("svg icons: %s\n", S.dc5 ? "yes" : "NO (ID2D1DeviceContext5 unavailable)");
  printf("picture frames: %zu\n", S.frames.size());
  S.k = S.cfg.scale;
  Resize((int)ceilf((S.maxX - S.minX) * S.k) + 2, (int)ceilf((S.maxY - S.minY) * S.k) + 2);
  S.cx = ceilf(-S.minX * S.k) + 1, S.cy = ceilf(-S.minY * S.k) + 1;
  static const wchar_t* names[CTX_COUNT] = {L"Nothing", L"Null", L"Text", L"Shape", L"Solid", L"Precomp", L"Camera",
                                             L"Ease", L"Mask", L"Effect"};
  auto env = [](const char* k, double def) {
    char v[32];
    return GetEnvironmentVariableA(k, v, 32) ? atof(v) : def;
  };
  int ctx = (int)env("WURSI_CTX", CTX_TEXT);
  static const wchar_t* details[CTX_COUNT] = {L"Nothing selected", L"2 layers", L"2 text layers", L"1 shape layer",
                                               L"1 solid", L"1 precomp", L"1 camera", L"4 keyframes", L"2 masks", L"1 effect"};
  overlay::SetContext(ctx, names[ctx % CTX_COUNT], details[ctx % CTX_COUNT]);
  PullContext();
  SetWheel(S.ctx.ctx);
  int pre = (int)env("WURSI_SLICE", -1);
  if (pre >= 0 && pre < S.wheel->count) {
    D2D1_POINT_2F p = Polar(R_CONTENT, SliceAngle(pre));
    Hover(p.x, p.y, true);
  }
  Hover((float)atof(argv[2]), (float)atof(argv[3]), true);
  double t = env("WURSI_T", 10000);
  S.openAt = S.subAt = Now() - t;
  for (int i = 0; i < S.wheel->count; i++) S.level[i] = i == S.slice ? std::min(1.f, (float)t / T_HOVER) : 0.f;
  if (S.slice >= 0) S.ptrAngle = SliceAngle(S.slice), S.ptrAlpha = std::min(1.f, (float)t / T_HOVER);
  bool hubOnly = argc > 5 && !S.frames.empty();
  double at = Now();
  if (hubOnly) Draw(at), S.frame = (size_t)atoi(argv[5]) % S.frames.size();
  std::vector<double> ms;  // median of many frames: single runs are noisy
  for (int i = 0; i < 120; i++) {
    double t0 = Now();
    hubOnly ? DrawHubFrame() : Draw(at);
    ms.push_back(Now() - t0);
  }
  std::sort(ms.begin(), ms.end());
  printf("%s: %.2f ms median, %.2f ms p90\n", hubOnly ? "hub frame" : "draw", ms[ms.size() / 2], ms[ms.size() * 9 / 10]);
  const UINT8 bg[3] = {0x1C, 0x17, 0x14};  // BGR of the reference background #14171C
  FILE* f = nullptr;
  fopen_s(&f, argv[1], "wb");
  if (!f) return 1;
  int rowBytes = S.w * 3 + (4 - S.w * 3 % 4) % 4;
  BITMAPFILEHEADER fh{0x4D42, (DWORD)(54 + rowBytes * S.h), 0, 0, 54};
  BITMAPINFOHEADER ih{sizeof(ih), S.w, S.h, 1, 24, BI_RGB};
  fwrite(&fh, sizeof(fh), 1, f);
  fwrite(&ih, sizeof(ih), 1, f);
  std::string row(rowBytes, '\0');
  for (int yy = S.h - 1; yy >= 0; yy--) {
    const UINT8* p = static_cast<const UINT8*>(S.bits) + yy * S.w * 4;
    for (int xx = 0; xx < S.w; xx++, p += 4)
      for (int c = 0; c < 3; c++) row[xx * 3 + c] = (char)(p[c] + bg[c] * (255 - p[3]) / 255);
    fwrite(row.data(), 1, rowBytes, f);
  }
  fclose(f);
  printf("slice=%d item=%d size=%dx%d\n", S.slice, S.item, S.w, S.h);
  return 0;
}
#endif
