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
const float R_BORDER = 231, R_RIM = 217, RIM_W = 4.5f, R_OUT = 214.5f, R_IN = 91, R_ACTIVE = 225.5f;
const float R_HUB = 78, R_HUBRING = 79, HUBRING_W = 2.5f, SEP_W = 9, R_CONTENT = 153;
// Outer ring: a slice's tools unfold just outside it, one wedge per tool, SUB_ANG wide, centred on the slice.
const float R_SUB_IN = 240, R_SUB_OUT = 326, SUB_ANG = 19 * PI / 180, SUB_GAP = 4;
const float GRID_DIST = 360, PANEL = 229, TILE = 61, GAP = 7;
const float PILL_Y = R_BORDER + 30, PILL_H = 30, PILL_MAXW = 380;
// Animation lengths, ms.
const float T_ASK = 60;  // ms the wheel waits for AE to say what's selected before opening anyway
const float T_OPEN = 150, T_HOVER = 90, T_SUB = 120, T_SUB_STAGGER = 16;
// Flick filter: faster than this (logical px/ms) a newly crossed slice waits FLICK_DWELL ms before it lights.
const float FLICK_SPEED = 1.0f, FLICK_DWELL = 70;

const UINT32 C_BORDER = 0x0F0F12, C_HUB = 0x131317, C_TEXT = 0xECECF1, C_BUB = 0x212127;
UINT32 C_SLICE = 0x24211F, C_SUB = 0x2C2826;  // warmed a touch toward the accent by SetAccent()
// Accent (default: the logo's magenta) and its shades; SetAccent() derives them from the hub picture.
UINT32 C_ACTIVE = 0xFF00F0, C_RIM = 0x990090, C_HUBRING = 0xCF00C3, C_BUBLINE = 0xA4009A, C_PANEL = 0x181218,
       C_PANELLINE = 0x7A0073, C_DARK = 0x0A0A0A;  // C_DARK = text on the accent (dark or white)
bool DARK_ON_ACTIVE = true;
const float LOGO_BOX = 112;  // logical px the hub logo fits into (inside the hub ring)


// Geometry for the shown wheel, built once when it changes (not per frame): each slice at rest and hovered, and each
// tool's outer-ring wedge with the dark band behind them.
struct SliceGeo {
  ComPtr<ID2D1PathGeometry> rest, active, rim, band;
  std::vector<ComPtr<ID2D1PathGeometry>> sub;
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
  bool down = false;                            // a hotkey press the wheel owns (its key events are swallowed)
  DWORD downTick = 0;
  bool wantOpen = false, wantRelease = false, wantClose = false, wantClick = false, wantRight = false;
  POINT cursor{}, clickPt{}, rightPt{};
  bool rightCtrl = false;  // Ctrl held at the right-click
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
  ComPtr<ID2D1LinearGradientBrush> rimBrush;  // accent at the top fading down, like a lit rim
  ComPtr<ID2D1Layer> layer;                    // fades the unfolding tools in
  bool browsed = false;                        // a slice was hovered since opening: don't swap wheels under the pointer
  // Animation clocks (ms, Now()): opening, and when the current slice's tools started unfolding.
  double openAt = 0, subAt = 0, itemAt = 0, lastAnim = 0;  // itemAt: when the hovered tool changed
  std::vector<float> level;  // per slice: 0 rest .. 1 hovered, eased toward the target each frame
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

float SliceAng(const Wheel* w) { return 2 * PI / w->count; }
float SliceAngle(const Wheel* w, int i) { return -PI / 2 + i * SliceAng(w); }
float SliceAngle(int i) { return SliceAngle(S.wheel, i); }
D2D1_POINT_2F Polar(float r, float a) { return Point2F(r * cosf(a), r * sinf(a)); }

// Tools of slice s in the outer ring: each SubStep wide (narrower when many must fit round), tool j's centre angle.
float SubStep(int s) { return std::min(SUB_ANG, 1.9f * PI / std::max(1, S.wheel->slices[s].count)); }
float SubAngle(int s, int j) { return SliceAngle(s) + (j - (S.wheel->slices[s].count - 1) / 2.0f) * SubStep(s); }
D2D1_POINT_2F PanelCenter(const Wheel* w, int s) { return Polar(GRID_DIST, SliceAngle(w, s)); }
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

// Tool under (x,y) (logical, outside the main ring) for slice s: on its tile, or in its outer-ring wedge.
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
  if (d < R_SUB_IN - 8 || d > R_SUB_OUT + 60) return -1;  // a flick may overshoot the ring a little
  int j = (int)lroundf(Wrap(atan2f(y, x) - SliceAngle(s)) / SubStep(s) + (sl.count - 1) / 2.0f);
  return j >= 0 && j < sl.count ? j : -1;
}

// Logical bounds around the centre that fit every wheel's outer ring, anchor panels and the hint pill.
void ComputeBounds() {
  float r = R_SUB_OUT + 4;
  S.minX = S.minY = -r;
  S.maxX = S.maxY = r;
  auto grow = [](D2D1_POINT_2F c, float r) {
    S.minX = std::min(S.minX, c.x - r); S.maxX = std::max(S.maxX, c.x + r);
    S.minY = std::min(S.minY, c.y - r); S.maxY = std::max(S.maxY, c.y + r);
  };
  for (int c = 0; c < CTX_COUNT; c++) {
    const Wheel& w = config::WheelFor(c);
    for (int s = 0; s < w.count; s++)
      if (w.slices[s].grid) grow(PanelCenter(&w, s), PANEL / 2 + 2);
  }
  S.minX = std::min(S.minX, -PILL_MAXW / 2 - 2), S.maxX = std::max(S.maxX, PILL_MAXW / 2 + 2);
  S.minY = std::min(S.minY, -PILL_Y - PILL_H), S.maxY = std::max(S.maxY, PILL_Y + PILL_H);
}

ComPtr<IDWriteTextFormat> Font(float size, bool trim) {
  ComPtr<IDWriteTextFormat> f;
  S.dw->CreateTextFormat(L"Inter", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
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

// The accent and its darker shades (same ratios as the reference design); text/icons on it go dark or white.
void SetAccent(UINT32 a) {
  C_ACTIVE = a;
  C_RIM = Shade(a, 0.60f);
  C_HUBRING = Shade(a, 0.81f);
  C_BUBLINE = Shade(a, 0.64f);
  C_PANELLINE = Shade(a, 0.48f);
  C_PANEL = Mix(0x131317, a, 0.06f);
  C_SLICE = Mix(0x232123, a, 0.05f);
  C_SUB = Mix(0x2A2729, a, 0.07f);
  S.rimBrush.Reset();  // rebuilt with the new accent on the next draw
  S.baseOk = false;
  float lum = (0.2126f * ((a >> 16) & 0xFF) + 0.7152f * ((a >> 8) & 0xFF) + 0.0722f * (a & 0xFF)) / 255;
  DARK_ON_ACTIVE = lum > 0.42f;
  C_DARK = DARK_ON_ACTIVE ? 0x0A0A0A : 0xFFFFFF;
}

// Most vivid dominant colour inside the picture's circle, at full brightness; silver for grey pictures.
UINT32 AccentOf(IWICBitmap* bmp) {
  UINT w = 0, h = 0;
  bmp->GetSize(&w, &h);
  std::vector<BYTE> px((size_t)w * h * 4);
  WICRect all{0, 0, (INT)w, (INT)h};
  if (FAILED(bmp->CopyPixels(&all, w * 4, (UINT)px.size(), px.data()))) return 0xFF00F0;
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

void IniSet(const wchar_t* key, const std::wstring& v) {
  WritePrivateProfileStringW(L"wheel", key, v.empty() ? nullptr : v.c_str(), IniPath().c_str());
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
  else SetAccent(pic ? AccentOf(pic.Get()) : 0xFF00F0);
}

std::wstring PickImageFile(HWND owner) {
  std::wstring out;
  ComPtr<IFileOpenDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return out;
  COMDLG_FILTERSPEC types[] = {
      {L"Pictures", L"*.png;*.jpg;*.jpeg;*.jfif;*.webp;*.heic;*.heif;*.avif;*.jxl;*.gif;*.bmp;*.tif;*.tiff;*.ico;*.jxr;"
                    L"*.wdp;*.dng;*.cr2;*.cr3;*.nef;*.arw;*.raf;*.orf;*.rw2"},
      {L"All files", L"*.*"}};
  dlg->SetFileTypes(2, types);
  dlg->SetTitle(L"Wursi – choose a photo for the middle of the wheel");
  ComPtr<IShellItem> item;
  PWSTR path = nullptr;
  if (SUCCEEDED(dlg->Show(owner)) && SUCCEEDED(dlg->GetResult(&item)) &&
      SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
    out = path;
    CoTaskMemFree(path);
  }
  return out;
}

// ---------- picture editor (Ctrl+right-click the hub) ----------
// Instagram-style: the photo behind a circular crop, drag to move, wheel/slider to zoom, Save bakes a 512 px PNG.
// The window exists only while editing.
const float EW = 460, EH = 574, CROP_X = 30, CROP_Y = 56, CROP = 400, CR = 190, SL_X0 = 70, SL_X1 = 390, SL_Y = 484;
const D2D1_RECT_F kButtons[4] = {{30, 520, 140, 554}, {148, 520, 228, 554}, {262, 520, 342, 554}, {350, 520, 430, 554}};
const wchar_t* kButtonText[4] = {L"Change photo", L"Remove", L"Cancel", L"Save"};
enum { B_CHANGE, B_REMOVE, B_CANCEL, B_SAVE };

struct Editor {
  HWND hwnd = nullptr;
  ComPtr<ID2D1HwndRenderTarget> rt;
  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<IDWriteTextFormat> fTitle, fHint, fBtn;
  ComPtr<IWICBitmap> src;  // the photo being edited (longer side <= 1600 px)
  ComPtr<ID2D1Bitmap> bmp;
  std::wstring srcPath;
  float w = 1, h = 1, zoom = 1, cx = 0, cy = 0;  // crop = square of side min(w,h)/zoom centred on (cx,cy), src px
  float dpi = 96;
  int drag = 0, pressed = -1, result = 0;  // drag: 1 pan, 2 slider; result: 1 save, 2 cancel, 3 remove
  D2D1_POINT_2F last{};
} E;

float CropSide() { return std::min(E.w, E.h) / E.zoom; }
float ViewScale() { return 2 * CR / CropSide(); }
D2D1_POINT_2F CropCenter() { return Point2F(CROP_X + CROP / 2, CROP_Y + CROP / 2); }

void ClampCrop() {
  E.zoom = std::max(1.f, std::min(5.f, E.zoom));
  float half = CropSide() / 2;
  E.cx = std::max(half, std::min(E.w - half, E.cx));
  E.cy = std::max(half, std::min(E.h - half, E.cy));
}

// Zoom to z keeping the photo point under p (logical px) where it is.
void ZoomAt(float z, D2D1_POINT_2F p) {
  D2D1_POINT_2F c = CropCenter();
  float px = E.cx + (p.x - c.x) / ViewScale(), py = E.cy + (p.y - c.y) / ViewScale();
  E.zoom = std::max(1.f, std::min(5.f, z));
  E.cx = px - (p.x - c.x) / ViewScale();
  E.cy = py - (p.y - c.y) / ViewScale();
  ClampCrop();
  InvalidateRect(E.hwnd, nullptr, FALSE);
}

bool LoadSource(const std::wstring& path, float zoom, float nx, float ny) {
  ComPtr<IWICBitmap> src = DecodeImage(path, 1600);
  ComPtr<ID2D1Bitmap> bmp = src ? ToD2D(E.rt.Get(), src.Get()) : nullptr;
  if (!bmp) {
    MessageBoxW(E.hwnd ? E.hwnd : S.aeMain.load(),
                L"Windows can't read that picture. Try PNG, JPEG, WebP, HEIC, AVIF, GIF, BMP or TIFF.", L"Wursi",
                MB_ICONWARNING);
    return false;
  }
  UINT w = 0, h = 0;
  src->GetSize(&w, &h);
  E.src = src, E.bmp = bmp, E.srcPath = path;
  E.w = (float)w, E.h = (float)h, E.zoom = zoom, E.cx = nx * w, E.cy = ny * h;
  ClampCrop();
  InvalidateRect(E.hwnd, nullptr, FALSE);
  return true;
}

ID2D1SolidColorBrush* EBrush(UINT32 rgb, float a = 1) {
  E.brush->SetColor(ColorF(rgb, a));
  return E.brush.Get();
}

void EditorDraw() {
  ID2D1HwndRenderTarget* rt = E.rt.Get();
  rt->BeginDraw();
  rt->Clear(ColorF(0x17171B));
  rt->DrawText(L"Wheel picture", 13, E.fTitle.Get(), RectF(CROP_X, 16, CROP_X + CROP, 44), EBrush(C_TEXT));
  rt->DrawText(L"Drag to move · scroll to zoom", 29, E.fHint.Get(), RectF(CROP_X, 18, CROP_X + CROP, 44),
               EBrush(0x8A8A94));
  D2D1_RECT_F crop = RectF(CROP_X, CROP_Y, CROP_X + CROP, CROP_Y + CROP);
  D2D1_POINT_2F c = CropCenter();
  rt->FillRectangle(crop, EBrush(0x0F0F12));
  if (E.bmp) {
    float s = ViewScale();
    rt->PushAxisAlignedClip(crop, D2D1_ANTIALIAS_MODE_ALIASED);
    rt->DrawBitmap(E.bmp.Get(), RectF(c.x - E.cx * s, c.y - E.cy * s, c.x + (E.w - E.cx) * s, c.y + (E.h - E.cy) * s),
                   1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    ComPtr<ID2D1RectangleGeometry> rg;
    ComPtr<ID2D1EllipseGeometry> eg;
    ComPtr<ID2D1GeometryGroup> outside;  // the square minus the circle
    S.d2d->CreateRectangleGeometry(crop, &rg);
    S.d2d->CreateEllipseGeometry(Ellipse(c, CR, CR), &eg);
    ID2D1Geometry* parts[] = {rg.Get(), eg.Get()};
    S.d2d->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, parts, 2, &outside);
    rt->FillGeometry(outside.Get(), EBrush(0x000000, 0.62f));
    rt->PopAxisAlignedClip();
  }
  rt->DrawEllipse(Ellipse(c, CR, CR), EBrush(C_ACTIVE), 2);
  // zoom slider
  float t = (E.zoom - 1) / 4, kx = SL_X0 + t * (SL_X1 - SL_X0);
  rt->DrawText(L"−", 1, E.fBtn.Get(), RectF(CROP_X, SL_Y - 12, SL_X0 - 8, SL_Y + 12), EBrush(0x8A8A94));
  rt->DrawText(L"+", 1, E.fBtn.Get(), RectF(SL_X1 + 8, SL_Y - 12, CROP_X + CROP, SL_Y + 12), EBrush(0x8A8A94));
  rt->DrawLine(Point2F(SL_X0, SL_Y), Point2F(SL_X1, SL_Y), EBrush(0x34343C), 4);
  rt->DrawLine(Point2F(SL_X0, SL_Y), Point2F(kx, SL_Y), EBrush(C_ACTIVE), 4);
  rt->FillEllipse(Ellipse(Point2F(kx, SL_Y), 9, 9), EBrush(C_TEXT));
  for (int i = 0; i < 4; i++) {
    bool save = i == B_SAVE;
    D2D1_ROUNDED_RECT r = RoundedRect(kButtons[i], 8, 8);
    rt->FillRoundedRectangle(r, EBrush(save ? C_ACTIVE : (E.pressed == i ? 0x3A3A44 : 0x2A2A31)));
    rt->DrawText(kButtonText[i], (UINT32)wcslen(kButtonText[i]), E.fBtn.Get(), kButtons[i], EBrush(save ? C_DARK : C_TEXT));
  }
  rt->EndDraw();
}

D2D1_POINT_2F EPoint(LPARAM lp) { return Point2F(GET_X_LPARAM(lp) * 96 / E.dpi, GET_Y_LPARAM(lp) * 96 / E.dpi); }

bool In(const D2D1_RECT_F& r, D2D1_POINT_2F p) { return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom; }

int ButtonAt(D2D1_POINT_2F p) {
  for (int i = 0; i < 4; i++) if (In(kButtons[i], p)) return i;
  return -1;
}

bool OnSlider(D2D1_POINT_2F p) { return fabsf(p.y - SL_Y) < 14 && p.x > SL_X0 - 12 && p.x < SL_X1 + 12; }

void SliderTo(float x) { ZoomAt(1 + 4 * std::max(0.f, std::min(1.f, (x - SL_X0) / (SL_X1 - SL_X0))), CropCenter()); }

void Press(int b) {
  if (b == B_CHANGE) {
    std::wstring path = PickImageFile(E.hwnd);
    if (!path.empty()) LoadSource(path, 1, 0.5f, 0.5f);
  } else if (b == B_REMOVE) E.result = 3;
  else if (b == B_CANCEL) E.result = 2;
  else if (b == B_SAVE) E.result = 1;
}

LRESULT CALLBACK EditorProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(hwnd, &ps);
      if (E.rt) EditorDraw();
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      D2D1_POINT_2F p = EPoint(lp);
      SetCapture(hwnd);
      if (In(RectF(CROP_X, CROP_Y, CROP_X + CROP, CROP_Y + CROP), p)) E.drag = 1, E.last = p;
      else if (OnSlider(p)) E.drag = 2, SliderTo(p.x);
      else E.pressed = ButtonAt(p);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_MOUSEMOVE: {
      D2D1_POINT_2F p = EPoint(lp);
      if (E.drag == 1) {
        E.cx -= (p.x - E.last.x) / ViewScale();
        E.cy -= (p.y - E.last.y) / ViewScale();
        E.last = p;
        ClampCrop();
        InvalidateRect(hwnd, nullptr, FALSE);
      } else if (E.drag == 2) SliderTo(p.x);
      return 0;
    }
    case WM_LBUTTONUP: {
      ReleaseCapture();
      int b = E.pressed;
      E.pressed = -1, E.drag = 0;
      if (b >= 0 && ButtonAt(EPoint(lp)) == b) Press(b);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      POINT sp{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &sp);
      D2D1_POINT_2F p = Point2F(sp.x * 96 / E.dpi, sp.y * 96 / E.dpi);
      if (!In(RectF(CROP_X, CROP_Y, CROP_X + CROP, CROP_Y + CROP), p)) p = CropCenter();
      ZoomAt(E.zoom * (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.1f : 1 / 1.1f), p);
      return 0;
    }
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT cp;
        GetCursorPos(&cp);
        ScreenToClient(hwnd, &cp);
        D2D1_POINT_2F p = Point2F(cp.x * 96 / E.dpi, cp.y * 96 / E.dpi);
        bool crop = In(RectF(CROP_X, CROP_Y, CROP_X + CROP, CROP_Y + CROP), p);
        SetCursor(LoadCursor(nullptr, crop ? IDC_SIZEALL : (ButtonAt(p) >= 0 || OnSlider(p)) ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      break;
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) E.result = 2;
      else if (wp == VK_RETURN) E.result = 1;
      return 0;
    case WM_CLOSE:
      E.result = 2;
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

bool SavePng(IWICBitmapSource* src, const std::wstring& file) {
  IWICImagingFactory* wic = Wic();
  ComPtr<IWICStream> st;
  ComPtr<IWICBitmapEncoder> enc;
  ComPtr<IWICBitmapFrameEncode> fr;
  ComPtr<IWICFormatConverter> conv;
  UINT w = 0, h = 0;
  src->GetSize(&w, &h);
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  return SUCCEEDED(wic->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
         SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
         SUCCEEDED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
         SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h)) && SUCCEEDED(fr->SetPixelFormat(&fmt)) &&
         SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
         SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                    WICBitmapPaletteTypeMedianCut)) &&
         SUCCEEDED(fr->WriteSource(conv.Get(), nullptr)) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

// Keep the original next to the plugin (so editing again starts from it), bake the crop to picture.png.
void SaveEditor() {
  IWICImagingFactory* wic = Wic();
  std::wstring ext = PathFindExtensionW(E.srcPath.c_str()), srcName = L"picture-src" + ext, old = IniGet(L"source");
  if (_wcsicmp(E.srcPath.c_str(), (S.dir + srcName).c_str()) != 0) {
    if (!old.empty()) DeleteFileW((S.dir + old).c_str());
    if (!CopyFileW(E.srcPath.c_str(), (S.dir + srcName).c_str(), FALSE)) srcName.clear();
  }
  WICRect r = CropRect((UINT)E.w, (UINT)E.h, E.zoom, E.cx / E.w, E.cy / E.h);
  ComPtr<IWICBitmapClipper> clip;
  ComPtr<IWICBitmapScaler> sc;
  if (FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(E.src.Get(), &r)) ||
      FAILED(wic->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(clip.Get(), 512, 512, WICBitmapInterpolationModeFant)) ||
      !SavePng(sc.Get(), S.dir + L"picture.png")) {
    MessageBoxW(S.aeMain.load(), L"Couldn't save the picture into the plugin folder.", L"Wursi", MB_ICONWARNING);
    return;
  }
  wchar_t crop[96];
  swprintf_s(crop, L"%.4f,%.4f,%.4f", E.zoom, E.cx / E.w, E.cy / E.h);
  IniSet(L"picture", L"picture.png");
  IniSet(L"source", srcName);
  IniSet(L"crop", crop);
  LoadPicture();
}

void RemovePicture() {
  std::wstring pic = IniGet(L"picture"), src = IniGet(L"source");
  if (!pic.empty()) DeleteFileW((S.dir + pic).c_str());
  if (!src.empty()) DeleteFileW((S.dir + src).c_str());
  IniSet(L"picture", L"");
  IniSet(L"source", L"");
  IniSet(L"crop", L"");
  LoadPicture();
}

// Opens on the saved photo and crop (or asks for a photo first), runs until Save/Cancel/Remove.
void OpenEditor() {
  std::wstring source = IniGet(L"source"), pic = IniGet(L"picture"), start;
  float zoom = 1, nx = 0.5f, ny = 0.5f;
  if (!source.empty()) {
    start = S.dir + source;
    swscanf_s(IniGet(L"crop").c_str(), L"%f,%f,%f", &zoom, &nx, &ny);
  } else if (!pic.empty()) start = S.dir + pic;  // a picture from before the editor existed
  else start = PickImageFile(S.aeMain.load());
  if (start.empty()) return;

  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = EditorProc;
    wc.hInstance = S.inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WursiPictureEditor";
    registered = RegisterClassExW(&wc) != 0;
  }
  POINT cur;
  GetCursorPos(&cur);
  HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
  UINT dpiX = 96, dpiY = 96;
  GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
  E.dpi = (float)dpiX;
  DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  RECT rc{0, 0, (LONG)(EW * E.dpi / 96), (LONG)(EH * E.dpi / 96)};
  AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpiX);
  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(mon, &mi);
  int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
  int x = (mi.rcWork.left + mi.rcWork.right - ww) / 2, y = (mi.rcWork.top + mi.rcWork.bottom - wh) / 2;
  E.hwnd = CreateWindowExW(0, L"WursiPictureEditor", L"Wursi – wheel picture", style, x, y, ww, wh,
                           S.aeMain.load(), nullptr, S.inst, nullptr);
  if (!E.hwnd) return;
  BOOL dark = TRUE;
  DwmSetWindowAttribute(E.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
  RECT cr;
  GetClientRect(E.hwnd, &cr);
  if (FAILED(S.d2d->CreateHwndRenderTarget(
          RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, PixelFormat(), E.dpi, E.dpi),
          HwndRenderTargetProperties(E.hwnd, SizeU(cr.right, cr.bottom)), &E.rt))) {
    DestroyWindow(E.hwnd);
    E = Editor();
    return;
  }
  E.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  E.rt->CreateSolidColorBrush(ColorF(0), &E.brush);
  auto font = [](float size, DWRITE_FONT_WEIGHT wgt, DWRITE_TEXT_ALIGNMENT align) {
    ComPtr<IDWriteTextFormat> f;
    S.dw->CreateTextFormat(L"Inter", nullptr, wgt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    f->SetTextAlignment(align);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return f;
  };
  E.fTitle = font(16, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
  E.fHint = font(12, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
  E.fBtn = font(13, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  if (!LoadSource(start, zoom, nx, ny)) {
    DestroyWindow(E.hwnd);
    E = Editor();
    return;
  }
  ShowWindow(E.hwnd, SW_SHOW);
  SetForegroundWindow(E.hwnd);
  while (!E.result && !S.quit) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
  }
  int result = E.result;
  if (result == 1) SaveEditor();
  else if (result == 3) RemovePicture();
  DestroyWindow(E.hwnd);
  E = Editor();
  if (HWND ae = S.aeMain.load()) SetForegroundWindow(ae);
  S.wantOpen = S.wantRelease = S.wantClick = S.wantClose = S.wantRight = false;  // input that arrived meanwhile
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
  S.fSlice = Font(15, false);
  S.fHub = Font(17, false);
  S.fBub = Font(12, true);
  S.fPill = Font(13, true);
  S.fPill->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  S.memDC = CreateCompatibleDC(nullptr);
  S.dir = ModuleDir();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // WIC and the file dialog
  LoadLogo();
  LoadPicture();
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
    for (int j = 0; j < S.wheel->slices[s].count; j++)
      for (bool dark : {false, DARK_ON_ACTIVE}) {
        const char* src = S.wheel->slices[s].items[j].icon;
        if (!src) continue;
        bool have = false;
        for (auto& e : S.icons) have |= e.src == src && e.dark == dark && e.px == px;
        if (!have) return IconBitmap(src, px, dark), true;
      }
  return false;
}

void Icon(const char* src, float x, float y, float size, bool dark) {
  ID2D1Bitmap* bmp = IconBitmap(src, (int)lroundf(size * S.k), dark);
  if (!bmp) return;
  S.cur->DrawBitmap(bmp, RectF(x - size / 2, y - size / 2, x + size / 2, y + size / 2), 1,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

ID2D1SolidColorBrush* Brush(UINT32 rgb, float a = 1) {
  S.brush->SetColor(ColorF(rgb, a));
  return S.brush.Get();
}

void Text(const wchar_t* s, IDWriteTextFormat* f, float x, float y, float halfW, UINT32 rgb) {
  S.cur->DrawText(s, (UINT32)wcslen(s), f, RectF(x - halfW, y - 12, x + halfW, y + 12), Brush(rgb),
                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

ComPtr<ID2D1PathGeometry> Arc(float a0, float a1, float r) {
  ComPtr<ID2D1PathGeometry> g;
  ComPtr<ID2D1GeometrySink> k;
  S.d2d->CreatePathGeometry(&g);
  g->Open(&k);
  k->BeginFigure(Polar(r, a0), D2D1_FIGURE_BEGIN_HOLLOW);
  k->AddArc(ArcSegment(Polar(r, a1), SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
  k->EndFigure(D2D1_FIGURE_END_OPEN);
  k->Close();
  return g;
}

// A ring segment from angle a0 to a1 (clockwise), with a straight gap of `gap` px on each side (half each) so
// neighbours are parted by an even channel, like separators, instead of a wedge that thins toward the centre.
ComPtr<ID2D1PathGeometry> GapSector(float a0, float a1, float rIn, float rOut, float gap) {
  float gi = gap / 2 / rIn, go = gap / 2 / rOut;
  ComPtr<ID2D1PathGeometry> g;
  ComPtr<ID2D1GeometrySink> k;
  S.d2d->CreatePathGeometry(&g);
  g->Open(&k);
  k->BeginFigure(Polar(rIn, a0 + gi), D2D1_FIGURE_BEGIN_FILLED);
  k->AddLine(Polar(rOut, a0 + go));
  k->AddArc(ArcSegment(Polar(rOut, a1 - go), SizeF(rOut, rOut), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                       a1 - a0 - 2 * go > PI ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
  k->AddLine(Polar(rIn, a1 - gi));
  k->AddArc(ArcSegment(Polar(rIn, a0 + gi), SizeF(rIn, rIn), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                       a1 - a0 - 2 * gi > PI ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
  k->EndFigure(D2D1_FIGURE_END_CLOSED);
  k->Close();
  return g;
}

void BuildGeometry() {
  const Wheel* w = S.wheel;
  float ang = SliceAng(w), sep = w->count > 1 ? SEP_W : 0;
  S.geo.assign(w->count, SliceGeo());
  for (int s = 0; s < w->count; s++) {
    SliceGeo& g = S.geo[s];
    float a0 = SliceAngle(s) - ang / 2, a1 = a0 + ang, gr = sep / 2 / R_RIM;
    g.rest = GapSector(a0, a1, R_IN, R_OUT, sep);
    g.active = GapSector(a0, a1, R_IN, R_ACTIVE, sep);
    g.rim = Arc(a0 + gr, a1 - gr, R_RIM);
    const Slice& sl = w->slices[s];
    if (sl.grid || !sl.count) continue;
    float h = SubStep(s) / 2, b0 = SubAngle(s, 0) - h, b1 = SubAngle(s, sl.count - 1) + h, pad = 6 / R_SUB_OUT;
    g.band = GapSector(b0 - pad, b1 + pad, R_SUB_IN - 6, R_SUB_OUT + 6, 0);
    for (int j = 0; j < sl.count; j++) {
      float c = SubAngle(s, j);
      g.sub.push_back(GapSector(c - h, c + h, R_SUB_IN, R_SUB_OUT, SUB_GAP));
    }
  }
}

void SetWheel(int ctx) {
  S.wheel = &config::WheelFor(ctx);
  S.level.assign(S.wheel->count, 0.f);
  S.pending = -1;
  S.slice = S.item = -1;
  BuildGeometry();
  S.baseOk = false;
}

// The hub's backdrop: the picture (current GIF frame) dimmed so a name reads over it, or the logo faintly; and its ring.
void DrawHubBack() {
  ID2D1RenderTarget* rt = S.cur;
  rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), Brush(C_HUB));
  if (!S.frames.empty()) {  // profile-picture style: cover-fit, cropped to the hub circle
    ID2D1Bitmap* pic = S.frames[S.frame].Get();
    D2D1_SIZE_F z = pic->GetSize();
    float f = 2 * R_HUB / std::min(z.width, z.height);
    D2D1_MATRIX_3X2_F m = Matrix3x2F::Translation(-z.width / 2, -z.height / 2) * Matrix3x2F::Scale(f, f);
    ComPtr<ID2D1BitmapBrush1> hq;
    ComPtr<ID2D1BitmapBrush> pb;
    // GIF frames are already hub-sized: linear is enough and much cheaper per frame than HQ cubic.
    D2D1_BITMAP_BRUSH_PROPERTIES1 bp = BitmapBrushProperties1(
        D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
        S.frames.size() > 1 ? D2D1_INTERPOLATION_MODE_LINEAR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    ComPtr<ID2D1DeviceContext> dc;
    if (SUCCEEDED(rt->QueryInterface(IID_PPV_ARGS(&dc))) && SUCCEEDED(dc->CreateBitmapBrush(pic, &bp, nullptr, &hq)))
      pb = hq;
    else rt->CreateBitmapBrush(pic, &pb);
    if (pb) {
      pb->SetTransform(m);
      rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), pb.Get());
    }
    rt->FillEllipse(Ellipse(Point2F(), R_HUB, R_HUB), Brush(0, 0.55f));
  } else if (S.logo) {
    D2D1_SIZE_F z = S.logo->GetSize();
    float f = LOGO_BOX / std::max(z.width, z.height), w = z.width * f, h = z.height * f;
    rt->DrawBitmap(S.logo.Get(), RectF(-w / 2, -h / 2, w / 2, h / 2), 0.22f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  }
  rt->DrawEllipse(Ellipse(Point2F(), R_HUBRING, R_HUBRING), Brush(C_HUBRING), HUBRING_W);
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

// Ease preview in the hub: the graph (fitted to its value range, so overshoots show), handles on a two-key ease, a
// dot playing it on a loop and a bar moving with the value.
void DrawEaseGraph(const std::vector<config::Key>& k, double now) {
  ID2D1RenderTarget* rt = S.cur;
  rt->FillEllipse(Ellipse(Point2F(), R_HUB - 1, R_HUB - 1), Brush(C_HUB, 0.85f));  // the picture steps back
  float lo = 0, hi = 1;
  for (int i = 0; i <= 40; i++) {  // sampled: the curve may swing past its keys between them
    float v = EaseAt(k, i / 40.f);
    lo = std::min(lo, v), hi = std::max(hi, v);
  }
  const float L = -44, R = 44, B = 16, T = -38;
  auto P = [&](float x, float y) { return Point2F(L + (R - L) * x, B + (T - B) * (y - lo) / (hi - lo)); };
  rt->DrawLine(P(0, 0), P(1, 0), Brush(0xFFFFFF, 0.12f), 1);
  rt->DrawLine(P(0, 1), P(1, 1), Brush(0xFFFFFF, 0.12f), 1);
  ComPtr<ID2D1PathGeometry> g;
  ComPtr<ID2D1GeometrySink> sk;
  S.d2d->CreatePathGeometry(&g);
  g->Open(&sk);
  sk->BeginFigure(P(k[0].t, k[0].v), D2D1_FIGURE_BEGIN_HOLLOW);
  for (size_t i = 0; i + 1 < k.size(); i++) {
    if (k[i].outType == 2) {
      sk->AddLine(P(k[i + 1].t, k[i].v)), sk->AddLine(P(k[i + 1].t, k[i + 1].v));
      continue;
    }
    D2D1_POINT_2F p[4];
    Segment(k[i], k[i + 1], p);
    sk->AddBezier(BezierSegment(P(p[1].x, p[1].y), P(p[2].x, p[2].y), P(p[3].x, p[3].y)));
    if (k.size() == 2) {  // a single curve: show its handles, like a graph editor
      rt->DrawLine(P(p[0].x, p[0].y), P(p[1].x, p[1].y), Brush(C_ACTIVE, 0.8f), 1.5f);
      rt->DrawLine(P(p[3].x, p[3].y), P(p[2].x, p[2].y), Brush(C_ACTIVE, 0.8f), 1.5f);
      rt->FillEllipse(Ellipse(P(p[1].x, p[1].y), 3.5f, 3.5f), Brush(C_ACTIVE));
      rt->FillEllipse(Ellipse(P(p[2].x, p[2].y), 3.5f, 3.5f), Brush(C_ACTIVE));
    }
  }
  sk->EndFigure(D2D1_FIGURE_END_OPEN);
  sk->Close();
  rt->DrawGeometry(g.Get(), Brush(0xFFFFFF), 2.5f);
  for (size_t i = 1; i + 1 < k.size(); i++) rt->FillEllipse(Ellipse(P(k[i].t, k[i].v), 2.5f, 2.5f), Brush(0xFFFFFF));
  // ponytail: preview loops 1 s of motion + 0.4 s rest; tie it to the real key spacing if that's ever wanted.
  float x = Clamp01((float)fmod((now - S.itemAt) / 1000.0, 1.4)), y = EaseAt(k, x);
  rt->FillEllipse(Ellipse(P(x, y), 4.5f, 4.5f), Brush(0xFFFFFF));
  rt->DrawLine(Point2F(-30, 50), Point2F(30, 50), Brush(0xFFFFFF, 0.18f), 2);
  rt->FillEllipse(Ellipse(Point2F(-30 + 60 * std::max(-0.2f, std::min(1.2f, y)), 50), 4, 4), Brush(C_ACTIVE));
  const Slice& sl = S.wheel->slices[S.slice];
  Text(sl.count ? sl.items[S.item].label : sl.label, S.fBub.Get(), 0, 33, 64, 0xE4E4EA);
}

// The hub's words: the context's name, or the hovered slice's ("← Create" when its tools are out: back to the wheel);
// over an ease tool, its curve instead.
void DrawHubLabel(double now) {
  if (const std::vector<config::Key>* k = HoveredCurve()) return DrawEaseGraph(*k, now);
  if (S.slice >= 0 && S.wheel->slices[S.slice].count) {
    Text(L"←", S.fBub.Get(), 0, -17, 30, 0xB4B4BC);
    Text(S.wheel->slices[S.slice].label, S.fHub.Get(), 0, 6, 70, 0xFFFFFF);
  } else Text(S.slice >= 0 ? S.wheel->slices[S.slice].label : S.ctx.name, S.fHub.Get(), 0, 0, 70, 0xFFFFFF);
}

// Opacity and outward slide of tool j while the current slice's tools unfold (staggered).
float SubReveal(int j, double now) { return EaseOut((float)((now - S.subAt - j * T_SUB_STAGGER) / T_SUB)); }

void DrawTools(double now) {
  ID2D1RenderTarget* rt = S.cur;
  const Slice& sl = S.wheel->slices[S.slice];
  if (!sl.count) return;
  D2D1_MATRIX_3X2_F base;
  rt->GetTransform(&base);
  if (!S.layer) rt->CreateLayer(nullptr, &S.layer);
  auto fade = [&](float t, const D2D1_RECT_F& bounds) {
    if (t < 1 && S.layer) rt->PushLayer(LayerParameters(bounds, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                        IdentityMatrix(), t), S.layer.Get());
  };
  if (sl.grid) {
    float t = SubReveal(0, now);
    D2D1_POINT_2F pc = PanelCenter(S.wheel, S.slice);
    D2D1_RECT_F box = RectF(pc.x - PANEL / 2, pc.y - PANEL / 2, pc.x + PANEL / 2, pc.y + PANEL / 2);
    fade(t, box);
    D2D1_ROUNDED_RECT panel = RoundedRect(box, 14, 14);
    rt->FillRoundedRectangle(panel, Brush(C_PANEL));
    rt->DrawRoundedRectangle(panel, Brush(C_PANELLINE), 1.5f);
    for (int j = 0; j < sl.count; j++) {
      D2D1_POINT_2F c = TileCenter(S.slice, j);
      bool on = j == S.item;
      D2D1_ROUNDED_RECT tile = RoundedRect(RectF(c.x - TILE / 2, c.y - TILE / 2, c.x + TILE / 2, c.y + TILE / 2), 10, 10);
      rt->FillRoundedRectangle(tile, Brush(on ? C_ACTIVE : C_BUB));
      rt->DrawRoundedRectangle(tile, Brush(C_BUBLINE), 2);
      Icon(sl.items[j].icon, c.x, c.y, 20, on && DARK_ON_ACTIVE);
    }
    if (t < 1 && S.layer) rt->PopLayer();
    return;
  }
  const SliceGeo& g = S.geo[S.slice];
  float tb = SubReveal(0, now);
  D2D1_RECT_F bb{};
  g.band->GetBounds(nullptr, &bb);
  fade(tb, bb);
  rt->FillGeometry(g.band.Get(), Brush(C_BORDER));
  if (tb < 1 && S.layer) rt->PopLayer();
  float rc = (R_SUB_IN + R_SUB_OUT) / 2;
  for (int j = 0; j < sl.count; j++) {
    float t = SubReveal(j, now);
    if (t <= 0) continue;
    float a = SubAngle(S.slice, j);
    D2D1_POINT_2F off = Polar(-16 * (1 - t), a);  // slides out from the wheel as it appears
    rt->SetTransform(Matrix3x2F::Translation(off.x, off.y) * base);
    D2D1_RECT_F ib{};
    g.sub[j]->GetBounds(nullptr, &ib);
    fade(t, ib);
    bool on = j == S.item;
    rt->FillGeometry(g.sub[j].Get(), Brush(on ? C_ACTIVE : C_SUB));
    D2D1_POINT_2F c = Polar(rc, a);
    Icon(sl.items[j].icon, c.x, c.y - 11, 20, on && DARK_ON_ACTIVE);
    Text(sl.items[j].label, S.fBub.Get(), c.x, c.y + 13, 42, on ? C_DARK : C_TEXT);
    if (t < 1 && S.layer) rt->PopLayer();
    rt->SetTransform(base);
  }
}

// True when angles [b0, b1] reach within `cone` of direction `dir`.
bool Reaches(float b0, float b1, float dir, float cone) {
  float lo = Wrap(b0 - dir), hi = lo + (b1 - b0);
  return hi >= -cone && lo <= cone;
}

// The hint under the wheel: the hovered tool's description, else what is selected ("2 text layers"). It moves above
// the wheel when the open tools hang down where it would be.
void DrawPill() {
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
  ComPtr<IDWriteTextLayout> tl;
  if (FAILED(S.dw->CreateTextLayout(s, n, S.fPill.Get(), PILL_MAXW - 28, PILL_H, &tl))) return;
  DWRITE_TEXT_METRICS m{};
  tl->GetMetrics(&m);
  float w = std::min(PILL_MAXW, m.width + 28), y = above ? -PILL_Y : PILL_Y;
  D2D1_ROUNDED_RECT r = RoundedRect(RectF(-w / 2, y - PILL_H / 2, w / 2, y + PILL_H / 2), PILL_H / 2, PILL_H / 2);
  S.cur->FillRoundedRectangle(r, Brush(0x17171B, 0.94f));
  S.cur->DrawRoundedRectangle(r, Brush(tip ? C_PANELLINE : 0x34343B), 1.2f);
  S.cur->DrawTextLayout(Point2F(-(PILL_MAXW - 28) / 2, y - PILL_H / 2), tl.Get(), Brush(tip ? C_TEXT : 0xA8A8B2),
                       D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float OpenScale(double now) { return 0.86f + 0.14f * EaseOut((float)((now - S.openAt) / T_OPEN)); }
bool Animated() { return S.frames.size() > 1; }  // GIF hub: its frames are drawn live, not cached in the base

// One slice's fill (and its rim, fading out as it lights up), in the wheel's logical space.
bool DarkOn(UINT32 c) {
  return (0.2126f * ((c >> 16) & 0xFF) + 0.7152f * ((c >> 8) & 0xFF) + 0.0722f * (c & 0xFF)) / 255 > 0.42f;
}

void DrawSlice(int i, float t) {
  ID2D1RenderTarget* rt = S.cur;
  const Slice& sl = S.wheel->slices[i];
  UINT32 on = C_ACTIVE;
  rt->FillGeometry((t >= 0.5f ? S.geo[i].active : S.geo[i].rest).Get(), Brush(Mix(C_SLICE, on, t)));
  if (t < 1 && S.rimBrush) {
    S.rimBrush->SetOpacity(1 - t);
    rt->DrawGeometry(S.geo[i].rim.Get(), S.rimBrush.Get(), RIM_W);
  }
  D2D1_POINT_2F c = Polar(R_CONTENT, SliceAngle(i));
  float half = std::min(64.f, R_CONTENT * sinf(SliceAng(S.wheel) / 2) - 3);  // fits the slice's width there
  UINT32 ink = Mix(C_TEXT, DarkOn(on) ? 0x0A0A0A : 0xFFFFFF, t);
  if (sl.icon) Icon(sl.icon, c.x, c.y, 34, t >= 0.5f && DarkOn(on));  // an ease: just its graph (the hub names it)
  else Text(sl.label, half < 50 ? S.fBub.Get() : S.fSlice.Get(), c.x, c.y, half, ink);
}

D2D1_MATRIX_3X2_F WheelSpace(float k) { return Matrix3x2F::Scale(k, k) * Matrix3x2F::Translation(S.cx, S.cy); }

// The wheel with nothing hovered, into S.base (same pixel size as the window surface).
void BuildBase() {
  S.baseOk = false;
  if (!S.base && FAILED(S.rt->CreateCompatibleRenderTarget(SizeF((float)S.w, (float)S.h), &S.base))) return;
  if (!S.rimBrush) {
    D2D1_GRADIENT_STOP stops[] = {{0, ColorF(C_ACTIVE)}, {0.5f, ColorF(Shade(C_ACTIVE, 0.55f))},
                                  {1, ColorF(Shade(C_ACTIVE, 0.28f))}};
    ComPtr<ID2D1GradientStopCollection> sc;
    S.rt->CreateGradientStopCollection(stops, 3, &sc);
    if (sc) S.rt->CreateLinearGradientBrush(LinearGradientBrushProperties(Point2F(0, -R_RIM), Point2F(0, R_RIM)),
                                            sc.Get(), &S.rimBrush);
  }
  S.cur = S.base.Get();
  S.base->BeginDraw();
  S.base->SetTransform(Matrix3x2F::Identity());
  S.base->Clear(ColorF(0, 0));
  S.base->SetTransform(WheelSpace(S.k));
  S.base->FillEllipse(Ellipse(Point2F(), R_BORDER, R_BORDER), Brush(C_BORDER));
  for (int i = 0; i < S.wheel->count; i++) DrawSlice(i, 0);
  if (!Animated()) DrawHubBack();
  S.baseOk = SUCCEEDED(S.base->EndDraw());
  S.cur = S.rt.Get();
}

void Draw(double now) {
  if (!S.baseOk) BuildBase();
  ID2D1DCRenderTarget* rt = S.rt.Get();
  ComPtr<ID2D1Bitmap> base;
  if (S.baseOk) S.base->GetBitmap(&base);
  rt->BeginDraw();
  rt->SetTransform(Matrix3x2F::Identity());
  rt->Clear(ColorF(0, 0));
  float os = OpenScale(now);
  if (base) {  // opening: the cached wheel scaled up into place (soft for those few frames); then copied 1:1
    rt->SetTransform(Matrix3x2F::Scale(os, os, Point2F(S.cx, S.cy)));
    rt->DrawBitmap(base.Get(), RectF(0, 0, (float)S.w, (float)S.h), 1,
                   os < 1 ? D2D1_BITMAP_INTERPOLATION_MODE_LINEAR : D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
  }
  rt->SetTransform(WheelSpace(S.k * os));
  for (int i = 0; i < S.wheel->count; i++)
    if (S.level[i] > 0 || !base) DrawSlice(i, S.level[i]);
  if (Animated() || !base) DrawHubBack();
  DrawHubLabel(now);
  if (S.slice >= 0) DrawTools(now);
  DrawPill();
  rt->EndDraw();
  GdiFlush();
}

// Next GIF frame while nothing else moves: repaint just the hub over the plain border colour around it (the slices
// start at R_IN), so the rest of the wheel isn't redrawn.
void DrawHubFrame() {
  ID2D1DCRenderTarget* rt = S.rt.Get();
  rt->BeginDraw();
  rt->SetTransform(WheelSpace(S.k));
  rt->FillEllipse(Ellipse(Point2F(), R_IN - 6, R_IN - 6), Brush(C_BORDER));
  DrawHubBack();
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
  double now = Now();
  Draw(now);
  Push(nullptr, (BYTE)lroundf(255 * EaseOut((float)((now - S.openAt) / T_OPEN * 1.6))));
}

void PresentHubFrame() {
  DrawHubFrame();
  float r = (R_IN - 5) * S.k;
  RECT dirty{(LONG)floorf(S.cx - r), (LONG)floorf(S.cy - r), (LONG)ceilf(S.cx + r), (LONG)ceilf(S.cy + r)};
  Push(&dirty);
}

// Advance the hover fades; true while anything is still moving (opening, fades, tools unfolding).
bool Animate() {
  double now = Now();
  float dt = (float)std::min(50.0, now - S.lastAnim);
  S.lastAnim = now;
  bool moving = now - S.openAt < T_OPEN;
  for (int i = 0; i < S.wheel->count; i++) {
    float target = i == S.slice ? 1.f : 0.f, step = dt / T_HOVER, &l = S.level[i];
    l = l < target ? std::min(target, l + step) : std::max(target, l - step);
    moving |= l != target;
  }
  if (S.slice >= 0) {
    int n = std::max(1, S.wheel->slices[S.slice].count);
    moving |= now - S.subAt < T_SUB + (n - 1) * T_SUB_STAGGER;
    moving |= HoveredCurve() != nullptr;  // the hub's ease preview plays
  }
  return moving;
}

// Pointer in logical units relative to the wheel centre. On the ring: that slice (a tool-less slice is its own
// action). Outside it: the slice stays (so its tools in the outer ring can be reached) and the tool under the pointer.
void Hover(float x, float y, bool force = false) {
  float d = hypotf(x, y), a = atan2f(y, x);
  int slice = S.slice, item = -1;
  if (d < R_HUBRING + HUBRING_W) slice = -1;
  else if (d <= R_BORDER) slice = SliceAt(a);
  else if (slice < 0 || !S.wheel->slices[slice].count) slice = SliceAt(a);  // nothing out there to keep it for
  if (slice >= 0) {
    const Slice& sl = S.wheel->slices[slice];
    item = !sl.count ? 0 : d > R_BORDER ? ItemAt(slice, x, y) : -1;
  }
  // Flick filter: crossing a slice on the way somewhere else (fast, on the ring) doesn't light it.
  if (!force && slice != S.slice && slice >= 0 && d <= R_BORDER && S.speed > FLICK_SPEED) {
    if (S.pending != slice) S.pending = slice, S.pendingAt = Now();
    if (Now() - S.pendingAt < FLICK_DWELL) return;
  }
  S.pending = -1;
  if (slice != S.slice) {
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

bool Open(POINT cur) {
  if (!Init(S.inst)) return false;
  HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
  UINT dpiX = 96, dpiY = 96;
  GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
  S.k = dpiX / 96.0f * S.cfg.scale;
  // ponytail: fixed surface covers every wheel's outer ring and panels (~2 MB at 100% DPI, scale 0.7).
  if (!Resize((int)ceilf((S.maxX - S.minX) * S.k) + 2, (int)ceilf((S.maxY - S.minY) * S.k) + 2)) return false;
  int ox = (int)ceilf(-S.minX * S.k) + 1, oy = (int)ceilf(-S.minY * S.k) + 1;
  S.cx = (float)ox, S.cy = (float)oy;

  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(mon, &mi);
  const RECT& wa = mi.rcWork;
  // Keep the wheel itself (not the whole surface) on screen; the outer ring may run off an edge.
  int r = (int)ceilf(R_BORDER * S.k);
  int x = std::max((int)wa.left + r, std::min((int)cur.x, (int)wa.right - r));
  int y = std::max((int)wa.top + r, std::min((int)cur.y, (int)wa.bottom - r));
  if (x != cur.x || y != cur.y) SetCursorPos(x, y);  // keep the pointer on the hub
  S.pos = {x - ox, y - oy};

  if (config::Load(S.dir)) {  // layout.txt changed: wheels, bounds and cached icons are new
    S.icons.clear();
    ComputeBounds();
    if (!Resize((int)ceilf((S.maxX - S.minX) * S.k) + 2, (int)ceilf((S.maxY - S.minY) * S.k) + 2)) return false;
    ox = (int)ceilf(-S.minX * S.k) + 1, oy = (int)ceilf(-S.minY * S.k) + 1;
    S.cx = (float)ox, S.cy = (float)oy, S.pos = {x - ox, y - oy};
  }
  PullContext();
  SetWheel(S.ctx.ctx);
  S.browsed = false;
  S.speed = 0, S.moveAt = Now(), S.movePt = cur;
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
// nor beeps (Alt+letter with no matching menu). Esc closes an open wheel. Hooks only set flags; Tick() acts.
LRESULT CALLBACK KeyHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION) {
    const KBDLLHOOKSTRUCT* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    bool press = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    if (k->vkCode == S.cfg.vk) {
      if (press && !S.down && ModsMatch() && !Down(VK_LBUTTON) && !Down(VK_RBUTTON) && AeActive()) {
        S.down = true;
        S.downTick = GetTickCount();
        S.wantOpen = true;
        return 1;
      }
      if (S.down) {  // autorepeat and the release of a press the wheel owns
        if (!press) S.down = false, S.wantRelease = true;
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
    else if (wp == WM_RBUTTONDOWN) S.rightPt = m->pt, S.rightCtrl = Down(VK_CONTROL), S.wantRight = true;
    else if (wp == WM_MBUTTONDOWN) S.wantClose = true;
    return 1;
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

void HoverAt(POINT p, bool force = false) { Hover((p.x - S.pos.x - S.cx) / S.k, (p.y - S.pos.y - S.cy) / S.k, force); }

// Left click at screen point p: a tool (or tool-less slice) fires; the hub or empty space outside closes; a slice
// with tools just shows them.
void Click(POINT p) {
  HoverAt(p, true);
  float d = hypotf(p.x - S.pos.x - S.cx, p.y - S.pos.y - S.cy) / S.k;
  if (S.item >= 0) Fire();
  else if (d < R_HUBRING + HUBRING_W || d > R_BORDER) Close();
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
    S.wantRelease = S.wantClose = S.wantClick = S.wantRight = false;
    return;
  }
  if (S.wantRight) {  // Ctrl+right-click on the hub = picture editor; any other right-click = close
    S.wantRight = false;
    float d = hypotf(S.rightPt.x - S.pos.x - S.cx, S.rightPt.y - S.pos.y - S.cy) / S.k;
    bool hub = d < R_HUBRING + HUBRING_W;
    Close();
    if (hub && S.rightCtrl) OpenEditor();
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
    if (!S.browsed && S.ctx.ctx != was) SetWheel(S.ctx.ctx), S.openAt = Now() - T_OPEN / 2;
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
  Hover((float)atof(argv[2]), (float)atof(argv[3]));
  double t = env("WURSI_T", 10000);
  S.openAt = S.subAt = Now() - t;
  for (int i = 0; i < S.wheel->count; i++) S.level[i] = i == S.slice ? std::min(1.f, (float)t / T_HOVER) : 0.f;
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
