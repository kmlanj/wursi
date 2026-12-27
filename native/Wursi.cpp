// Wursi AEGP: hold the hotkey -> radial wheel at the cursor -> release/click a tool -> Wursi.run(id) in wursi.jsx.
// The wheel runs on its own thread (Overlay.cpp) so it opens instantly even while AE is busy; the chosen action is
// handed to AE's idle hook, and all AE work happens in wursi.jsx (one undo group per action).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include "AEConfig.h"
#include "AE_GeneralPlug.h"
#include "SPBasic.h"
#include "Overlay.h"
#include "Layout.h"

namespace {
SPBasicSuite* g_basic = nullptr;
AEGP_PluginID g_id = 0;
AEGP_RegisterSuite5* g_reg = nullptr;
AEGP_UtilitySuite6* g_util = nullptr;
AEGP_MemorySuite1* g_mem = nullptr;
AEGP_ItemSuite9* g_item = nullptr;
AEGP_CompSuite12* g_comp = nullptr;
AEGP_LayerSuite9* g_layer = nullptr;
AEGP_FootageSuite5* g_footage = nullptr;
AEGP_CollectionSuite2* g_coll = nullptr;

HINSTANCE g_inst = nullptr;
bool g_haveMain = false;
std::wstring g_dir;     // folder holding Wursi.aex, wursi.jsx, wursi.ini
std::string g_jsx;      // wursi.jsx path, UTF-8, forward slashes, quote-escaped
FILETIME g_jsxTime{};   // reload wursi.jsx when it changes (live edits without restarting AE)
// Action id from the overlay thread, copied: its layout (and so the string) may be reloaded before AE gets to it.
SRWLOCK g_pendingLock = SRWLOCK_INIT;
std::string g_pending;
std::atomic<bool> g_wantCtx{false};           // the wheel is opening: refresh the context on this idle
bool g_debug = false;

// wursi.ini debug=1 -> %TEMP%\wursi.log
void Log(const char* fmt, ...) {
  if (!g_debug) return;
  char buf[1024];
  va_list a;
  va_start(a, fmt);
  vsnprintf(buf, sizeof(buf), fmt, a);
  va_end(a);
  wchar_t path[MAX_PATH];
  GetTempPathW(MAX_PATH, path);
  wcscat_s(path, L"wursi.log");
  FILE* f = nullptr;
  if (_wfopen_s(&f, path, L"a") == 0 && f) {
    fprintf(f, "%lu %s\n", GetTickCount(), buf);
    fclose(f);
  }
}

std::string Utf8(const std::wstring& w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
  return s;
}

overlay::Config LoadConfig() {
  std::wstring ini = g_dir + L"wursi.ini";
  overlay::Config c{VK_SPACE, false, false, false, 250, 0.7f};
  wchar_t buf[64];
  GetPrivateProfileStringW(L"wheel", L"hotkey", L"Shift+Space", buf, 64, ini.c_str());
  std::wstring key, s = std::wstring(buf) + L"+";
  for (size_t a = 0, b; (b = s.find(L'+', a)) != std::wstring::npos; a = b + 1) {
    std::wstring t = s.substr(a, b - a);
    if (!_wcsicmp(t.c_str(), L"Ctrl")) c.ctrl = true;
    else if (!_wcsicmp(t.c_str(), L"Shift")) c.shift = true;
    else if (!_wcsicmp(t.c_str(), L"Alt")) c.alt = true;
    else key = t;
  }
  if (key.empty() || !_wcsicmp(key.c_str(), L"Space")) c.vk = VK_SPACE;
  else if (!_wcsicmp(key.c_str(), L"Tab")) c.vk = VK_TAB;
  else if (key == L"`" || !_wcsicmp(key.c_str(), L"Tilde")) c.vk = VK_OEM_3;
  else if ((key[0] == L'F' || key[0] == L'f') && key.size() > 1) c.vk = VK_F1 + _wtoi(key.c_str() + 1) - 1;
  else if (key.size() == 1) c.vk = towupper(key[0]);  // A-Z, 0-9
  c.holdMs = GetPrivateProfileIntW(L"wheel", L"holdMs", 250, ini.c_str());
  GetPrivateProfileStringW(L"wheel", L"scale", L"0.7", buf, 64, ini.c_str());
  c.scale = (float)_wtof(buf);
  if (c.scale < 0.3f || c.scale > 3.0f) c.scale = 0.7f;
  g_debug = GetPrivateProfileIntW(L"wheel", L"debug", 0, ini.c_str()) != 0;
  return c;
}

// ---------- selection context ----------
// What the selection is, for the wheel: the context (Layout.h), the hub's name and a detail line. Keyframes beat
// masks beat effects beat layers, since selecting those also leaves their layer selected.
struct Kind { int ctx; const wchar_t* name; const wchar_t* noun; };
enum { K_TEXT, K_SHAPE, K_SOLID, K_PRECOMP, K_CAMERA, K_LIGHT, K_NULL, K_ADJUST, K_FOOTAGE, K_OTHER };
const Kind kKinds[] = {
  {CTX_TEXT, L"Text", L"text layer"},   {CTX_SHAPE, L"Shape", L"shape layer"}, {CTX_SOLID, L"Solid", L"solid"},
  {CTX_PRECOMP, L"Precomp", L"precomp"}, {CTX_CAMERA, L"Camera", L"camera"},   {CTX_CAMERA, L"Light", L"light"},
  {CTX_LAYER, L"Null", L"null"},        {CTX_LAYER, L"Adjustment", L"adjustment layer"},
  {CTX_LAYER, L"Footage", L"footage layer"}, {CTX_LAYER, L"Layer", L"layer"},
};

int KindOf(AEGP_LayerH L) {
  AEGP_ObjectType t = AEGP_ObjectType_NONE;
  AEGP_LayerFlags f = 0;
  g_layer->AEGP_GetLayerObjectType(L, &t);
  g_layer->AEGP_GetLayerFlags(L, &f);
  if (t == AEGP_ObjectType_TEXT) return K_TEXT;
  if (t == AEGP_ObjectType_VECTOR) return K_SHAPE;
  if (t == AEGP_ObjectType_CAMERA) return K_CAMERA;
  if (t == AEGP_ObjectType_LIGHT) return K_LIGHT;
  if (f & AEGP_LayerFlag_NULL_LAYER) return K_NULL;
  if (f & AEGP_LayerFlag_ADJUSTMENT_LAYER) return K_ADJUST;
  AEGP_ItemH src = nullptr;
  AEGP_ItemType it = AEGP_ItemType_NONE;
  if (t != AEGP_ObjectType_AV || g_layer->AEGP_GetLayerSourceItem(L, &src) || !src || g_item->AEGP_GetItemType(src, &it))
    return K_OTHER;
  if (it == AEGP_ItemType_COMP) return K_PRECOMP;
  AEGP_FootageH ft = nullptr;
  AEGP_FootageSignature sig = AEGP_FootageSignature_NONE;
  if (it == AEGP_ItemType_FOOTAGE && !g_footage->AEGP_GetMainFootageFromItem(src, &ft) && ft &&
      !g_footage->AEGP_GetFootageSignature(ft, &sig) && sig == AEGP_FootageSignature_SOLID)
    return K_SOLID;
  return K_FOOTAGE;
}

std::wstring Count(unsigned n, const wchar_t* noun) {
  return std::to_wstring(n) + L" " + noun + (n == 1 ? L"" : L"s");
}

void UpdateContext() {  // when the wheel opens: always answers, so the wheel knows AE replied
  int ctx = CTX_NONE;
  std::wstring name = L"No comp", detail = L"Open a composition";
  AEGP_ItemH item = nullptr;
  AEGP_ItemType type = AEGP_ItemType_NONE;
  AEGP_CompH comp = nullptr;
  AEGP_Collection2H coll = nullptr;
  if (!g_item->AEGP_GetActiveItem(&item) && item && !g_item->AEGP_GetItemType(item, &type) &&
      type == AEGP_ItemType_COMP && !g_comp->AEGP_GetCompFromItem(item, &comp) && comp &&
      !g_comp->AEGP_GetNewCollectionFromCompSelection(g_id, comp, &coll) && coll) {
    A_u_long n = 0;
    unsigned keys = 0, masks = 0, effects = 0, layers = 0;
    int kind = -1;
    g_coll->AEGP_GetCollectionNumItems(coll, &n);
    for (A_u_long i = 0; i < n; i++) {
      AEGP_CollectionItemV2 ci{};
      if (g_coll->AEGP_GetCollectionItemByIndex(coll, i, &ci)) continue;
      if (ci.type == AEGP_CollectionItemType_KEYFRAME) keys++;
      else if (ci.type == AEGP_CollectionItemType_MASK) masks++;
      else if (ci.type == AEGP_CollectionItemType_EFFECT) effects++;
      else if (ci.type == AEGP_CollectionItemType_LAYER) {
        int k = KindOf(ci.u.layer.layerH);
        kind = !layers++ || k == kind ? k : -2;  // -2: mixed kinds
      }
    }
    g_coll->AEGP_DisposeCollection(coll);
    if (keys) ctx = CTX_KEYS, name = L"Ease", detail = Count(keys, L"keyframe");
    else if (masks) ctx = CTX_MASK, name = L"Mask", detail = Count(masks, L"mask");
    else if (effects) ctx = CTX_EFFECT, name = L"Effect", detail = Count(effects, L"effect");
    else if (layers && kind >= 0) ctx = kKinds[kind].ctx, name = kKinds[kind].name, detail = Count(layers, kKinds[kind].noun);
    else if (layers) ctx = CTX_LAYER, name = L"Mixed", detail = Count(layers, L"layer");
    else name = L"Comp", detail = L"Nothing selected";
  }
  overlay::SetContext(ctx, name.c_str(), detail.c_str());
  Log("context %d %S / %S", ctx, name.c_str(), detail.c_str());
}

// Overlay thread: the wheel is opening, get the selection now rather than at the next poll.
void WantContext() {
  g_wantCtx = true;
  g_util->AEGP_CauseIdleRoutinesToBeCalled();
}

// Overlay thread -> AE: AEGP_CauseIdleRoutinesToBeCalled is the one AEGP call allowed from any thread.
void Fire(const char* id) {
  AcquireSRWLockExclusive(&g_pendingLock);
  g_pending = id;
  ReleaseSRWLockExclusive(&g_pendingLock);
  g_util->AEGP_CauseIdleRoutinesToBeCalled();
}

// Quote an id for a JS string literal (ids may hold Kease preset names: any character).
std::string JsString(const std::string& s) {
  std::string out = "'";
  for (char c : s) {
    if (c == '\\' || c == '\'') out += '\\';
    if (c == '\n' || c == '\r') continue;
    out += c;
  }
  return out + "'";
}

// AE can refuse the first script after launch ("Can not run a script while a modal dialog is waiting for response") though no
// dialog is open, then take the next one. So ask with a script that does nothing, without AE's error box, before an action.
bool ScriptsReady() {
  AEGP_MemHandle res = nullptr, err = nullptr;
  AEGP_ErrReportState state{};
  g_util->AEGP_StartQuietErrors(&state);
  g_util->AEGP_ExecuteScript(g_id, "'ok'", FALSE, &res, &err);
  g_util->AEGP_EndQuietErrors(FALSE, &state);
  bool ok = false;
  void* p = nullptr;
  if (res) {
    if (g_mem->AEGP_LockMemHandle(res, &p) == A_Err_NONE && p) {
      ok = !strcmp((char*)p, "ok");
      g_mem->AEGP_UnlockMemHandle(res);
    }
    g_mem->AEGP_FreeMemHandle(res);
  }
  if (err) g_mem->AEGP_FreeMemHandle(err);
  return ok;
}

void RunAction(const std::string& id) {
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  GetFileAttributesExW((g_dir + L"wursi.jsx").c_str(), GetFileExInfoStandard, &fa);
  bool changed = CompareFileTime(&fa.ftLastWriteTime, &g_jsxTime) != 0;
  g_jsxTime = fa.ftLastWriteTime;
  std::string load = "$.evalFile(File('" + g_jsx + "'));";
  std::string js = (changed ? load : "if(typeof Wursi=='undefined')" + load) + "Wursi.run(" + JsString(id) + ");";
  AEGP_MemHandle res = nullptr, err = nullptr;
  g_util->AEGP_ExecuteScript(g_id, js.c_str(), FALSE, &res, &err);
  if (err) {
    void* p = nullptr;
    if (g_mem->AEGP_LockMemHandle(err, &p) == A_Err_NONE && p && *(char*)p) Log("script error: %s", (char*)p);
    if (p) g_mem->AEGP_UnlockMemHandle(err);
    g_mem->AEGP_FreeMemHandle(err);
  }
  if (res) g_mem->AEGP_FreeMemHandle(res);
}

A_Err IdleHook(AEGP_GlobalRefcon, AEGP_IdleRefcon, A_long* max_sleepPL) {
  if (!g_haveMain) {  // the main window may not exist yet when the plugin loads
    HWND main = nullptr;
    g_util->AEGP_GetMainHWND(&main);
    if (main) overlay::SetMainWindow(main), g_haveMain = true;
  }
  AcquireSRWLockExclusive(&g_pendingLock);
  std::string id;
  id.swap(g_pending);
  ReleaseSRWLockExclusive(&g_pendingLock);
  static std::string waiting;  // the action to run once AE takes scripts
  static int tries = 0;
  if (!id.empty()) waiting = id, tries = 0;
  if (!waiting.empty()) {
    id.swap(waiting);
    waiting.clear();  // taken first: AE can idle again inside a script
    if (ScriptsReady() || ++tries >= 30) {  // still refused: run it anyway, so AE shows why
      if (tries) Log("ran after %d refused tries", tries);
      RunAction(id);
    } else {
      if (waiting.empty()) waiting = id;
      if (max_sleepPL && *max_sleepPL > 1) *max_sleepPL = 1;  // idle again soon (1/60 s)
    }
  }
  // Only when the wheel opens: no work for AE the rest of the time (a big keyframe selection is a big collection).
  if (g_wantCtx.exchange(false)) UpdateContext();
  return A_Err_NONE;
}

A_Err DeathHook(AEGP_GlobalRefcon, AEGP_DeathRefcon) {
  overlay::Stop();
  if (g_basic) {
    g_basic->ReleaseSuite(kAEGPRegisterSuite, kAEGPRegisterSuiteVersion5);
    g_basic->ReleaseSuite(kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6);
    g_basic->ReleaseSuite(kAEGPMemorySuite, kAEGPMemorySuiteVersion1);
    g_basic->ReleaseSuite(kAEGPItemSuite, kAEGPItemSuiteVersion9);
    g_basic->ReleaseSuite(kAEGPCompSuite, kAEGPCompSuiteVersion12);
    g_basic->ReleaseSuite(kAEGPLayerSuite, kAEGPLayerSuiteVersion9);
    g_basic->ReleaseSuite(kAEGPFootageSuite, kAEGPFootageSuiteVersion5);
    g_basic->ReleaseSuite(kAEGPCollectionSuite, kAEGPCollectionSuiteVersion2);
  }
  return A_Err_NONE;
}
}  // namespace

extern "C" __declspec(dllexport) A_Err EntryPointFunc(SPBasicSuite* pica_basicP, A_long, A_long,
                                                      AEGP_PluginID aegp_plugin_id,
                                                      AEGP_GlobalRefcon*) {
  g_basic = pica_basicP;
  g_id = aegp_plugin_id;
  if (g_basic->AcquireSuite(kAEGPRegisterSuite, kAEGPRegisterSuiteVersion5, (const void**)&g_reg) ||
      g_basic->AcquireSuite(kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6, (const void**)&g_util) ||
      g_basic->AcquireSuite(kAEGPMemorySuite, kAEGPMemorySuiteVersion1, (const void**)&g_mem) ||
      g_basic->AcquireSuite(kAEGPItemSuite, kAEGPItemSuiteVersion9, (const void**)&g_item) ||
      g_basic->AcquireSuite(kAEGPCompSuite, kAEGPCompSuiteVersion12, (const void**)&g_comp) ||
      g_basic->AcquireSuite(kAEGPLayerSuite, kAEGPLayerSuiteVersion9, (const void**)&g_layer) ||
      g_basic->AcquireSuite(kAEGPFootageSuite, kAEGPFootageSuiteVersion5, (const void**)&g_footage) ||
      g_basic->AcquireSuite(kAEGPCollectionSuite, kAEGPCollectionSuiteVersion2, (const void**)&g_coll))
    return A_Err_MISSING_SUITE;

  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&EntryPointFunc), reinterpret_cast<HMODULE*>(&g_inst));
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(g_inst, path, MAX_PATH);
  g_dir = path;
  g_dir.erase(g_dir.find_last_of(L"\\/") + 1);
  for (char c : Utf8(g_dir + L"wursi.jsx")) {
    if (c == '\\') c = '/';
    if (c == '\'') g_jsx += '\\';
    g_jsx += c;
  }
  overlay::Config cfg = LoadConfig();

  A_Err err = g_reg->AEGP_RegisterIdleHook(g_id, IdleHook, nullptr);
  if (!err) err = g_reg->AEGP_RegisterDeathHook(g_id, DeathHook, nullptr);
  if (!err) overlay::Start(g_inst, cfg, Fire, Log, WantContext);
  Log("loaded: vk=%u ctrl=%d shift=%d alt=%d", cfg.vk, (int)cfg.ctrl, (int)cfg.shift, (int)cfg.alt);
  return err;
}
