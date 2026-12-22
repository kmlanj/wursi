// The built-in wheels, one per selection context, and with them the catalogue of every tool (Config.cpp builds the
// user's wheels from layout.txt, falling back to these). Slices run clockwise from the top. Item and slice ids are
// the action ids in wursi.jsx (Wursi.run(id)). A slice with no items is a direct action: releasing or clicking on
// it fires it.
#pragma once
#include "icons.h"

struct Item  { const char* id; const wchar_t* label; const char* icon; const wchar_t* tip; };
// Colours always come from the user's picture (the accent), never per slice.
struct Slice {
  const wchar_t* label; const Item* items; int count; bool grid; const char* id; const wchar_t* tip;
  const char* icon;  // optional: an ease slice shows its curve
};
struct Wheel { const Slice* slices; int count; };

// What is selected in AE (Wursi.cpp works it out; the hub shows its name, e.g. "Text", "Null", "Mixed").
enum Ctx { CTX_NONE, CTX_LAYER, CTX_TEXT, CTX_SHAPE, CTX_SOLID, CTX_PRECOMP, CTX_CAMERA, CTX_KEYS, CTX_MASK, CTX_EFFECT,
           CTX_COUNT };
// layout.txt's section names and the panel's names for them.
static const char* const kCtxKey[CTX_COUNT] = {"none", "layer", "text", "shape", "solid", "precomp", "camera", "keys",
                                               "mask", "effect"};
static const wchar_t* const kCtxName[CTX_COUNT] = {L"Nothing selected", L"Layers (null, footage, adjustment, mixed)",
                                                   L"Text layer", L"Shape layer", L"Solid", L"Precomp",
                                                   L"Camera / light", L"Keyframes", L"Mask", L"Effect"};

#define N(a) (int)(sizeof(a) / sizeof(a[0]))
#define SUB(label, items, tip) {label, items, N(items), false, nullptr, tip}
#define DIRECT(label, id, tip) {label, nullptr, 0, false, id, tip}

// ---------- tools shared by the layer wheels ----------
static const Item kCreate[] = {
  {"solid", L"Solid", ICON_solid, L"New solid above each selected layer, with a Fill"},
  {"null", L"Null", ICON_nullsq, L"New null above each selected layer"},
  {"camera", L"Camera", ICON_video, L"New camera spanning the selection"},
  {"adjust", L"Adjust", ICON_contrast, L"New adjustment layer above each selected layer"},
};
static const Item kAlign[] = {
  {"center", L"Center", ICON_scan, L"Center in the comp"},
  {"fitw", L"Fit W", ICON_fitw, L"Scale to the comp's width"},
  {"fith", L"Fit H", ICON_fith, L"Scale to the comp's height"},
  {"mirrorh", L"Mirror H", ICON_mirrorh, L"Flip horizontally"},
  {"mirrorv", L"Mirror V", ICON_mirrorv, L"Flip vertically"},
};
static const Item kAnchor[] = {  // 3x3 grid, row-major
  {"anchor_tl", L"", ICON_a_tl, L"Anchor to top left"}, {"anchor_tc", L"", ICON_a_tc, L"Anchor to top"},
  {"anchor_tr", L"", ICON_a_tr, L"Anchor to top right"}, {"anchor_ml", L"", ICON_a_ml, L"Anchor to left"},
  {"anchor_mc", L"", ICON_crosshair, L"Anchor to center"}, {"anchor_mr", L"", ICON_a_mr, L"Anchor to right"},
  {"anchor_bl", L"", ICON_a_bl, L"Anchor to bottom left"}, {"anchor_bc", L"", ICON_a_bc, L"Anchor to bottom"},
  {"anchor_br", L"", ICON_a_br, L"Anchor to bottom right"},
};
static const Item kGroup[] = {
  {"group", L"Group", ICON_group, L"Parent the layers to a header null"},
  {"fold", L"Fold", ICON_fold, L"Fold or unfold the group"},
  {"ungroup", L"Ungroup", ICON_ungroup, L"Remove the header, keep the layers"},
  {"select", L"Select", ICON_select, L"Select the whole group"},
};
static const Item kArrange[] = {
  {"sequence", L"Sequence", ICON_sequence, L"Play the layers one after another"},
  {"frameseq", L"Frame Seq", ICON_frameseq, L"Offset each layer by N frames"},
  {"stackv", L"Stack V", ICON_stackv, L"Stack vertically with a gap"},
  {"stackh", L"Stack H", ICON_stackh, L"Stack horizontally with a gap"},
  {"organize", L"Organize", ICON_organize, L"Sort the project panel into folders"},
};
static const Item kStructure[] = {
  {"precomp", L"Pre-comp", ICON_precomp, L"Pre-compose, trimmed to the layers"},
  {"truedupe", L"True Dupe", ICON_copy, L"Duplicate with fully independent precomps"},
  {"adj1", L"1F Adjust", ICON_adj1, L"One-frame adjustment layer at the playhead"},
  {"isoadj", L"Iso Adjust", ICON_isoadj, L"Adjustment that only affects each layer"},
};
static const Item kLook[] = {
  {"glow", L"Glow", ICON_glow, L"Add Glow"}, {"shadow", L"Shadow", ICON_blend, L"Add Drop Shadow"},
  {"fill", L"Fill", ICON_bucket, L"Add Fill"}, {"tint", L"Tint", ICON_pipette, L"Add Tint"},
  {"lensblur", L"Lens Blur", ICON_aperture, L"Add Camera Lens Blur"},
  {"gaussian", L"Gaussian", ICON_droplet, L"Add Gaussian Blur"},
  {"boxblur", L"Fast Box", ICON_boxblur, L"Add Fast Box Blur"},
  {"dirblur", L"Directional", ICON_dirblur, L"Add Directional Blur"},
};
#define S_CREATE    SUB(L"Create", kCreate, nullptr)
#define S_ALIGN     SUB(L"Align", kAlign, nullptr)
#define S_ANCHOR    {L"Anchor", kAnchor, N(kAnchor), true, nullptr, nullptr}
#define S_GROUP     SUB(L"Group", kGroup, nullptr)
#define S_ARRANGE   SUB(L"Arrange", kArrange, nullptr)
#define S_STRUCTURE SUB(L"Structure", kStructure, nullptr)
#define S_LOOK      SUB(L"Look", kLook, nullptr)

// ---------- context tools ----------
static const Item kText[] = {
  {"splitlines", L"Split Lines", ICON_rows, L"One text layer per line, in place"},
  {"typewriter", L"Typewriter", ICON_keyboard, L"Characters appear one by one"},
  {"fadein", L"Fade In", ICON_type, L"Characters fade in softly"},
  {"toshapes", L"To Shapes", ICON_pen, L"Create shapes from the text"},
};
static const Item kOperators[] = {
  {"op_trim", L"Trim", ICON_scissors, L"Trim Paths, drawn on over 1 second"},
  {"op_repeater", L"Repeater", ICON_repeater, L"Add a Repeater"},
  {"op_round", L"Round", ICON_round, L"Add Round Corners"},
  {"op_offset", L"Offset", ICON_expand, L"Add Offset Paths"},
  {"op_zigzag", L"Zig Zag", ICON_zigzag, L"Add Zig Zag"},
  {"op_wiggle", L"Wiggle", ICON_wiggle, L"Add Wiggle Paths"},
};
static const Item kSolid[] = {
  {"fitcomp", L"Fit Comp", ICON_maximize, L"Resize the solid to the comp and center it"},
  {"ramp", L"Gradient", ICON_blend, L"Add Gradient Ramp"},
  {"noise", L"Noise", ICON_noise, L"Add Fractal Noise"},
  {"toadjust", L"To Adjust", ICON_contrast, L"Turn into an adjustment layer"},
};
static const Item kPrecomp[] = {
  {"unprecomp", L"Unprecomp", ICON_ungroup, L"Bring the contents out into this comp"},
  {"openpre", L"Open", ICON_open, L"Open the precomp"},
  {"collapse", L"Collapse", ICON_shrink, L"Toggle collapse transformations"},
  {"timeremap", L"Time Remap", ICON_clock, L"Enable time remapping"},
};
static const Item kLoop[] = {
  {"loop_cycle", L"Cycle", ICON_repeat, L"loopOut(\"cycle\") on the property"},
  {"loop_pingpong", L"Ping-pong", ICON_pingpong, L"loopOut(\"pingpong\") on the property"},
  {"loop_offset", L"Offset", ICON_offset, L"loopOut(\"offset\") on the property"},
  {"loop_continue", L"Continue", ICON_continue, L"loopOut(\"continue\") on the property"},
};
static const Item kMaskMode[] = {
  {"mmode_add", L"Add", ICON_m_add, L"Mask mode: Add"},
  {"mmode_sub", L"Subtract", ICON_m_sub, L"Mask mode: Subtract"},
  {"mmode_int", L"Intersect", ICON_m_int, L"Mask mode: Intersect"},
  {"mmode_none", L"None", ICON_nullsq, L"Mask mode: None"},
};
static const Item kFeather[] = {
  {"mfeather_0", L"0 px", ICON_feather, L"Feather 0 px"}, {"mfeather_10", L"10 px", ICON_feather, L"Feather 10 px"},
  {"mfeather_25", L"25 px", ICON_feather, L"Feather 25 px"}, {"mfeather_50", L"50 px", ICON_feather, L"Feather 50 px"},
};
static const Item kExpand[] = {
  {"mexp_m10", L"−10", ICON_minimize, L"Mask expansion −10 px"}, {"mexp_m5", L"−5", ICON_minimize, L"Mask expansion −5 px"},
  {"mexp_p5", L"+5", ICON_maximize, L"Mask expansion +5 px"}, {"mexp_p10", L"+10", ICON_maximize, L"Mask expansion +10 px"},
};

// ---------- the wheels ----------
static const Slice kNone[] = {
  S_CREATE,
  DIRECT(L"Organize", "organize", L"Sort the project panel into folders"),
  DIRECT(L"Fold", "fold", L"Fold or unfold every group in the comp"),
  DIRECT(L"Settings", "settings", L"Open Wursi settings panel"),
};
static const Slice kLayerW[] = {S_STRUCTURE, S_CREATE, S_ALIGN, S_ANCHOR, S_LOOK, S_ARRANGE, S_GROUP};
static const Slice kTextW[] = {SUB(L"Text", kText, nullptr), S_CREATE, S_ALIGN, S_ANCHOR, S_LOOK, S_ARRANGE, S_GROUP,
                               S_STRUCTURE};
static const Slice kShapeW[] = {SUB(L"Operators", kOperators, nullptr), S_CREATE, S_ALIGN, S_ANCHOR, S_LOOK, S_ARRANGE,
                                S_GROUP, S_STRUCTURE};
static const Slice kSolidW[] = {SUB(L"Solid", kSolid, nullptr), S_CREATE, S_ALIGN, S_ANCHOR, S_LOOK, S_ARRANGE, S_GROUP,
                                S_STRUCTURE};
static const Slice kPrecompW[] = {SUB(L"Precomp", kPrecomp, nullptr), S_CREATE, S_ALIGN, S_ANCHOR, S_LOOK, S_ARRANGE,
                                  S_GROUP, S_STRUCTURE};
static const Slice kCameraW[] = {
  DIRECT(L"Null Rig", "nullrig", L"Parent to a new null at the same place"),
  DIRECT(L"Depth of Field", "dof", L"Toggle the camera's depth of field"),
  S_CREATE, S_ARRANGE, S_GROUP,
};
// Keyframes: one slice per ease (a cubic-Bezier curve, value over time; the hub draws it), then the other key tools.
// AE's sense: "In" eases the arrival at a key (flat at the end), "Out" the departure (flat at the start).
#define CURVE(label, id) {label, nullptr, 0, false, "curve:" id, L"Ease the selected keys", nullptr}
static const Slice kKeysW[] = {
  CURVE(L"In Soft", "0.333,0.333,0.6,1"), CURVE(L"In Med", "0.333,0.333,0.35,1"),
  CURVE(L"In Hard", "0.333,0.333,0.1,1"),
  CURVE(L"S Soft", "0.4,0,0.6,1"),         CURVE(L"S Med", "0.65,0,0.35,1"),
  CURVE(L"S Hard", "0.9,0,0.1,1"),
  CURVE(L"Out Soft", "0.4,0,0.667,0.667"), CURVE(L"Out Med", "0.65,0,0.667,0.667"),
  CURVE(L"Out Hard", "0.9,0,0.667,0.667"),
  CURVE(L"Linear", "0.333,0.333,0.667,0.667"),
  DIRECT(L"Hold", "hold", L"Hold until the next key"),
  DIRECT(L"Copy", "copyease", L"Remember the first selected key's easing"),
  DIRECT(L"Paste", "pasteease", L"Apply the remembered easing to the selected keys"),
  SUB(L"Loop", kLoop, nullptr),
};
#undef CURVE
static const Slice kMaskW[] = {
  SUB(L"Mode", kMaskMode, nullptr), DIRECT(L"Invert", "minvert", L"Invert the selected masks"),
  SUB(L"Feather", kFeather, nullptr), DIRECT(L"Delete", "mdelete", L"Delete the selected masks"),
  DIRECT(L"To Shape", "mtoshape", L"New shape layer from the selected masks"), SUB(L"Expand", kExpand, nullptr),
};
static const Slice kEffectW[] = {
  DIRECT(L"On / Off", "fxtoggle", L"Turn the selected effects on or off"),
  DIRECT(L"Move Down", "fxdown", L"Move the selected effects down one"),
  DIRECT(L"Duplicate", "fxdup", L"Duplicate the selected effects"),
  DIRECT(L"Delete", "fxdel", L"Delete the selected effects"),
  DIRECT(L"Move Up", "fxup", L"Move the selected effects up one"),
  S_LOOK,
};

static const Wheel kWheels[CTX_COUNT] = {
  {kNone, N(kNone)},       {kLayerW, N(kLayerW)}, {kTextW, N(kTextW)},   {kShapeW, N(kShapeW)},
  {kSolidW, N(kSolidW)},   {kPrecompW, N(kPrecompW)}, {kCameraW, N(kCameraW)}, {kKeysW, N(kKeysW)},
  {kMaskW, N(kMaskW)},     {kEffectW, N(kEffectW)},
};
#undef SUB
#undef DIRECT
#undef N
