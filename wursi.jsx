// Wursi actions. Wursi.aex loads this file with $.evalFile and calls Wursi.run(id).
// Every action runs inside exactly one undo group, so one Ctrl+Z reverts it.
// ExtendScript is ES3: no Array.indexOf, no JSON, no String.trim.
$.global.Wursi = (function () {
  var LABELS = {
    precomp: "Pre-comp", unprecomp: "Unprecomp", sequence: "Sequence Layers", frameseq: "Frame Sequence",
    truedupe: "True Dupe",
    center: "Center", fitw: "Fit Width", fith: "Fit Height", mirrorh: "Mirror H", mirrorv: "Mirror V",
    solid: "New Solid", "null": "New Null", camera: "New Camera", adjust: "New Adjustment",
    lensblur: "Camera Lens Blur", gaussian: "Gaussian Blur", boxblur: "Fast Box Blur", dirblur: "Directional Blur",
    glow: "Glow", shadow: "Drop Shadow", fill: "Fill", tint: "Tint",
    group: "Group Layers", fold: "Fold Group", ungroup: "Ungroup", select: "Select Group",
    adj1: "1-Frame Adjustment", stackv: "Stack Vertical", stackh: "Stack Horizontal",
    isoadj: "Isolated Adjustment", organize: "Organize Project",
    linear: "Linear Keys", hold: "Hold Keys", copyease: "Copy Ease", pasteease: "Paste Ease", settings: "Settings",
    minvert: "Invert Mask", mdelete: "Delete Mask", mtoshape: "Mask to Shape",
    fxtoggle: "Effect On/Off", fxdup: "Duplicate Effect", fxdel: "Delete Effect", fxup: "Effect Up", fxdown: "Effect Down",
    splitlines: "Split Lines", typewriter: "Typewriter", fadein: "Fade In Text", toshapes: "Text to Shapes",
    fitcomp: "Fit Solid to Comp", ramp: "Gradient Ramp", noise: "Fractal Noise", toadjust: "To Adjustment Layer",
    openpre: "Open Precomp", collapse: "Collapse Transformations", timeremap: "Time Remap",
    nullrig: "Null Rig", dof: "Depth of Field"
  };
  var EFFECTS = {
    lensblur: "ADBE Camera Lens Blur", gaussian: "ADBE Gaussian Blur 2", boxblur: "ADBE Box Blur2",
    dirblur: "ADBE Motion Blur", glow: "ADBE Glo2", shadow: "ADBE Drop Shadow", fill: "ADBE Fill", tint: "ADBE Tint",
    ramp: "ADBE Ramp", noise: "ADBE Fractal Noise"
  };
  var ANCHORS = { tl: [0, 0], tc: [0.5, 0], tr: [1, 0], ml: [0, 0.5], mc: [0.5, 0.5], mr: [1, 0.5],
                  bl: [0, 1], bc: [0.5, 1], br: [1, 1] };
  var GROUP_TAG = "Wursi:group", OPEN = "▾ ", SHUT = "▸ ";
  // Preferences > Labels > Label Defaults, as stored in AE's prefs.
  var LABEL_KEYS = { solid: "Solid Label Index 2", adjust: "Adjustment Label Index 2", "null": "Null Label Index",
                     camera: "Camera Label Index 2" };

  // ---------- helpers ----------
  function notice(msg) { writeLn("Wursi: " + msg); }  // Info panel, non-blocking

  function activeComp() {
    var c = app.project.activeItem;
    return (c instanceof CompItem) ? c : null;
  }

  // Compare AE objects by id: the scripting layer may hand out different wrappers for the same layer.
  function same(a, b) { return a === b || (!!a && !!b && a.id !== undefined && a.id === b.id); }

  function has(arr, x) {
    for (var i = 0; i < arr.length; i++) if (same(arr[i], x)) return true;
    return false;
  }

  function byIndex(a, b) { return a.index - b.index; }

  // Footage/solid/precomp, shape and text layers (not cameras or lights). ExtendScript's instanceof
  // doesn't treat ShapeLayer/TextLayer as AVLayer, so check all three.
  function isVisual(L) { return L instanceof AVLayer || L instanceof ShapeLayer || L instanceof TextLayer; }

  function selected(c) { return c.selectedLayers.slice(0).sort(byIndex); }

  function selectOnly(c, layers) {
    var s = c.selectedLayers;
    for (var i = 0; i < s.length; i++) s[i].selected = false;
    for (i = 0; i < layers.length; i++) layers[i].selected = true;
  }

  function spanOf(layers) {
    var a = Infinity, b = -Infinity;
    for (var i = 0; i < layers.length; i++) {
      a = Math.min(a, layers[i].inPoint, layers[i].outPoint);
      b = Math.max(b, layers[i].inPoint, layers[i].outPoint);
    }
    return { inP: a, outP: b };
  }

  function startOf(L) { return Math.min(L.inPoint, L.outPoint); }
  function endOf(L) { return Math.max(L.inPoint, L.outPoint); }

  function withUnlocked(layer, fn) {
    var was = layer.locked;
    if (was) layer.locked = false;
    try { return fn(layer); } finally { if (was && layer.containingComp) layer.locked = true; }
  }

  // Set now, or at the current time when keyed (setValue throws on keyed properties).
  function setAt(prop, t, v) {
    if (prop.numKeys > 0) prop.setValueAtTime(t, v); else prop.setValue(v);
  }

  function sameLength(template, v) {
    var out = [];
    for (var i = 0; i < template.length; i++) out.push(i < v.length ? v[i] : template[i]);
    return out;
  }

  function uniqueLayerName(c, base) {
    var n = 0;
    for (var i = 1; i <= c.numLayers; i++) if (c.layer(i).name.indexOf(base) === 0) n++;
    return base + " " + (n + 1);
  }

  function uniqueItemName(base) {
    var n = 0, items = app.project.items;
    for (var i = 1; i <= items.length; i++) if (items[i].name.indexOf(base) === 0) n++;
    return base + " " + (n + 1);
  }

  // The label AE gives a new layer of this kind (the user's Label Defaults), or -1 if it can't be read.
  function prefLabel(kind) {
    try {
      var v = parseInt(app.preferences.getPrefAsString("Label Preference Indices Section 5", LABEL_KEYS[kind],
                                                       PREFType.PREF_Type_MACHINE_INDEPENDENT), 10);
      return v >= 0 && v <= 16 ? v : -1;
    } catch (e) { return -1; }
  }

  function applyLabel(L, kind) {
    var v = prefLabel(kind);
    if (v >= 0) L.label = v;
  }

  // A number from the user, pre-filled with the last one used (remembered across sessions).
  // `given` (tests) skips the prompt. Returns null when cancelled.
  function askNumber(key, message, fallback, given) {
    if (given !== undefined) return given;
    var last = app.settings.haveSetting("Wursi", key) ? app.settings.getSetting("Wursi", key) : String(fallback);
    var v = prompt(message, last, "Wursi");
    if (v === null) return null;
    v = parseFloat(v);
    if (isNaN(v)) return null;
    app.settings.saveSetting("Wursi", key, String(v));
    return v;
  }

  // ---------- create ----------
  // One new layer of `kind` spanning sp, placed directly above `above` (or at the top), labelled per the user's prefs.
  function newLayer(c, kind, sp, above) {
    var dur = Math.max(sp.outP - sp.inP, c.frameDuration), L;
    if (kind === "solid") {
      L = c.layers.addSolid([0.5, 0.5, 0.5], uniqueLayerName(c, "Solid"), c.width, c.height, c.pixelAspect, dur);
      // Built-in Fill, so the colour is changed in Effect Controls instead of Solid Settings.
      var color = L.property("ADBE Effect Parade").addProperty("ADBE Fill").property("ADBE Fill-0002");
      if (color) color.setValue([0.5, 0.5, 0.5, 1]);
    } else if (kind === "adjust") {
      L = c.layers.addSolid([1, 1, 1], uniqueLayerName(c, "Adjustment Layer"), c.width, c.height, c.pixelAspect, dur);
      L.adjustmentLayer = true;
    } else if (kind === "null") L = c.layers.addNull(dur);
    else L = c.layers.addCamera(uniqueLayerName(c, "Camera"), [c.width / 2, c.height / 2]);
    applyLabel(L, kind);
    L.startTime = sp.inP;
    L.inPoint = sp.inP;
    L.outPoint = sp.outP;
    if (above) L.moveBefore(above);
    return L;
  }

  // Nothing selected: one layer for the whole comp. Otherwise one layer per selected layer, sitting directly
  // above it with its timing (e.g. an adjustment layer over each cut clip). A camera is always a single layer.
  function createLayer(c, kind) {
    var s = selected(c), made = [];
    if (!s.length) made.push(newLayer(c, kind, { inP: 0, outP: c.duration }, null));
    else if (kind === "camera") made.push(newLayer(c, kind, spanOf(s), s[0]));
    else for (var i = 0; i < s.length; i++) made.push(newLayer(c, kind, spanOf([s[i]]), s[i]));
    selectOnly(c, made);
    return made[0];
  }

  // ---------- effects ----------
  function applyEffect(c, matchName) {
    var s = selected(c), targets = [];
    if (!s.length) s = [createLayer(c, "adjust")];
    for (var i = 0; i < s.length; i++) {
      var fx = s[i].property("ADBE Effect Parade");
      if (fx && fx.canAddProperty(matchName)) targets.push(s[i]);
    }
    if (!targets.length) return notice("can't add that effect to the selected layers");
    for (i = 0; i < targets.length; i++) {
      withUnlocked(targets[i], function (L) { L.property("ADBE Effect Parade").addProperty(matchName); });
    }
  }

  // ---------- actions ----------
  function precomp(c) {
    var s = selected(c);
    if (!s.length) return notice("select layers to pre-compose");
    var sp = spanOf(s), idx = [];
    for (var i = 0; i < s.length; i++) idx.push(s[i].index);
    var nc = c.layers.precompose(idx, uniqueItemName("Pre-comp"), true);
    for (i = 1; i <= c.numLayers; i++) {
      var L = c.layer(i);
      if (same(L.source, nc)) {
        L.inPoint = Math.max(L.inPoint, sp.inP);
        L.outPoint = Math.min(L.outPoint, sp.outP);
        selectOnly(c, [L]);
        break;
      }
    }
  }

  function unprecompProblems(pl) {
    var why = [], tr = pl.transform;
    if (pl.timeRemapEnabled) why.push("time remap is on");
    if (pl.stretch !== 100) why.push("time stretch is not 100%");
    if (pl.property("ADBE Effect Parade").numProperties) why.push("it has effects");
    if (pl.property("ADBE Mask Parade").numProperties) why.push("it has masks");
    if (pl.blendingMode !== BlendingMode.NORMAL) why.push("blend mode is not Normal");
    if (pl.collapseTransformation) why.push("collapse transformations is on");
    if (pl.threeDLayer) why.push("it is a 3D layer");
    if (pl.hasTrackMatte || pl.isTrackMatte) why.push("it uses or is a track matte");
    if (tr.opacity.numKeys || tr.opacity.expressionEnabled || tr.opacity.value !== 100) why.push("opacity is not a steady 100%");
    var props = [tr.anchorPoint, tr.position, tr.scale, tr.rotation];
    if (tr.position.dimensionsSeparated) props.push(tr.xPosition, tr.yPosition);
    for (var i = 0; i < props.length; i++) {
      if (props[i].expressionEnabled) { why.push("its transform has expressions"); break; }
    }
    return why;
  }

  function isIdentity(pl) {
    var tr = pl.transform, a = tr.anchorPoint, p = tr.position, s = tr.scale, r = tr.rotation;
    if (a.numKeys || s.numKeys || r.numKeys || p.dimensionsSeparated || p.numKeys) return false;
    return a.value[0] === p.value[0] && a.value[1] === p.value[1] &&
           s.value[0] === 100 && s.value[1] === 100 && r.value === 0;
  }

  function copyProp(a, b) {
    if (a.numKeys === 0) { b.setValue(a.value); return; }
    for (var k = 1; k <= a.numKeys; k++) b.setValueAtTime(a.keyTime(k), a.keyValue(k));
    for (k = 1; k <= a.numKeys; k++) {
      b.setTemporalEaseAtKey(k, a.keyInTemporalEase(k), a.keyOutTemporalEase(k));
      b.setInterpolationTypeAtKey(k, a.keyInInterpolationType(k), a.keyOutInterpolationType(k));
      if (a.isSpatial) {
        b.setSpatialTangentsAtKey(k, a.keyInSpatialTangent(k), a.keyOutSpatialTangent(k));
        b.setSpatialContinuousAtKey(k, a.keySpatialContinuous(k));
        b.setSpatialAutoBezierAtKey(k, a.keySpatialAutoBezier(k));
      }
    }
  }

  // A null that reproduces the precomp layer's transform, so children keep their precomp-space values.
  function transformCarrier(c, pl) {
    var n = c.layers.addNull(), a = pl.transform, b = n.transform;
    n.name = pl.name + " transform";
    n.moveBefore(pl);
    n.startTime = pl.startTime; n.inPoint = pl.inPoint; n.outPoint = pl.outPoint;
    n.label = pl.label;
    copyProp(a.anchorPoint, b.anchorPoint);
    if (a.position.dimensionsSeparated) {
      b.position.dimensionsSeparated = true;
      copyProp(a.xPosition, b.xPosition);
      copyProp(a.yPosition, b.yPosition);
    } else copyProp(a.position, b.position);
    copyProp(a.scale, b.scale);
    copyProp(a.rotation, b.rotation);
    if (pl.parent) n.setParentWithJump(pl.parent);
    return n;
  }

  function samePos(a, b) {
    var x = a.transform.position.value, y = b.transform.position.value;
    return Math.abs(x[0] - y[0]) < 0.001 && Math.abs(x[1] - y[1]) < 0.001;
  }

  function unprecomp(c) {
    var s = selected(c), pl = null;
    for (var i = 0; i < s.length && !pl; i++) if (s[i].source instanceof CompItem) pl = s[i];
    if (!pl) return notice("select a precomp layer");
    var why = unprecompProblems(pl);
    if (why.length) {
      alert("Can't unprecomp \"" + pl.name + "\" because:\n• " + why.join("\n• ") +
            "\n\nThese can't be carried over without changing how it looks.");
      return;
    }
    if (pl.locked) pl.locked = false;
    var inner = pl.source, n = inner.numLayers, copy = {}, locked = {};
    // Top to bottom, each copy moved just above pl, keeps the original stacking order.
    // copyToComp returns nothing and its insertion index isn't reliable, so find the copy by its new layer id.
    var known = {};
    for (i = 1; i <= c.numLayers; i++) known[c.layer(i).id] = true;
    for (i = 1; i <= n; i++) {
      var src = inner.layer(i), cp = null;
      src.copyToComp(c);
      for (var j = 1; j <= c.numLayers && !cp; j++) if (!known[c.layer(j).id]) cp = c.layer(j);
      known[cp.id] = true;
      locked[i] = cp.locked;
      if (cp.locked) cp.locked = false;
      cp.moveBefore(pl);
      cp.startTime = src.startTime + pl.startTime;
      copy[i] = cp;
    }
    var carrier = isIdentity(pl) ? null : transformCarrier(c, pl);
    var used = {};  // inner index -> referenced as parent/matte
    for (i = 1; i <= n; i++) {
      src = inner.layer(i);
      cp = copy[i];
      var p = src.parent ? copy[src.parent.index] : carrier;
      if (src.parent) used[src.parent.index] = true;
      // copyToComp drops the parent link; keep raw local values if it copied them as-is.
      if (p) { if (samePos(cp, src)) cp.setParentWithJump(p); else cp.parent = p; }
      if (typeof src.trackMatteLayer !== "undefined" && src.trackMatteLayer) {
        used[src.trackMatteLayer.index] = true;
        cp.setTrackMatte(copy[src.trackMatteLayer.index], src.trackMatteType);
      }
    }
    var kept = [];
    for (i = n; i >= 1; i--) {
      cp = copy[i];
      var a = Math.max(cp.inPoint, pl.inPoint), b = Math.min(cp.outPoint, pl.outPoint);
      if (a < b) { cp.inPoint = a; cp.outPoint = b; }
      else if (used[i]) cp.enabled = false;   // still drives children/mattes
      else { cp.remove(); continue; }
      if (locked[i]) cp.locked = true;
      kept.push(cp);
    }
    pl.remove();  // the comp item stays in the project
    selectOnly(c, kept);
  }

  // Move L so its first visible frame is at time t.
  function startAt(L, t) { withUnlocked(L, function (x) { x.startTime += t - startOf(x); }); }

  // Line the selected layers up end to end, bottom to top: the bottom one keeps its place.
  function sequence(c) {
    var s = selected(c).reverse();
    if (s.length < 2) return notice("select two or more layers to sequence");
    for (var i = 1; i < s.length; i++) startAt(s[i], endOf(s[i - 1]));
  }

  // Stagger, bottom to top: each layer starts `frames` frames after the one below it.
  function frameSeq(c, frames) {
    var s = selected(c).reverse();
    if (s.length < 2) return notice("select two or more layers to sequence");
    frames = askNumber("frameSeq", "Frames between layers:", 2, frames);
    if (frames === null) return;
    for (var i = 1; i < s.length; i++) startAt(s[i], startOf(s[i - 1]) + frames * c.frameDuration);
  }

  // Deep copy: nested precomps are copied too (once each), so nothing is shared with the original.
  function deepDup(comp, map) {
    if (map[comp.id]) return map[comp.id];
    var cp = comp.duplicate();
    map[comp.id] = cp;
    for (var i = 1; i <= cp.numLayers; i++) {
      var L = cp.layer(i);
      if (L.source instanceof CompItem) {
        var sub = deepDup(L.source, map);
        withUnlocked(L, function (x) { x.replaceSource(sub, false); });
      }
    }
    return cp;
  }

  function truedupe(c) {
    var s = selected(c), map = {}, made = [];
    for (var i = 0; i < s.length; i++) {
      if (!(s[i].source instanceof CompItem)) continue;
      var cp = deepDup(s[i].source, map);
      var d = s[i].duplicate();
      withUnlocked(d, function (x) { x.replaceSource(cp, false); });
      made.push(d);
    }
    if (!made.length) return notice("select a precomp layer");
    selectOnly(c, made);
  }

  // ---------- transform ----------
  function posProps(L) {
    var tr = L.transform;
    if (!tr.position.dimensionsSeparated) return [{ p: tr.position, ax: -1 }];
    return [{ p: tr.xPosition, ax: 0 }, { p: tr.yPosition, ax: 1 }];
  }

  function posAt(L, t) {
    var tr = L.transform;
    if (tr.position.dimensionsSeparated) return [tr.xPosition.valueAtTime(t, false), tr.yPosition.valueAtTime(t, false)];
    return tr.position.valueAtTime(t, false);
  }

  function shifted(v, d, ax) {
    if (ax >= 0) return v + d[ax];
    var out = v.slice(0);
    out[0] += d[0]; out[1] += d[1];
    return out;
  }

  // Move the position by deltaAt(time) at every key (or once when unkeyed).
  function shiftPosition(L, deltaAt) {
    var list = posProps(L), t = L.containingComp.time;
    for (var i = 0; i < list.length; i++) {
      var p = list[i].p, ax = list[i].ax;
      if (p.numKeys === 0) p.setValue(shifted(p.value, deltaAt(t), ax));
      else for (var k = 1; k <= p.numKeys; k++) p.setValueAtKey(k, shifted(p.keyValue(k), deltaAt(p.keyTime(k)), ax));
    }
  }

  // Content box of a 2D layer in its parent's space at time t (anchor, scale and rotation applied).
  function boundsOf(L, t) {
    var r = L.sourceRectAtTime(t, false), tr = L.transform;
    var a = tr.anchorPoint.valueAtTime(t, false), p = posAt(L, t), s = tr.scale.valueAtTime(t, false);
    var rot = (L.threeDLayer ? tr.zRotation : tr.rotation).valueAtTime(t, false) * Math.PI / 180;
    var xs = [r.left, r.left + r.width], ys = [r.top, r.top + r.height], b = { l: Infinity, t: Infinity, r: -Infinity, b: -Infinity };
    for (var i = 0; i < 2; i++) for (var j = 0; j < 2; j++) {
      var x = (xs[i] - a[0]) * s[0] / 100, y = (ys[j] - a[1]) * s[1] / 100;
      var X = p[0] + x * Math.cos(rot) - y * Math.sin(rot), Y = p[1] + x * Math.sin(rot) + y * Math.cos(rot);
      b.l = Math.min(b.l, X); b.r = Math.max(b.r, X); b.t = Math.min(b.t, Y); b.b = Math.max(b.b, Y);
    }
    return b;
  }

  function canTransform(L) {
    if (!isVisual(L)) return false;
    if (L.locked) { notice("\"" + L.name + "\" is locked"); return false; }
    return true;
  }

  // Move the anchor to a point of the content box; the layer stays where it is.
  function moveAnchor(L, fx, fy) {
    var c = L.containingComp, t = c.time, tr = L.transform, ap = tr.anchorPoint;
    if (ap.numKeys) { notice("\"" + L.name + "\" has anchor keyframes"); return false; }
    var r = L.sourceRectAtTime(t, false);
    if (!r.width && !r.height) return false;
    var old = ap.value, dx = r.left + fx * r.width - old[0], dy = r.top + fy * r.height - old[1];
    if (Math.abs(dx) < 1e-6 && Math.abs(dy) < 1e-6) return true;
    var rot = L.threeDLayer ? tr.zRotation : tr.rotation;
    // ponytail: compensates at each position key with that key's scale/rotation; animation between keys can drift.
    shiftPosition(L, function (time) {
      var s = tr.scale.valueAtTime(time, true), a = rot.valueAtTime(time, true) * Math.PI / 180;
      var x = dx * s[0] / 100, y = dy * s[1] / 100;
      return [x * Math.cos(a) - y * Math.sin(a), x * Math.sin(a) + y * Math.cos(a)];
    });
    var na = old.slice(0);
    na[0] += dx; na[1] += dy;
    ap.setValue(na);
    return true;
  }

  // Run fn with the layer unparented (AE compensates both ways, so nothing moves).
  function unparented(L, fn) {
    var p = L.parent;
    if (p) L.parent = null;
    try { fn(); } finally { if (p) L.parent = p; }
  }

  function centerLayer(L) {
    var c = L.containingComp, t = c.time;
    unparented(L, function () {
      if (!moveAnchor(L, 0.5, 0.5)) return;
      var tr = L.transform;
      if (tr.position.dimensionsSeparated) { setAt(tr.xPosition, t, c.width / 2); setAt(tr.yPosition, t, c.height / 2); }
      else setAt(tr.position, t, sameLength(tr.position.value, [c.width / 2, c.height / 2]));
    });
  }

  function fitLayer(L, horizontal) {
    var c = L.containingComp, t = c.time, r = L.sourceRectAtTime(t, false);
    var size = horizontal ? r.width : r.height;
    if (!size) return;
    var k = (horizontal ? c.width : c.height) / size * 100, sc = L.transform.scale, v = sc.valueAtTime(t, true);
    unparented(L, function () {
      if (!moveAnchor(L, 0.5, 0.5)) return;
      setAt(sc, t, sameLength(v, [v[0] < 0 ? -k : k, v[1] < 0 ? -k : k]));
    });
    centerLayer(L);
  }

  function mirror(L, axis) {
    var sc = L.transform.scale, v;
    if (sc.numKeys === 0) { v = sc.value.slice(0); v[axis] = -v[axis]; sc.setValue(v); return; }
    for (var k = 1; k <= sc.numKeys; k++) { v = sc.keyValue(k).slice(0); v[axis] = -v[axis]; sc.setValueAtKey(k, v); }
  }

  function eachTransformable(c, fn) {
    var s = selected(c), n = 0;
    for (var i = 0; i < s.length; i++) if (canTransform(s[i])) { fn(s[i]); n++; }
    if (!n) notice("select a layer");
  }

  // ---------- tools ----------
  // A one-frame adjustment layer at the time indicator, above the selection (or at the top).
  function oneFrameAdj(c) {
    var s = selected(c), t = c.time;
    var L = newLayer(c, "adjust", { inP: t, outP: t + c.frameDuration }, s.length ? s[0] : null);
    selectOnly(c, [L]);
  }

  // Stack the selected layers top-to-bottom (or left-to-right) in layer order, `gap` px apart,
  // lined up on the first layer's centre. The first layer stays where it is; animation moves along.
  function stack(c, vertical, gap) {
    var s = [], all = selected(c);
    for (var i = 0; i < all.length; i++) if (canTransform(all[i])) s.push(all[i]);
    if (s.length < 2) return notice("select two or more layers to stack");
    gap = askNumber("stackGap", "Gap between layers (px):", 20, gap);
    if (gap === null) return;
    var t = c.time, prev = null, cx = 0, cy = 0;
    for (i = 0; i < s.length; i++) {
      unparented(s[i], function () {
        var b = boundsOf(s[i], t);
        if (!prev) { prev = b; cx = (b.l + b.r) / 2; cy = (b.t + b.b) / 2; return; }
        var dx = vertical ? cx - (b.l + b.r) / 2 : prev.r + gap - b.l;
        var dy = vertical ? prev.b + gap - b.t : cy - (b.t + b.b) / 2;
        shiftPosition(s[i], function () { return [dx, dy]; });
        prev = { l: b.l + dx, r: b.r + dx, t: b.t + dy, b: b.b + dy };
      });
    }
  }

  // One adjustment layer per selected layer, matted to that layer's alpha, so its effects reach only that layer
  // (like Workflower's matted adjustment layer). The target stays visible.
  function isoAdjust(c) {
    var s = selected(c), made = [];
    for (var i = 0; i < s.length; i++) {
      if (!isVisual(s[i])) continue;
      var A = newLayer(c, "adjust", spanOf([s[i]]), s[i]);
      A.name = s[i].name + " · Adjust";
      A.setTrackMatte(s[i], TrackMatteType.ALPHA);
      if (!s[i].enabled) withUnlocked(s[i], function (L) { L.enabled = true; });  // AE hides a new matte layer
      made.push(A);
    }
    if (!made.length) return notice("select the layers the adjustment should affect");
    selectOnly(c, made);
  }

  // ---------- organize (Tidy-style project sort) ----------
  var SORT = { comps: "Comps", precomps: "Precomps", video: "Footage/Video", images: "Footage/Images", audio: "Audio",
               solids: "Solids", vectors: "Vectors", data: "Data" };
  var EXT = { video: "mov mp4 m4v avi mkv mxf webm mpg mpeg wmv flv 3gp dv r3d braw gif",
              images: "png jpg jpeg tif tiff psd exr dpx tga bmp webp heic hdr iff cin sgi dng cr2 nef arw",
              audio: "wav mp3 aif aiff m4a aac ogg flac wma", vectors: "ai eps svg pdf",
              data: "json mgjson csv tsv txt xml" };
  var KEEP = "_keep";

  function kindOf(item) {
    if (item instanceof CompItem) return item.usedIn.length ? "precomps" : "comps";
    if (!(item instanceof FootageItem)) return null;
    var src = item.mainSource;
    if (src instanceof SolidSource) return "solids";
    if (!(src instanceof FileSource) || !src.file) return null;  // placeholders
    var m = src.file.name.match(/\.([^.]+)$/), ext = m ? " " + m[1].toLowerCase() + " " : "";
    for (var k in EXT) {
      if ((" " + EXT[k] + " ").indexOf(ext) >= 0) return k === "images" && !src.isStill ? "video" : k;  // sequences
    }
    if (item.hasVideo) return src.isStill ? "images" : "video";
    return item.hasAudio ? "audio" : null;
  }

  function isRoot(f) { return same(f, app.project.rootFolder); }

  function isProtected(item) {
    for (var f = item instanceof FolderItem ? item : item.parentFolder; f && !isRoot(f); f = f.parentFolder) {
      if (f.name.toLowerCase() === KEEP) return true;
    }
    return false;
  }

  function childFolder(parent, name) {
    for (var i = 1; i <= parent.numItems; i++) {
      var it = parent.item(i);
      if (it instanceof FolderItem && it.name === name) return it;
    }
    var f = app.project.items.addFolder(name);
    f.parentFolder = parent;
    return f;
  }

  function folderAt(path) {
    var f = app.project.rootFolder, parts = path.split("/");
    for (var i = 0; i < parts.length; i++) f = childFolder(f, parts[i]);
    return f;
  }

  // Ids of the sort folders that already exist (and their parents, e.g. "Footage"): items in them may be re-sorted.
  function sortFolderIds() {
    var ids = {};
    for (var k in SORT) {
      var f = app.project.rootFolder, parts = SORT[k].split("/");
      for (var i = 0; i < parts.length && f; i++) {
        var next = null;
        for (var j = 1; j <= f.numItems && !next; j++) {
          if (f.item(j) instanceof FolderItem && f.item(j).name === parts[i]) next = f.item(j);
        }
        f = next;
        if (f) ids[f.id] = true;
      }
    }
    return ids;
  }

  // Sort loose items (and items sitting in the wrong sort folder) into type folders, leave the user's own folders
  // and anything under a "_keep" folder alone, then remove empty folders.
  function organize() {
    var items = [], moved = 0, removed = 0, sortIds = sortFolderIds(), i;
    for (i = 1; i <= app.project.numItems; i++) items.push(app.project.item(i));
    for (i = 0; i < items.length; i++) {
      var it = items[i], k = kindOf(it);
      if (!k || isProtected(it)) continue;
      if (!isRoot(it.parentFolder) && !sortIds[it.parentFolder.id]) continue;
      var dest = folderAt(SORT[k]);
      if (!same(it.parentFolder, dest)) { it.parentFolder = dest; moved++; }
    }
    for (var again = true; again;) {  // nested empties disappear one level per pass
      again = false;
      for (i = app.project.numItems; i >= 1; i--) {
        var f = app.project.item(i);
        if (f instanceof FolderItem && f.numItems === 0 && !isProtected(f)) { f.remove(); removed++; again = true; }
      }
    }
    notice("organized: moved " + moved + " items, removed " + removed + " empty folders");
  }

  // ---------- groups (a null header that parents its layers; its comment stores the membership) ----------
  function isHeader(L) { return L.comment.indexOf(GROUP_TAG) === 0 || L.comment.indexOf("AEWheel:group") === 0; }  // + groups made before the rename

  // comment = "Wursi:group|member ids|folded 0/1|id=shy;...|ids the group parented"
  function readGroup(H) {
    var p = H.comment.split("|");
    return { ids: p[1] ? p[1].split(",") : [], folded: p[2] === "1", shy: p[3] || "",
             parented: p[4] ? p[4].split(",") : [] };
  }

  function writeGroup(H, g) {
    H.comment = [GROUP_TAG, g.ids.join(","), g.folded ? "1" : "0", g.shy, g.parented.join(",")].join("|");
  }

  function baseName(H) {
    return H.name.replace(/^[▾▸]\s*/, "").replace(/\s\(\d+\)$/, "");
  }

  function byIds(H, ids) {
    var out = [];
    for (var i = 0; i < ids.length; i++) {
      var L = app.project.layerByID(Number(ids[i]));
      if (L && same(L.containingComp, H.containingComp)) out.push(L);
    }
    return out.sort(byIndex);
  }

  function directMembers(H) { return byIds(H, readGroup(H).ids); }

  function allMembers(H, out) {
    out = out || [];
    var m = directMembers(H);
    for (var i = 0; i < m.length; i++) {
      if (has(out, m[i])) continue;
      out.push(m[i]);
      if (isHeader(m[i])) allMembers(m[i], out);
    }
    return out;
  }

  function headers(c) {
    var out = [];
    for (var i = 1; i <= c.numLayers; i++) if (isHeader(c.layer(i))) out.push(c.layer(i));
    return out;
  }

  // Selected headers, else the groups that directly contain a selected layer.
  function targetGroups(c) {
    var s = selected(c), all = headers(c), out = [];
    for (var i = 0; i < s.length; i++) {
      if (isHeader(s[i])) { if (!has(out, s[i])) out.push(s[i]); continue; }
      for (var j = 0; j < all.length; j++) {
        if (has(directMembers(all[j]), s[i]) && !has(out, all[j])) out.push(all[j]);
      }
    }
    return out;
  }

  // Group the selection under a new null header: the layers move directly below it and every layer without a
  // parent is parented to it (AE keeps them in place), so moving/rotating/scaling the header moves the group.
  // The header sits at the centre of the group's content. Selected group headers bring their groups along.
  function group(c) {
    var s = selected(c);
    if (!s.length) return notice("select layers to group");
    var all = headers(c), ids = [], block = [], t = c.time, box = null, i;
    for (i = 0; i < s.length; i++) {
      ids.push(String(s[i].id));
      if (!has(block, s[i])) block.push(s[i]);
      if (isHeader(s[i])) {
        var m = allMembers(s[i]);
        for (var j = 0; j < m.length; j++) if (!has(block, m[j])) block.push(m[j]);
      }
    }
    block.sort(byIndex);
    for (i = 0; i < block.length; i++) {
      if (!isVisual(block[i]) || block[i].parent || block[i].threeDLayer || isHeader(block[i])) continue;
      var b = boundsOf(block[i], t);
      box = box ? { l: Math.min(box.l, b.l), t: Math.min(box.t, b.t), r: Math.max(box.r, b.r), b: Math.max(box.b, b.b) } : b;
    }
    var sp = spanOf(block), H = c.layers.addNull(Math.max(sp.outP - sp.inP, c.frameDuration));
    H.name = OPEN + "Group " + (all.length + 1);
    applyLabel(H, "null");
    H.moveBefore(block[0]);
    H.startTime = sp.inP; H.inPoint = sp.inP; H.outPoint = sp.outP;
    H.transform.position.setValue(sameLength(H.transform.position.value,
      box ? [(box.l + box.r) / 2, (box.t + box.b) / 2] : [c.width / 2, c.height / 2]));
    var prev = H, parented = [];
    for (i = 0; i < block.length; i++) {
      withUnlocked(block[i], function (L) {
        L.moveAfter(prev);
        if (!L.parent && has(s, L)) { L.parent = H; parented.push(String(L.id)); }
      });
      prev = block[i];
    }
    writeGroup(H, { ids: ids, folded: false, shy: "", parented: parented });
    selectOnly(c, [H]);
  }

  function setFold(H, fold) {
    var g = readGroup(H);
    if (g.folded === fold) return;
    var m = allMembers(H), i;
    if (fold) {
      var saved = [];
      for (i = 0; i < m.length; i++) {
        saved.push(m[i].id + "=" + (m[i].shy ? 1 : 0));
        withUnlocked(m[i], function (L) { L.shy = true; });
      }
      g.shy = saved.join(";");
      H.name = SHUT + baseName(H) + " (" + m.length + ")";
    } else {
      var map = {}, pairs = g.shy ? g.shy.split(";") : [];
      for (i = 0; i < pairs.length; i++) { var kv = pairs[i].split("="); map[kv[0]] = kv[1] === "1"; }
      for (i = 0; i < m.length; i++) {
        var shy = map.hasOwnProperty(String(m[i].id)) ? map[String(m[i].id)] : false;
        withUnlocked(m[i], function (L) { L.shy = shy; });
      }
      g.shy = "";
      H.name = OPEN + baseName(H);
    }
    g.folded = fold;
    writeGroup(H, g);
  }

  function fold(c) {
    var hs = targetGroups(c);
    if (!hs.length) hs = headers(c);
    if (!hs.length) return notice("no groups in this comp");
    var on = !readGroup(hs[0]).folded;
    for (var i = 0; i < hs.length; i++) setFold(hs[i], on);
    // ponytail: Hide Shy Layers is comp-wide, so the user's own shy layers hide too.
    if (on) c.hideShyLayers = true;
  }

  // Remove the header; layers it parented are released in place.
  function ungroup(c) {
    var hs = targetGroups(c);
    if (!hs.length) return notice("select a group header or a layer inside a group");
    var freed = [];
    for (var i = 0; i < hs.length; i++) {
      var H = hs[i];
      setFold(H, false);
      var kids = byIds(H, readGroup(H).parented);
      for (var j = 0; j < kids.length; j++) {
        if (same(kids[j].parent, H)) withUnlocked(kids[j], function (L) { L.parent = null; });
      }
      var m = directMembers(H);
      for (j = 0; j < m.length; j++) freed.push(m[j]);
      withUnlocked(H, function (L) { L.remove(); });
    }
    selectOnly(c, freed);
  }

  // Header + everything in the group, ready to drag in the timeline, copy or duplicate as one block.
  function selectGroup(c) {
    var hs = targetGroups(c), out = [];
    if (!hs.length) return notice("select a group header or a layer inside a group");
    for (var i = 0; i < hs.length; i++) {
      if (!has(out, hs[i])) out.push(hs[i]);
      var m = allMembers(hs[i]);
      for (var j = 0; j < m.length; j++) if (!has(out, m[j])) out.push(m[j]);
    }
    selectOnly(c, out);
  }


  // ---------- keyframes ----------
  // Properties with selected keyframes; a property alone (no keys picked) counts for the loop tools.
  function keyedProps(c, needKeys) {
    var sp = c.selectedProperties, out = [];
    for (var i = 0; i < sp.length; i++) {
      var p = sp[i];
      if (p.propertyType !== PropertyType.PROPERTY) continue;
      if (needKeys ? p.selectedKeys.length : p.numKeys) out.push(p);
    }
    return out;
  }

  function eachKey(c, fn) {
    var ps = keyedProps(c, true);
    if (!ps.length) return notice("select keyframes");
    for (var i = 0; i < ps.length; i++) {
      var ks = ps[i].selectedKeys;
      // Some properties can't take every interpolation (Source Text only holds): skip what AE refuses.
      for (var j = 0; j < ks.length; j++) { try { fn(ps[i], ks[j]); } catch (e) {} }
    }
  }

  // ---------- eases: curves and Kease presets ----------
  // An ease is keyframes on unit time/value (a Kease preset's own model): t, v, eases {inf %, speed in value per unit
  // time}, types. Applied to each pair of neighbouring selected keys (one selected key: the segments either side):
  // in-between keys are added at their share of the time and value, and the eases scaled to the real change.
  var BEZ = KeyframeInterpolationType.BEZIER, LIN = KeyframeInterpolationType.LINEAR, HOLD = KeyframeInterpolationType.HOLD;

  function curveKeys(x1, y1, x2, y2) {
    x1 = Math.max(0.001, Math.min(1, x1)); x2 = Math.max(0, Math.min(0.999, x2));
    return [{ t: 0, v: 0, inInf: 33, inSpeed: 0, outInf: x1 * 100, outSpeed: y1 / x1, inT: BEZ, outT: BEZ },
            { t: 1, v: 1, inInf: (1 - x2) * 100, inSpeed: (1 - y2) / (1 - x2), outInf: 33, outSpeed: 0, inT: BEZ, outT: BEZ }];
  }

  // Minimal JSON reader (ExtendScript has no JSON object; a preset file is data, so no eval).
  function parseJSON(text) {
    var i = 0;
    function ws() { while (i < text.length && " \t\r\n".indexOf(text.charAt(i)) >= 0) i++; }
    function val() {
      ws();
      var ch = text.charAt(i);
      if (ch === "{") {
        var o = {}; i++; ws();
        if (text.charAt(i) === "}") { i++; return o; }
        for (;;) { ws(); var k = val(); ws(); i++; o[k] = val(); ws(); if (text.charAt(i++) === "}") return o; }
      }
      if (ch === "[") {
        var a = []; i++; ws();
        if (text.charAt(i) === "]") { i++; return a; }
        for (;;) { a.push(val()); ws(); if (text.charAt(i++) === "]") return a; }
      }
      if (ch === '"') {
        var s = ""; i++;
        while (text.charAt(i) !== '"') {
          if (text.charAt(i) === "\\") { i++; var e = text.charAt(i); s += e === "n" ? "\n" : e === "t" ? "\t" : e === "u" ? String.fromCharCode(parseInt(text.substr(i + 1, 4), 16)) : e; if (e === "u") i += 4; }
          else s += text.charAt(i);
          i++;
        }
        i++; return s;
      }
      if (text.substr(i, 4) === "true") { i += 4; return true; }
      if (text.substr(i, 5) === "false") { i += 5; return false; }
      if (text.substr(i, 4) === "null") { i += 4; return null; }
      var m = /^-?\d+(\.\d+)?([eE][+-]?\d+)?/.exec(text.substr(i, 40));
      if (!m) throw new Error("bad JSON at " + i);
      i += m[0].length; return parseFloat(m[0]);
    }
    return val();
  }

  var TYPES = { 6612: LIN, 6613: BEZ, 6614: HOLD };
  function keaseKeys(rel) {
    if (rel.indexOf("..") >= 0) return null;
    var f = File(Folder.userData.fsName + "/Kease/Presets/" + rel + ".kease");
    if (!f.exists) return null;
    f.encoding = "UTF-8";
    f.open("r");
    var data = parseJSON(f.read()).presetData, out = [];
    f.close();
    for (var k = 0; k < data.length; k++) {
      var d = data[k], ei = d.tempEaseIn && d.tempEaseIn[0], eo = d.tempEaseOut && d.tempEaseOut[0];
      out.push({ t: d.time, v: d.value, inInf: ei ? ei.influence : 33, inSpeed: ei ? ei.speed : 0,
                 outInf: eo ? eo.influence : 33, outSpeed: eo ? eo.speed : 0,
                 inT: TYPES[d.intTypeIn] || BEZ, outT: TYPES[d.intTypeOut] || BEZ });
    }
    return out.length >= 2 ? out : null;
  }

  function lerp(a, b, f) {
    if (typeof a === "number") return a + (b - a) * f;
    var out = [];
    for (var i = 0; i < a.length; i++) out.push(a[i] + (b[i] - a[i]) * f);
    return out;
  }

  // A value clamped to what the property takes (an anticipation dips below 0, Opacity can't).
  function clampTo(p, v) {
    if (!p.hasMin && !p.hasMax) return v;
    function c(x) { return Math.min(p.hasMax ? p.maxValue : x, Math.max(p.hasMin ? p.minValue : x, x)); }
    if (typeof v === "number") return c(v);
    for (var i = 0; i < v.length; i++) v[i] = c(v[i]);
    return v;
  }

  // dims eases for one side of a key: speed is a share of each dimension's change per unit time.
  function easeOf(dims, change, dt, inf, speed, spatial) {
    var out = [];
    for (var d = 0; d < dims; d++) {
      var s = speed * change[d] / dt;
      out.push(new KeyframeEase(spatial ? Math.abs(s) : s, Math.max(0.1, Math.min(100, inf))));
    }
    return out;
  }

  // ponytail: in-between keys on a spatial property get AE's default spatial tangents (fine for straight moves; a
  // curved motion path may bend differently). Values that aren't numbers (paths, text) get the eases only.
  // (No nested function here: ExtendScript closures over this function's vars gave NaN on Position.)
  function easeSegment(p, a, keys) {
    var t0 = p.keyTime(a), t1 = p.keyTime(a + 1), v0 = p.keyValue(a), v1 = p.keyValue(a + 1), dt = t1 - t0, n = keys.length;
    var numeric = typeof v0 === "number" || (v0 instanceof Array && typeof v0[0] === "number");
    var i, k, dims = p.keyInTemporalEase(a).length, change = [];
    if (p.isSpatial && numeric) {
      var dist = 0;
      for (i = 0; i < v0.length; i++) dist += (v1[i] - v0[i]) * (v1[i] - v0[i]);
      change.push(Math.sqrt(dist));
    } else for (i = 0; i < dims; i++) change.push(!numeric ? 0 : typeof v0 === "number" ? v1 - v0 : v1[i] - v0[i]);
    if (numeric) for (i = 1; i < n - 1; i++) p.setValueAtTime(t0 + keys[i].t * dt, clampTo(p, lerp(v0, v1, keys[i].v)));
    var last = numeric ? a + n - 1 : a + 1;
    for (k = a; k <= last; k++) {
      var K = keys[k === last ? n - 1 : k - a], first = k === a, end = k === last;
      // Type first: switching a key to bezier afterwards would reset the eases just set.
      p.setInterpolationTypeAtKey(k, first ? p.keyInInterpolationType(k) : K.inT, end ? p.keyOutInterpolationType(k) : K.outT);
      var inE = first ? p.keyInTemporalEase(k) : easeOf(dims, change, dt, K.inInf, K.inSpeed, p.isSpatial);
      var outE = end ? p.keyOutTemporalEase(k) : easeOf(dims, change, dt, K.outInf, K.outSpeed, p.isSpatial);
      p.setTemporalEaseAtKey(k, inE, outE);
    }
  }

  function applyEase(c, keys) {
    if (!keys) return notice("couldn't read that ease preset");
    var ps = keyedProps(c, true);
    if (!ps.length) return notice("select keyframes");
    for (var i = 0; i < ps.length; i++) {
      var p = ps[i], sel = p.selectedKeys, segs = [];
      for (var j = 0; j < sel.length; j++) if (j + 1 < sel.length && sel[j + 1] === sel[j] + 1) segs.push(sel[j]);
      if (sel.length === 1) {
        if (sel[0] > 1) segs.push(sel[0] - 1);
        if (sel[0] < p.numKeys) segs.push(sel[0]);
      }
      // Last segment first: its in-between keys don't shift the earlier segments' indices.
      for (j = segs.length - 1; j >= 0; j--) { try { easeSegment(p, segs[j], keys); } catch (e) { notice(p.name + ": " + e.toString()); } }
    }
  }

  function interp(c, type) { eachKey(c, function (p, k) { p.setInterpolationTypeAtKey(k, type, type); }); }

  // Segment value delta per ease dimension: for spatial properties (1 temporal ease dim), sample the actual
  // motion-path arc length so curved Position paths normalize accurately just like AE's Speed Graph.
  function segChange(p, a) {
    var t0 = p.keyTime(a), t1 = p.keyTime(a + 1), v0 = p.keyValue(a), v1 = p.keyValue(a + 1);
    var numeric = typeof v0 === "number" || (v0 instanceof Array && typeof v0[0] === "number");
    var dims = p.keyInTemporalEase(a).length, change = [], i;
    if (p.isSpatial && numeric) {
      var steps = 16, dist = 0, prev = v0;
      for (var s = 1; s <= steps; s++) {
        var cur = s === steps ? v1 : p.valueAtTime(t0 + (t1 - t0) * (s / steps), false), d2 = 0;
        for (i = 0; i < prev.length; i++) d2 += (cur[i] - prev[i]) * (cur[i] - prev[i]);
        dist += Math.sqrt(d2);
        prev = cur;
      }
      change.push(dist);
    } else for (i = 0; i < dims; i++) change.push(!numeric ? 0 : typeof v0 === "number" ? v1 - v0 : v1[i] - v0[i]);
    return { dt: t1 - t0, change: change, dims: dims };
  }

  // Normalize one side's KeyframeEase array by the segment's average velocity (change[d] / dt) so the curve
  // shape reproduces faithfully across different durations, value deltas, directions, and property types.
  function normSide(eases, info) {
    var ratios = [], infs = [], scalarSum = 0, scalarN = 0, i;
    for (i = 0; i < eases.length; i++) {
      var avg = info && info.dt > 1e-6 ? info.change[Math.min(i, info.change.length - 1)] / info.dt : 0;
      var r = Math.abs(avg) > 1e-6 ? eases[i].speed / avg : 0;
      ratios.push(r);
      infs.push(Math.max(0.1, Math.min(100, eases[i].influence)));
      if (Math.abs(avg) > 1e-6) { scalarSum += r; scalarN++; }
    }
    return { ratios: ratios, infs: infs, scalar: scalarN ? scalarSum / scalarN : 0, inf: infs.length ? infs[0] : 33.33 };
  }

  function denormSide(side, info) {
    var out = [], sameDims = side.ratios.length === info.dims, i;
    for (i = 0; i < info.dims; i++) {
      var r = sameDims ? side.ratios[i] : side.scalar;
      var inf = sameDims ? side.infs[i] : side.inf;
      var avg = info.dt > 1e-6 ? info.change[i] / info.dt : 0;
      var s = r * avg;
      if (!isFinite(s)) s = 0;
      out.push(new KeyframeEase(s, Math.max(0.1, Math.min(100, inf))));
    }
    return out;
  }

  // Copy the normalized ease curve(s) across the selected keyframes (like EaseCopy):
  // - 2+ keys selected: copies every adjacent segment's outgoing + incoming normalized ease and interpolation.
  // - 1 key selected: copies its normalized incoming (from k-1..k) and outgoing (from k..k+1) ease.
  function copyEase(c) {
    var ps = keyedProps(c, true);
    if (!ps.length) return notice("select keyframes to copy their ease");
    var p = ps[0], sel = p.selectedKeys, segs = [], i;
    if (sel.length >= 2) {
      for (i = 0; i + 1 < sel.length; i++) {
        var a = sel[i], b = sel[i + 1];
        if (b !== a + 1) continue;
        var info = segChange(p, a);
        segs.push({
          outT: p.keyOutInterpolationType(a), inT: p.keyInInterpolationType(b),
          outS: normSide(p.keyOutTemporalEase(a), info), inS: normSide(p.keyInTemporalEase(b), info),
          contA: p.keyTemporalContinuous(a), contB: p.keyTemporalContinuous(b)
        });
      }
      if (segs.length) {
        $.global.WURSI_EASE = { mode: "segs", segs: segs };
        return notice("copied " + (segs.length === 1 ? "ease curve" : segs.length + " ease curves") + " from " + p.name);
      }
    }
    var k = sel[0];
    var inInfo = k > 1 ? segChange(p, k - 1) : null, outInfo = k < p.numKeys ? segChange(p, k) : null;
    $.global.WURSI_EASE = {
      mode: "single",
      inT: p.keyInInterpolationType(k), outT: p.keyOutInterpolationType(k),
      inS: normSide(p.keyInTemporalEase(k), inInfo), outS: normSide(p.keyOutTemporalEase(k), outInfo)
    };
    notice("copied keyframe ease from " + p.name);
  }

  // Paste the copied normalized ease curve(s), scaling speeds to each target segment's velocity and preserving
  // untouched outer handles on the first/last selected keyframes.
  function pasteEase(c) {
    var src = $.global.WURSI_EASE;
    if (!src) return notice("copy an ease first");
    var ps = keyedProps(c, true);
    if (!ps.length) return notice("select keyframes to paste the ease");
    var BEZ = KeyframeInterpolationType.BEZIER;
    for (var pi = 0; pi < ps.length; pi++) {
      var p = ps[pi], sel = p.selectedKeys, j;
      if (src.mode === "segs" && sel.length >= 2) {
        var segIdx = 0;
        for (j = 0; j + 1 < sel.length; j++) {
          var a = sel[j], b = sel[j + 1];
          if (b !== a + 1) continue;
          var seg = src.segs[Math.min(segIdx, src.segs.length - 1)];
          if (src.segs.length > 1) segIdx++;
          var info = segChange(p, a);
          // Key a: preserve existing incoming side, apply copied outgoing side
          var aInT = p.keyInInterpolationType(a), aInE = p.keyInTemporalEase(a);
          p.setTemporalAutoBezierAtKey(a, false);
          p.setTemporalContinuousAtKey(a, false);
          p.setInterpolationTypeAtKey(a, aInT, seg.outT);
          if (aInT === BEZ || seg.outT === BEZ)
            p.setTemporalEaseAtKey(a, aInE, seg.outT === BEZ ? denormSide(seg.outS, info) : p.keyOutTemporalEase(a));
          // Key b: apply copied incoming side, preserve existing outgoing side
          var bOutT = p.keyOutInterpolationType(b), bOutE = p.keyOutTemporalEase(b);
          p.setTemporalAutoBezierAtKey(b, false);
          p.setTemporalContinuousAtKey(b, false);
          p.setInterpolationTypeAtKey(b, seg.inT, bOutT);
          if (seg.inT === BEZ || bOutT === BEZ)
            p.setTemporalEaseAtKey(b, seg.inT === BEZ ? denormSide(seg.inS, info) : p.keyInTemporalEase(b), bOutE);
        }
      } else {
        // Single-key target (or single-key copy): apply normalized in/out sides to each selected key
        var inS = src.mode === "segs" ? src.segs[0].inS : src.inS;
        var outS = src.mode === "segs" ? src.segs[0].outS : src.outS;
        var inT = src.mode === "segs" ? src.segs[0].inT : src.inT;
        var outT = src.mode === "segs" ? src.segs[0].outT : src.outT;
        for (j = 0; j < sel.length; j++) {
          var k = sel[j];
          p.setTemporalAutoBezierAtKey(k, false);
          p.setTemporalContinuousAtKey(k, false);
          p.setInterpolationTypeAtKey(k, inT, outT);
          if (inT === BEZ || outT === BEZ) {
            var inE = (inT === BEZ && k > 1) ? denormSide(inS, segChange(p, k - 1)) : p.keyInTemporalEase(k);
            var outE = (outT === BEZ && k < p.numKeys) ? denormSide(outS, segChange(p, k)) : p.keyOutTemporalEase(k);
            p.setTemporalEaseAtKey(k, inE, outE);
          }
        }
      }
    }
  }

  function loop(c, type) {
    var ps = keyedProps(c, false), n = 0;
    for (var i = 0; i < ps.length; i++) {
      if (!ps[i].canSetExpression) continue;
      ps[i].expression = 'loopOut("' + type + '")';
      n++;
    }
    if (!n) notice("select an animated property or its keyframes");
  }

  // ---------- masks ----------
  function selectedOf(c, test) {
    var sp = c.selectedProperties, out = [];
    for (var i = 0; i < sp.length; i++) if (test(sp[i])) out.push(sp[i]);
    return out;
  }
  function masks(c) { return selectedOf(c, function (p) { return p.matchName === "ADBE Mask Atom"; }); }
  function effects(c) { return selectedOf(c, function (p) { return p.isEffect; }); }
  function byIndexDesc(a, b) { return b.propertyIndex - a.propertyIndex; }
  function layerOf(p) { return p.propertyGroup(p.propertyDepth); }

  function eachMask(c, fn) {
    var ms = masks(c);
    if (!ms.length) return notice("select a mask");
    for (var i = 0; i < ms.length; i++) fn(ms[i]);
  }

  var MASK_MODES = { add: MaskMode.ADD, sub: MaskMode.SUBTRACT, "int": MaskMode.INTERSECT, none: MaskMode.NONE };

  function featherMasks(c, px) {
    eachMask(c, function (m) { setAt(m.property("ADBE Mask Feather"), c.time, [px, px]); });
  }

  function expandMasks(c, d) {
    eachMask(c, function (m) {
      var p = m.property("ADBE Mask Offset");
      setAt(p, c.time, p.valueAtTime(c.time, false) + d);
    });
  }

  function deleteMasks(c) {
    var ms = masks(c).sort(byIndexDesc);  // last first, so earlier indices stay valid
    if (!ms.length) return notice("select a mask");
    for (var i = 0; i < ms.length; i++) ms[i].remove();
  }

  // A filled shape layer per mask, its path (with keyframes) in the mask's layer space and placed over it.
  function masksToShapes(c) {
    var ms = masks(c), made = [];
    if (!ms.length) return notice("select a mask");
    for (var i = 0; i < ms.length; i++) {
      var m = ms[i], L = layerOf(m), S = c.layers.addShape();
      S.name = L.name + " – " + m.name;
      S.moveBefore(L);
      S.startTime = L.startTime; S.inPoint = L.inPoint; S.outPoint = L.outPoint;
      var g = S.property("ADBE Root Vectors Group").addProperty("ADBE Vector Group");
      var path = g.property("ADBE Vectors Group").addProperty("ADBE Vector Shape - Group").property("ADBE Vector Shape");
      g.property("ADBE Vectors Group").addProperty("ADBE Vector Graphic - Fill");
      copyProp(m.property("ADBE Mask Shape"), path);
      // Shape coordinates = the source layer's space: sit at that layer's origin, then let go keeping the placement.
      S.transform.anchorPoint.setValue([0, 0]);
      S.parent = L;
      S.transform.position.setValue([0, 0]);
      S.setParentWithJump();
      made.push(S);
    }
    selectOnly(c, made);
  }

  // ---------- effects ----------
  function eachEffect(c, order, fn) {
    var fx = effects(c).sort(order);
    if (!fx.length) return notice("select an effect");
    for (var i = 0; i < fx.length; i++) fn(fx[i]);
  }

  function moveEffect(fx, d) {
    var to = fx.propertyIndex + d;
    if (to >= 1 && to <= fx.parentProperty.numProperties) fx.moveTo(to);
  }

  // ---------- text ----------
  function textLayers(c) {
    var s = selected(c), out = [];
    for (var i = 0; i < s.length; i++) if (s[i] instanceof TextLayer) out.push(s[i]);
    return out;
  }

  function sourceText(L) { return L.property("ADBE Text Properties").property("ADBE Text Document"); }

  // One layer per hard line break. Each copy keeps every line but its own blank, so the line stays exactly where it
  // was (same paragraph, leading and justification) without measuring anything.
  function splitLines(c) {
    var ts = textLayers(c), made = [];
    if (!ts.length) return notice("select a text layer");
    for (var i = 0; i < ts.length; i++) {
      var L = ts[i], st = sourceText(L);
      if (st.numKeys) { notice(L.name + ": source text is animated, skipped"); continue; }
      var lines = st.value.text.split(/\r\n|\r|\n/);
      if (lines.length < 2) continue;
      for (var j = lines.length - 1; j >= 0; j--) {
        if (!lines[j].replace(/\s+/g, "")) continue;
        var keep = [];
        for (var k = 0; k < lines.length; k++) keep.push(k === j ? lines[k] : "");
        var D = L.duplicate(), doc = sourceText(D).value;
        doc.text = keep.join("\r");
        sourceText(D).setValue(doc);
        D.name = lines[j];
        made.push(D);
      }
      withUnlocked(L, function (x) { x.remove(); });
    }
    if (made.length) selectOnly(c, made);
  }

  // A text animator revealing the characters from the playhead: opacity 0 over a range whose start runs 0 -> 100%.
  // Typewriter: hard steps (smoothness 0), a couple of frames a character. Fade: soft, rising a little.
  function revealText(c, soft) {
    var ts = textLayers(c);
    if (!ts.length) return notice("select a text layer");
    for (var i = 0; i < ts.length; i++) {
      var L = ts[i], n = sourceText(L).value.text.length, t0 = Math.max(c.time, L.inPoint);
      var dur = soft ? Math.min(2, 0.6 + n * c.frameDuration) : Math.max(0.3, Math.min(4, n * 2 * c.frameDuration));
      var an = L.property("ADBE Text Properties").property("ADBE Text Animators").addProperty("ADBE Text Animator");
      an.name = soft ? "Fade In" : "Typewriter";
      var props = an.property("ADBE Text Animator Properties");
      props.addProperty("ADBE Text Opacity").setValue(0);
      if (soft) props.addProperty("ADBE Text Position 3D").setValue([0, 24, 0]);
      var sel = an.property("ADBE Text Selectors").addProperty("ADBE Text Selector");
      if (!soft) sel.property("ADBE Text Range Advanced").property("ADBE Text Selector Smoothness").setValue(0);
      var start = sel.property("ADBE Text Percent Start");
      start.setValueAtTime(t0, 0);
      start.setValueAtTime(t0 + dur, 100);
      if (soft) {
        var e = [new KeyframeEase(0, 60)];
        start.setTemporalEaseAtKey(1, e, e);
        start.setTemporalEaseAtKey(2, e, e);
      }
    }
  }

  function textToShapes(c) {
    if (!textLayers(c).length) return notice("select a text layer");
    app.executeCommand(app.findMenuCommandId("Create Shapes from Text") || 3781);
  }

  // ---------- shape layers ----------
  var OPS = { trim: "ADBE Vector Filter - Trim", repeater: "ADBE Vector Filter - Repeater", round: "ADBE Vector Filter - RC",
              offset: "ADBE Vector Filter - Offset", zigzag: "ADBE Vector Filter - Zigzag",
              wiggle: "ADBE Vector Filter - Roughen" };

  function addOperator(c, op) {
    var s = selected(c), n = 0;
    for (var i = 0; i < s.length; i++) {
      if (!(s[i] instanceof ShapeLayer)) continue;
      var root = s[i].property("ADBE Root Vectors Group");
      if (!root.canAddProperty(OPS[op])) continue;
      var p = withUnlocked(s[i], function () { return root.addProperty(OPS[op]); });
      n++;
      if (op === "trim") {  // drawn on over a second from the playhead, eased
        var end = p.property("ADBE Vector Trim End"), t0 = Math.max(c.time, s[i].inPoint), e = [new KeyframeEase(0, 75)];
        end.setValueAtTime(t0, 0);
        end.setValueAtTime(t0 + 1, 100);
        end.setTemporalEaseAtKey(1, e, e);
        end.setTemporalEaseAtKey(2, e, e);
      }
    }
    if (!n) notice("select a shape layer");
  }

  // ---------- solids, precomps, cameras ----------
  function isSolid(L) { return L instanceof AVLayer && !!L.source && L.source.mainSource instanceof SolidSource; }
  function solids(c) {
    var s = selected(c), out = [];
    for (var i = 0; i < s.length; i++) if (isSolid(s[i])) out.push(s[i]);
    return out;
  }

  // ponytail: resizes the solid's source, so other layers using the same solid change too (AE's Solid Settings does
  // the same unless "affect all layers" is off). Make a fresh solid per layer if that bites.
  function fitComp(c) {
    var ss = solids(c);
    if (!ss.length) return notice("select a solid");
    for (var i = 0; i < ss.length; i++) {
      withUnlocked(ss[i], function (L) {
        L.source.width = c.width;
        L.source.height = c.height;
        setAt(L.transform.anchorPoint, c.time, sameLength(L.transform.anchorPoint.value, [c.width / 2, c.height / 2]));
        setAt(L.transform.scale, c.time, sameLength(L.transform.scale.value, [100, 100, 100]));
        centerLayer(L);
      });
    }
  }

  function eachSelected(c, test, what, fn) {
    var s = selected(c), n = 0;
    for (var i = 0; i < s.length; i++) if (test(s[i])) { withUnlocked(s[i], fn); n++; }
    if (!n) notice("select " + what);
  }
  function isPrecomp(L) { return L instanceof AVLayer && L.source instanceof CompItem; }
  function isCamera(L) { return L instanceof CameraLayer; }

  // A 3D null at the layer's position; the layer is parented to it (keeping its place), ready to move/orbit the rig.
  function nullRig(c) {
    var s = selected(c), made = [];
    for (var i = 0; i < s.length; i++) {
      var L = s[i], n = c.layers.addNull();
      n.threeDLayer = true;
      n.name = L.name + " Rig";
      applyLabel(n, "null");
      n.moveBefore(L);
      n.startTime = L.startTime; n.inPoint = L.inPoint; n.outPoint = L.outPoint;
      var pos = L.transform.position;
      if (!pos.dimensionsSeparated) n.transform.position.setValue(sameLength([0, 0, 0], pos.valueAtTime(c.time, false)));
      if (L.parent) n.setParentWithJump(L.parent);
      withUnlocked(L, function (x) { x.setParentWithJump(n); });
      made.push(n);
    }
    if (!made.length) return notice("select a camera or layer");
    selectOnly(c, made);
  }

  // ---------- dispatch ----------
  var ACTIONS = {
    precomp: precomp, unprecomp: unprecomp, sequence: sequence, frameseq: frameSeq, truedupe: truedupe,
    center: function (c) { eachTransformable(c, centerLayer); },
    fitw: function (c) { eachTransformable(c, function (L) { fitLayer(L, true); }); },
    fith: function (c) { eachTransformable(c, function (L) { fitLayer(L, false); }); },
    mirrorh: function (c) { eachTransformable(c, function (L) { mirror(L, 0); }); },
    mirrorv: function (c) { eachTransformable(c, function (L) { mirror(L, 1); }); },
    group: group, fold: fold, ungroup: ungroup, select: selectGroup,
    adj1: oneFrameAdj, isoadj: isoAdjust, organize: organize,
    stackv: function (c, gap) { stack(c, true, gap); },
    stackh: function (c, gap) { stack(c, false, gap); },
    linear: function (c) { interp(c, KeyframeInterpolationType.LINEAR); },
    hold: function (c) { interp(c, KeyframeInterpolationType.HOLD); },
    copyease: copyEase, pasteease: pasteEase,
    minvert: function (c) { eachMask(c, function (m) { m.inverted = !m.inverted; }); },
    mdelete: deleteMasks, mtoshape: masksToShapes,
    fxtoggle: function (c) { eachEffect(c, byIndexDesc, function (fx) { fx.enabled = !fx.enabled; }); },
    fxdup: function (c) { eachEffect(c, byIndexDesc, function (fx) { fx.duplicate(); }); },
    fxdel: function (c) { eachEffect(c, byIndexDesc, function (fx) { fx.remove(); }); },
    fxup: function (c) { eachEffect(c, function (a, b) { return a.propertyIndex - b.propertyIndex; },
                                    function (fx) { moveEffect(fx, -1); }); },
    fxdown: function (c) { eachEffect(c, byIndexDesc, function (fx) { moveEffect(fx, 1); }); },
    splitlines: splitLines, typewriter: function (c) { revealText(c, false); }, fadein: function (c) { revealText(c, true); },
    toshapes: textToShapes,
    fitcomp: fitComp,
    toadjust: function (c) { eachSelected(c, isSolid, "a solid", function (L) { L.adjustmentLayer = true; }); },
    openpre: function (c) {
      var s = selected(c);
      for (var i = 0; i < s.length; i++) if (isPrecomp(s[i])) return s[i].source.openInViewer();
      notice("select a precomp layer");
    },
    collapse: function (c) { eachSelected(c, isPrecomp, "a precomp layer", function (L) { L.collapseTransformation = !L.collapseTransformation; }); },
    timeremap: function (c) { eachSelected(c, function (L) { return L.canSetTimeRemapEnabled; }, "a precomp or footage layer",
                                           function (L) { L.timeRemapEnabled = true; }); },
    nullrig: nullRig,
    dof: function (c) {
      eachSelected(c, isCamera, "a camera", function (L) {
        var d = L.property("ADBE Camera Options Group").property("ADBE Camera Depth of Field");
        setAt(d, c.time, d.valueAtTime(c.time, false) ? 0 : 1);
      });
    }
  };

  function action(id) {
    if (ACTIONS[id]) return ACTIONS[id];
    if (EFFECTS[id]) return function (c) { applyEffect(c, EFFECTS[id]); };
    if (id === "solid" || id === "null" || id === "camera" || id === "adjust") {
      return function (c) { createLayer(c, id); };
    }
    var m = /^curve:([-\d.]+),([-\d.]+),([-\d.]+),([-\d.]+)$/.exec(id);
    if (m) return function (c) { applyEase(c, curveKeys(+m[1], +m[2], +m[3], +m[4])); };
    if (id.indexOf("kease:") === 0) return function (c) { applyEase(c, keaseKeys(id.substr(6))); };
    if (id.indexOf("loop_") === 0) return function (c) { loop(c, id.substr(5)); };
    if (MASK_MODES[id.substr(6)] !== undefined && id.indexOf("mmode_") === 0) {
      return function (c) { eachMask(c, function (mk) { mk.maskMode = MASK_MODES[id.substr(6)]; }); };
    }
    if (id.indexOf("mfeather_") === 0) return function (c) { featherMasks(c, parseInt(id.substr(9), 10)); };
    if (id.indexOf("mexp_") === 0) {
      return function (c) { expandMasks(c, (id.charAt(5) === "m" ? -1 : 1) * parseInt(id.substr(6), 10)); };
    }
    if (id.indexOf("op_") === 0 && OPS[id.substr(3)]) return function (c) { addOperator(c, id.substr(3)); };
    var a = ANCHORS[id.replace("anchor_", "")];
    if (a && id.indexOf("anchor_") === 0) {
      return function (c) { eachTransformable(c, function (L) { unparented(L, function () { moveAnchor(L, a[0], a[1]); }); }); };
    }
    return null;
  }

  // `arg` lets tests pass the value a tool would otherwise ask for (gap, frames).
  function run(id, arg) {
    if (id === "settings") {
      var cmd = app.findMenuCommandId("Wursi");
      if (cmd) app.executeCommand(cmd);
      else alert("The Wursi settings panel isn't installed. Run install.cmd (or build.cmd from source) again, then restart After Effects.", "Wursi");
      return;
    }
    var fn = action(id), c = activeComp();
    var name = LABELS[id] || (id.indexOf("kease:") === 0 ? "Kease " + id.substr(id.lastIndexOf("/") + 1) : id.indexOf("curve:") === 0 ? "Ease" : null);
    if (!fn) return notice("unknown action " + id);
    if (!c && id !== "organize") return notice("open a composition first");
    app.beginUndoGroup("Wursi: " + (name || id.replace("anchor_", "Anchor ").toUpperCase()));
    try { fn(c, arg); }
    catch (e) {
      if ($.global.WURSI_TEST) throw e;
      alert("Wursi – " + (name || id) + ":\n" + e.toString() + (e.line ? " (line " + e.line + ")" : ""));
    } finally { app.endUndoGroup(); }
  }

  return { run: run };
})();
