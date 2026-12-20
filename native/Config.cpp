// layout.txt -> the wheels. Format (UTF-8, one entry per line, # comments):
//   [text]                      a wheel: none layer text shape solid precomp camera keys mask effect
//   slice Create | #RRGGBB      a slice (colour optional); "slice-" = switched off
//     solid | New Solid | #hex  a tool by id (label and colour optional); "-solid" = switched off
// A slice with one tool is a direct action; one with the nine anchor_* tools shows as the 3x3 grid. Tool ids are
// wursi.jsx's action ids; "curve:x1,y1,x2,y2" is an ease. A wheel missing from the file keeps the built-in one.
#include "Config.h"
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <vector>

namespace {
struct Store {
  std::deque<std::wstring> ws;
  std::deque<std::string> ss;
  std::deque<std::vector<Item>> items;
  std::deque<std::vector<Slice>> slices;
  Wheel wheels[CTX_COUNT]{};
  const wchar_t* W(const std::wstring& s) { return ws.emplace_back(s).c_str(); }
  const char* A(const std::string& s) { return ss.emplace_back(s).c_str(); }
};
Store* g_store = nullptr;
Store g_builtins;                         // owns the catalogue's generated strings (curve icons)
std::map<std::string, Item> g_catalog;    // every tool the built-in wheels know, by id
FILETIME g_loadedTime{};
bool g_loaded = false;

std::string Utf8(const std::wstring& w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  if (n) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

std::wstring Wide(const std::string& s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
  return w;
}

std::wstring Trim(const std::wstring& s) {
  size_t a = s.find_first_not_of(L" \t\r"), b = s.find_last_not_of(L" \t\r");
  return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

std::vector<std::wstring> Split(const std::wstring& s) {  // on '|', trimmed
  std::vector<std::wstring> out;
  for (size_t a = 0, b;; a = b + 1) {
    b = s.find(L'|', a);
    out.push_back(Trim(s.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a)));
    if (b == std::wstring::npos) return out;
  }
}

bool ReadFile(const std::wstring& path, std::string& out);

// An ease's graph as a 24 px icon in the lucide style: value over time, fitted to its own value range.
std::string CurveSvg(const std::vector<config::Key>& k) {
  float lo = 0, hi = 1;
  for (auto& x : k) lo = std::min(lo, x.v), hi = std::max(hi, x.v);
  auto X = [](float t) { return 3 + 18 * t; };
  auto Y = [&](float v) { return 20 - 16 * (v - lo) / (hi - lo); };
  std::string d;
  char b[128];
  sprintf_s(b, "M%.1f %.1f", X(k[0].t), Y(k[0].v));
  d += b;
  for (size_t i = 0; i + 1 < k.size(); i++) {
    const config::Key &a = k[i], &c = k[i + 1];
    float dt = c.t - a.t;
    if (a.outType == 2) sprintf_s(b, "H%.1fV%.1f", X(c.t), Y(c.v));
    else if (a.outType == 1 && c.inType == 1) sprintf_s(b, "L%.1f %.1f", X(c.t), Y(c.v));
    else {
      float h1 = a.outType == 1 ? dt / 3 : a.outInf * dt, h2 = c.inType == 1 ? dt / 3 : c.inInf * dt;
      float s1 = a.outType == 1 ? (c.v - a.v) / dt : a.outSpeed, s2 = c.inType == 1 ? (c.v - a.v) / dt : c.inSpeed;
      sprintf_s(b, "C%.1f %.1f %.1f %.1f %.1f %.1f", X(a.t + h1), Y(a.v + s1 * h1), X(c.t - h2), Y(c.v - s2 * h2),
                X(c.t), Y(c.v));
    }
    d += b;
  }
  return std::string("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\" "
                     "fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" "
                     "stroke-linejoin=\"round\"><path d=\"") + d + "\"/></svg>";
}

// The numbers in a .kease file, in order, by key name (its JSON is flat and regular: no parser needed).
// ponytail: assumes Kease's own layout (time, value, intTypeIn/Out, tempEaseIn/Out {influence, speed}) per key, and
// only the first dimension's ease; a hand-edited or multi-dimension preset may read wrong.
bool ParseKease(const std::string& j, std::vector<config::Key>& out) {
  size_t p = j.find("\"presetData\"");
  if (p == std::string::npos) return false;
  config::Key k{};
  int stage = 0;  // within a key: 0 none yet, 1 in-ease seen, 2 out-ease seen
  auto num = [&](size_t at) { return (float)atof(j.c_str() + j.find_first_of("-0123456789n", at)); };
  auto type = [&](size_t at) {
    size_t v = j.find_first_not_of(" :\t\r\n", at);
    int t = atoi(j.c_str() + v);
    return t == 6612 ? 1 : t == 6614 ? 2 : 0;  // KeyframeInterpolationType LINEAR 6612, BEZIER 6613, HOLD 6614
  };
  while ((p = j.find('"', p + 1)) != std::string::npos) {
    size_t e = j.find('"', p + 1);
    std::string key = j.substr(p + 1, e - p - 1);
    p = e;
    if (key == "time") {
      if (stage) out.push_back(k);
      k = config::Key{}, k.t = num(e + 1), stage = 0;
    } else if (key == "value") k.v = num(e + 1);
    else if (key == "intTypeIn") k.inType = type(e + 1);
    else if (key == "intTypeOut") k.outType = type(e + 1);
    else if (key == "tempEaseIn") stage = 1;
    else if (key == "tempEaseOut") stage = 2;
    else if (key == "influence") (stage == 1 ? k.inInf : k.outInf) = num(e + 1) / 100;
    else if (key == "speed") (stage == 1 ? k.inSpeed : k.outSpeed) = num(e + 1);
  }
  if (stage) out.push_back(k);
  return out.size() >= 2;
}

// Catalogue entry for an id: a known tool, or an ease (curve or Kease preset, made up on the spot); null if unknown.
const Item* Tool(Store& st, const std::string& id) {
  auto it = g_catalog.find(id);
  if (it != g_catalog.end()) return &it->second;
  std::vector<config::Key> k;
  if (!config::CurveOf(id.c_str(), k)) return nullptr;
  bool kease = !id.compare(0, 6, "kease:");
  std::wstring name = kease ? Wide(id.substr(id.find_last_of('/') + 1)) : L"Ease";
  Item e{g_builtins.A(id), g_builtins.W(name), g_builtins.A(CurveSvg(k)),
         kease ? L"Kease preset on the selected keys" : L"Ease the selected keys"};
  return &(g_catalog[id] = e);
}

void BuildCatalog() {
  if (!g_catalog.empty()) return;
  // Tools first: a direct slice (no icon of its own) must not shadow the same tool in a ring (Organize, Fold).
  for (const Wheel& w : kWheels)
    for (int s = 0; s < w.count; s++)
      for (int j = 0; j < w.slices[s].count; j++) g_catalog.emplace(w.slices[s].items[j].id, w.slices[s].items[j]);
  for (const Wheel& w : kWheels)
    for (int s = 0; s < w.count; s++) {
      const Slice& sl = w.slices[s];
      if (!sl.count) {
        Item it{sl.id, sl.label, sl.icon, sl.tip};
        std::vector<config::Key> k;
        if (config::CurveOf(sl.id, k)) it.icon = g_builtins.A(CurveSvg(k));
        g_catalog.emplace(sl.id, it);
      }
    }
}

bool IsGrid(const std::vector<Item>& v) {
  if (v.size() != 9) return false;
  for (const Item& i : v) if (strncmp(i.id, "anchor_", 7)) return false;
  return true;
}

// One parsed slice -> the drawing structs. A lone tool becomes a direct slice under the slice's own label.
void AddSlice(Store& st, std::vector<Slice>& out, const std::wstring& label, std::vector<Item>& tools) {
  if (tools.empty()) return;
  if (tools.size() == 1) {
    const Item& t = tools[0];
    std::vector<config::Key> k;
    bool curve = config::CurveOf(t.id, k);  // eases show their graph on the ring
    out.push_back({st.W(label.empty() ? t.label : label), nullptr, 0, false, t.id, t.tip, curve ? t.icon : nullptr});
    return;
  }
  std::vector<Item>& kept = st.items.emplace_back(tools);
  out.push_back({st.W(label), kept.data(), (int)kept.size(), IsGrid(kept), nullptr, nullptr, nullptr});
}

void Parse(Store& st, const std::string& text) {
  bool have[CTX_COUNT] = {};
  std::vector<Slice>* wheel = nullptr;
  std::wstring label;
  bool sliceOn = false;
  std::vector<Item> tools;
  auto flush = [&] {
    if (wheel && sliceOn) AddSlice(st, *wheel, label, tools);
    tools.clear();
    sliceOn = false;
  };
  auto finishWheel = [&](int ctx) {
    flush();
    if (ctx >= 0) st.wheels[ctx] = {wheel->data(), (int)wheel->size()};
  };
  int ctx = -1;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t e = text.find('\n', pos);
    std::wstring line = Trim(Wide(text.substr(pos, e == std::string::npos ? std::string::npos : e - pos)));
    pos = e == std::string::npos ? text.size() + 1 : e + 1;
    if (line.empty() || line[0] == L'#') continue;
    if (line[0] == L'[') {
      if (ctx >= 0) finishWheel(ctx);
      std::string key = Utf8(line.substr(1, line.find(L']') - 1));
      ctx = -1;
      for (int c = 0; c < CTX_COUNT; c++) if (key == kCtxKey[c]) ctx = c;
      wheel = ctx >= 0 ? &st.slices.emplace_back() : nullptr;
      if (ctx >= 0) have[ctx] = true;
      continue;
    }
    if (!wheel) continue;
    if (!line.compare(0, 5, L"slice")) {
      flush();
      bool off = line.size() > 5 && line[5] == L'-';
      std::vector<std::wstring> f = Split(line.substr(off ? 6 : 5));
      label = f[0], sliceOn = !off;
      continue;
    }
    if (line[0] == L'-') continue;  // a tool switched off
    std::vector<std::wstring> f = Split(line);
    const Item* t = Tool(st, Utf8(f[0]));
    if (!t) continue;  // unknown id (a tool from a newer/older version): skip
    Item it = *t;
    if (f.size() > 1 && !f[1].empty()) it.label = st.W(f[1]);
    tools.push_back(it);
  }
  if (ctx >= 0) finishWheel(ctx);
  for (int c = 0; c < CTX_COUNT; c++)
    if (!have[c] || !st.wheels[c].count) st.wheels[c] = kWheels[c];  // missing or emptied: the built-in one
}

std::string Serialize(const Wheel* wheels) {
  std::wstring out = L"# Wursi layout. Edit it in Window > Extensions > Wursi, or by hand:\n"
                     L"#   [wheel]  /  slice Label  /  tool-id | Label   (a leading - switches off)\n";
  for (int c = 0; c < CTX_COUNT; c++) {
    out += L"\n[" + Wide(kCtxKey[c]) + L"]\n";
    const Wheel& w = wheels[c];
    for (int s = 0; s < w.count; s++) {
      const Slice& sl = w.slices[s];
      out += L"slice " + std::wstring(sl.label) + L"\n";
      if (!sl.count) out += L"  " + Wide(sl.id) + L"\n";
      for (int j = 0; j < sl.count; j++) {
        out += L"  " + Wide(sl.items[j].id) + L"\n";
      }
    }
  }
  return Utf8(out);
}

// For the settings panel: every tool (id, label, tip, icon SVG) and the wheels' names, tab-separated.
std::string Catalog() {
  std::wstring out;
  for (int c = 0; c < CTX_COUNT; c++) out += L"wheel\t" + Wide(kCtxKey[c]) + L"\t" + kCtxName[c] + L"\n";
  std::string a = Utf8(out);
  for (auto& [id, it] : g_catalog)
    a += "tool\t" + id + "\t" + Utf8(it.label ? it.label : L"") + "\t" + Utf8(it.tip ? it.tip : L"") + "\t" +
         (it.icon ? it.icon : "") + "\n";
  return a;
}

bool ReadFile(const std::wstring& path, std::string& out) {
  FILE* f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return false;
  char buf[8192];
  for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
  fclose(f);
  if (out.size() >= 3 && !out.compare(0, 3, "\xEF\xBB\xBF")) out.erase(0, 3);  // BOM
  return true;
}

void WriteFile(const std::wstring& path, const std::string& s) {
  std::string old;
  if (ReadFile(path, old) && old == s) return;  // unchanged: leave its date alone
  FILE* f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"wb") || !f) return;
  fwrite(s.data(), 1, s.size(), f);
  fclose(f);
}
}  // namespace

namespace config {
bool ParseCurve(const char* id, float& x1, float& y1, float& x2, float& y2) {
  return id && !strncmp(id, "curve:", 6) && sscanf_s(id + 6, "%f,%f,%f,%f", &x1, &y1, &x2, &y2) == 4;
}

std::wstring KeasePresets() {
  PWSTR p = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) dir = std::wstring(p) + L"\\Kease\\Presets\\";
  CoTaskMemFree(p);
  return dir;
}

bool CurveOf(const char* id, std::vector<Key>& keys) {
  keys.clear();
  float x1, y1, x2, y2;
  if (!id) return false;
  if (ParseCurve(id, x1, y1, x2, y2)) {  // handles -> AE eases: influence = handle length in time, speed = slope
    x1 = std::max(0.001f, std::min(1.f, x1)), x2 = std::max(0.f, std::min(0.999f, x2));
    keys.push_back({0, 0, 0, 0, x1, y1 / x1, 0, 0});
    keys.push_back({1, 1, 1 - x2, (1 - y2) / (1 - x2), 0, 0, 0, 0});
    return true;
  }
  if (!strcmp(id, "linear")) {
    keys.push_back({0, 0, 0, 0, 0, 1, 1, 1});
    keys.push_back({1, 1, 0, 1, 0, 0, 1, 1});
    return true;
  }
  if (!strcmp(id, "hold")) {
    keys.push_back({0, 0, 0, 0, 0, 0, 2, 2});
    keys.push_back({1, 1, 0, 0, 0, 0, 2, 2});
    return true;
  }
  if (strncmp(id, "kease:", 6)) return false;
  std::wstring rel = Wide(id + 6);
  for (wchar_t& c : rel) if (c == L'/') c = L'\\';
  if (rel.find(L"..") != std::wstring::npos) return false;  // stay inside Kease's folder
  std::string j;
  return ReadFile(KeasePresets() + rel + L".kease", j) && ParseKease(j, keys);
}

bool Load(const std::wstring& dir) {
  BuildCatalog();
  if (!g_loaded) {  // once a session: what the panel offers and restores
    WriteFile(dir + L"catalog.txt", Catalog());
    WriteFile(dir + L"layout.default.txt", Serialize(kWheels));
  }
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  bool exists = GetFileAttributesExW((dir + L"layout.txt").c_str(), GetFileExInfoStandard, &fa) != 0;
  if (g_loaded && CompareFileTime(&fa.ftLastWriteTime, &g_loadedTime) == 0) return false;
  g_loadedTime = fa.ftLastWriteTime;
  Store* st = new Store();
  std::string text;
  if (!exists || !ReadFile(dir + L"layout.txt", text)) text = Serialize(kWheels);  // same path as a saved layout
  Parse(*st, text);
  delete g_store;  // ponytail: the old wheels go now; callers only hold them while the wheel is closed
  g_store = st;
  g_loaded = true;
  return true;
}

const Wheel& WheelFor(int ctx) {
  static const Wheel none{kNone, 3};
  if (!g_store || ctx < 0 || ctx >= CTX_COUNT) return none;
  return g_store->wheels[ctx];
}
}  // namespace config
