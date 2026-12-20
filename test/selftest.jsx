// AE Wheel self-test. Run in a fresh, EMPTY After Effects project:
//   "G:\ae\Adobe After Effects 2024\Support Files\AfterFX.exe" -r G:\App\ae-wheel\test\selftest.jsx
// For each action: assert it changed something, run Edit > Undo once (command 16), assert the state is back.
// That proves "one Ctrl+Z per action". Checks only read values, so they add no undo steps of their own.
// Results go to test\selftest.log next to this file.
(function () {
  var here = File($.fileName).parent, log = [], failed = 0, passed = 0;
  function out(s) { log.push(s); }
  function ok(cond, msg) { if (cond) passed++; else { failed++; out("FAIL " + msg); } }
  function near(a, b, eps) { return Math.abs(a - b) < (eps || 0.01); }
  function nearV(a, b, eps) { return near(a[0], b[0], eps) && near(a[1], b[1], eps); }
  function finish() {
    out("\n" + passed + " passed, " + failed + " failed");
    var f = new File(here.fsName + "/selftest.log");
    f.encoding = "UTF-8";
    if (f.open("w")) { f.write(log.join("\n")); f.close(); }
    alert("AE Wheel self-test: " + passed + " passed, " + failed + " failed\n" + f.fsName);
  }

  if (app.project.file !== null) {
    alert("Run the AE Wheel self-test in a new, unsaved project (it adds test comps).");
    return;
  }
  $.global.AEWHEEL_TEST = true;
  $.evalFile(File(here.parent.fsName + "/wheel.jsx"));

  var C = app.project.items.addComp("AE Wheel test", 1920, 1080, 1, 10, 30);
  C.openInViewer();
  C.time = 3;

  function lay(name) { return C.layer(name); }
  function all(name) {
    var r = [];
    for (var i = 1; i <= C.numLayers; i++) if (C.layer(i).name === name) r.push(C.layer(i));
    return r;
  }
  function header() {
    for (var i = 1; i <= C.numLayers; i++) if (C.layer(i).comment.indexOf("AEWheel:group") === 0) return C.layer(i);
    return null;
  }
  function solid(comp, name, inP, outP) {
    var L = comp.layers.addSolid([1, 0, 0], name, 400, 200, 1, 10);
    L.inPoint = inP; L.outPoint = outP;
    return L;
  }
  function sel(names) {
    var s = C.selectedLayers;
    for (var i = 0; i < s.length; i++) s[i].selected = false;
    for (i = 0; i < names.length; i++) lay(names[i]).selected = true;
  }
  // 2D layer-space point -> comp space, following parents (pure math: no undo entries).
  function toComp(L, p) {
    var tr = L.transform, t = L.containingComp.time;
    var a = tr.anchorPoint.valueAtTime(t, false), s = tr.scale.valueAtTime(t, false);
    var pos = tr.position.dimensionsSeparated
      ? [tr.xPosition.valueAtTime(t, false), tr.yPosition.valueAtTime(t, false)]
      : tr.position.valueAtTime(t, false);
    var r = tr.rotation.valueAtTime(t, false) * Math.PI / 180;
    var x = (p[0] - a[0]) * s[0] / 100, y = (p[1] - a[1]) * s[1] / 100;
    var q = [pos[0] + x * Math.cos(r) - y * Math.sin(r), pos[1] + x * Math.sin(r) + y * Math.cos(r)];
    return L.parent ? toComp(L.parent, q) : q;
  }
  var LABEL_KEYS = { solid: "Solid Label Index 2", adjust: "Adjustment Label Index 2", "null": "Null Label Index",
                     camera: "Camera Label Index 2" };
  function prefLabel(kind) {
    try { return parseInt(app.preferences.getPrefAsString("Label Preference Indices Section 5", LABEL_KEYS[kind],
                                                          PREFType.PREF_Type_MACHINE_INDEPENDENT), 10); }
    catch (e) { return -1; }
  }
  function folderNamed(name) {
    for (var i = 1; i <= app.project.numItems; i++) {
      if (app.project.item(i) instanceof FolderItem && app.project.item(i).name === name) return app.project.item(i);
    }
    return null;
  }
  function fmt(v) { return v && v.join ? v.join(",") : String(v); }
  function val(p) { return p ? p.value : ""; }  // cameras have no anchor point or scale
  // Snapshot of everything an action might touch, to compare after undo.
  function state() {
    var s = [app.project.numItems, C.numLayers, C.hideShyLayers];
    for (var j = 1; j <= app.project.numItems; j++) s.push(app.project.item(j).name + "@" + app.project.item(j).parentFolder.name);
    for (var i = 1; i <= C.numLayers; i++) {
      var L = C.layer(i), t = L.transform, fx = L.property("ADBE Effect Parade");
      s.push([L.name, L.inPoint, L.outPoint, L.startTime, L.shy, L.comment, L.enabled, L.label,
              val(t.anchorPoint), val(t.position), val(t.scale), fx ? fx.numProperties : "",
              L.timeRemapEnabled === true, L.parent ? L.parent.name : ""].join("/"));
    }
    return s.join("|");
  }
  function step(id, check, arg) {
    var before = state();
    try { AEWheel.run(id, arg); } catch (e) { ok(false, id + " threw: " + e.toString() + " at " + File(e.fileName).name + ":" + e.line); return; }
    ok(state() !== before, id + " changed nothing");
    try { if (check) check(); } catch (e2) { ok(false, id + " check threw: " + e2.toString() + " line " + e2.line); }
    app.executeCommand(16);  // Edit > Undo, once
    ok(state() === before, id + " not fully reverted by ONE undo");
    out("ran " + id);
  }

  try {
    solid(C, "A", 2, 5);
    solid(C, "B", 1, 8);  // B index 1, A index 2

    // create: span of the selection, stacked above the topmost selected layer
    var kinds = ["null", "solid", "adjust", "camera"];
    out("label prefs: solid " + prefLabel("solid") + ", adjust " + prefLabel("adjust") + ", null " + prefLabel("null") +
        ", camera " + prefLabel("camera"));
    for (var k = 0; k < kinds.length; k++) {
      sel(["A"]);
      step(kinds[k], function () {
        var L = C.selectedLayers[0];
        ok(L && near(L.inPoint, 2) && near(L.outPoint, 5), kinds[k] + " span = selection");
        ok(L && L.index === lay("A").index - 1, kinds[k] + " placed above selection");
        if (kinds[k] === "adjust") ok(L.adjustmentLayer, "adjust is an adjustment layer");
        var want = prefLabel(kinds[k]);
        ok(want >= 0 && L.label === want, kinds[k] + " label " + L.label + " = AE label default " + want);
        if (kinds[k] === "solid") ok(L.property("ADBE Effect Parade").property("ADBE Fill") !== null, "solid comes with Fill");
      });
    }
    sel([]);
    step("null", function () { var L = C.layer(1); ok(near(L.inPoint, 0) && near(L.outPoint, 10), "null without selection = comp length"); });

    // several selected layers: one new layer per layer, directly above it with its own timing
    sel(["A", "B"]);
    step("adjust", function () {
      var a = lay("A"), b = lay("B"), overA = C.layer(a.index - 1), overB = C.layer(b.index - 1);
      ok(C.selectedLayers.length === 2, "adjust on 2 layers makes 2 layers");
      ok(overA.adjustmentLayer && near(overA.inPoint, 2) && near(overA.outPoint, 5), "adjust sits on A with A's timing");
      ok(overB.adjustmentLayer && near(overB.inPoint, 1) && near(overB.outPoint, 8), "adjust sits on B with B's timing");
    });
    sel(["A", "B"]);
    step("camera", function () {
      var L = C.selectedLayers[0];
      ok(C.selectedLayers.length === 1 && near(L.inPoint, 1) && near(L.outPoint, 8), "one camera spanning the selection");
    });
    sel(["A", "B"]);
    step("anchor_tl", function () {
      ok(nearV(lay("A").transform.anchorPoint.value, [0, 0]) && nearV(lay("B").transform.anchorPoint.value, [0, 0]),
         "anchor moves on every selected layer");
    });

    // tools
    sel(["A"]);
    step("adj1", function () {
      var L = C.selectedLayers[0];
      ok(L && L.adjustmentLayer && near(L.inPoint, 3) && near(L.outPoint, 3 + C.frameDuration) && L.index === lay("A").index - 1,
         "one-frame adjustment at the time indicator, above the selection");
      ok(L && L.label === prefLabel("adjust"), "1F adjust uses the adjustment label");
    });
    sel(["A", "B"]);
    step("stackv", function () {
      ok(nearV(lay("B").transform.position.value, [960, 540]) && nearV(lay("A").transform.position.value, [960, 750]),
         "stack vertical with a 10 px gap: A at " + fmt(lay("A").transform.position.value));
    }, 10);
    sel(["A", "B"]);
    step("stackh", function () {
      ok(nearV(lay("A").transform.position.value, [1370, 540]), "stack horizontal with a 10 px gap: A at " + fmt(lay("A").transform.position.value));
    }, 10);
    sel(["A"]);
    step("isoadj", function () {
      var L = C.selectedLayers[0], a = lay("A");
      ok(L && L.adjustmentLayer && L.index === a.index - 1, "iso adjust sits on A");
      ok(L && L.trackMatteLayer && L.trackMatteLayer.id === a.id && L.trackMatteType === TrackMatteType.ALPHA, "iso adjust is matted to A");
      ok(a.enabled, "A stays visible");
    });

    // sequence, bottom to top: A (bottom, 2-5) stays; B (top, 1-8) starts where A ends
    sel(["A", "B"]);
    step("sequence", function () {
      ok(near(lay("A").inPoint, 2) && near(lay("B").inPoint, 5) && near(lay("B").outPoint, 12), "sequence runs bottom to top");
    });
    sel(["A", "B"]);
    step("frameseq", function () {
      ok(near(lay("A").inPoint, 2) && near(lay("B").inPoint, 2 + 3 * C.frameDuration), "frame sequence staggers by 3 frames");
    }, 3);

    // anchor + transform: the layer must not move on screen
    var A = lay("A");
    A.transform.scale.setValue([150, 80]);
    A.transform.rotation.setValue(30);
    A.transform.position.setValue([700, 400]);
    var corner = toComp(A, [0, 0]);
    sel(["A"]);
    step("anchor_br", function () {
      ok(nearV(lay("A").transform.anchorPoint.value, [400, 200]), "anchor at bottom-right");
      ok(nearV(toComp(lay("A"), [0, 0]), corner, 0.05), "anchor move keeps layer in place");
    });
    sel(["A"]);
    step("center", function () { ok(nearV(toComp(lay("A"), [200, 100]), [960, 540], 0.05), "content centred in comp"); });
    sel(["A"]);
    step("fitw", function () { ok(near(Math.abs(lay("A").transform.scale.value[0]), 1920 / 400 * 100), "fit width scale"); });
    sel(["A"]);
    step("mirrorh", function () { ok(near(lay("A").transform.scale.value[0], -150), "mirror H negates x scale"); });

    // effects: on the selection, or on a new adjustment layer when nothing is selected
    var fxIds = ["gaussian", "lensblur", "boxblur", "dirblur", "glow", "shadow", "fill", "tint"];
    for (var f = 0; f < fxIds.length; f++) {
      sel(["A"]);
      step(fxIds[f], function () { ok(lay("A").property("ADBE Effect Parade").numProperties === 1, fxIds[f] + " added"); });
    }
    sel([]);
    step("tint", function () {
      ok(C.layer(1).adjustmentLayer && C.layer(1).property("ADBE Effect Parade").numProperties === 1, "tint on new adjustment layer");
    });

    // precomp
    sel(["A", "B"]);
    step("precomp", function () { ok(C.numLayers === 1 && C.layer(1).source instanceof CompItem, "precomposed into one layer"); });

    // unprecomp a moved + scaled precomp layer: inner layers must stay where they were on screen
    sel(["A", "B"]);
    AEWheel.run("precomp");
    var PL = C.layer(1);
    PL.name = "PC";
    PL.transform.position.setValue([800, 500]);
    PL.transform.scale.setValue([50, 50]);
    var innerA = PL.source.layer("A");
    var expected = toComp(PL, toComp(innerA, [0, 0]));
    sel(["PC"]);
    step("unprecomp", function () {
      ok(lay("A") && lay("B") && !lay("PC"), "inner layers moved out, precomp layer removed");
      var a = lay("A"), got = a ? toComp(a, [0, 0]) : null, p = a && a.parent;
      var msg = "unprecomp keeps layers in place: expected " + fmt(expected) + " got " + fmt(got);
      if (a) msg += " | A pos " + fmt(a.transform.position.value) + " anchor " + fmt(a.transform.anchorPoint.value) + " scale " + fmt(a.transform.scale.value);
      if (p) msg += " | parent " + p.name + " pos " + fmt(p.transform.position.value) + " anchor " + fmt(p.transform.anchorPoint.value) + " scale " + fmt(p.transform.scale.value);
      ok(a && nearV(got, expected, 0.05), msg);
      ok(lay("A") && near(lay("A").inPoint, 2) && near(lay("A").outPoint, 5), "unprecomp keeps timing");
    });

    // true dupe: deep and independent
    var N2 = app.project.items.addComp("N2", 500, 500, 1, 10, 30);
    solid(N2, "g", 0, 10);
    var N1 = app.project.items.addComp("N1", 500, 500, 1, 10, 30);
    N1.layers.add(N2);
    C.layers.add(N1);
    sel(["N1"]);
    step("truedupe", function () {
      var d = C.selectedLayers[0];
      ok(d && d.source.id !== N1.id && d.source instanceof CompItem, "new top-level comp");
      ok(d && d.source.layer(1).source.id !== N2.id, "nested comp duplicated too");
      ok(N1.layer(1).source.id === N2.id, "original untouched");
    });

    // groups
    solid(C, "G1", 0, 10);
    solid(C, "G2", 0, 10);  // G2 above G1
    sel(["G1", "G2"]);
    step("group", function () {
      var H = header();
      ok(H !== null, "header created");
      ok(H && C.layer(H.index + 1).name === "G2" && C.layer(H.index + 2).name === "G1", "members directly below header");
      ok(H && lay("G1").parent && lay("G1").parent.id === H.id && lay("G2").parent.id === H.id, "members are parented to the header");
      ok(H && nearV(H.transform.position.value, [960, 540]), "header sits at the group's centre");
      ok(H && H.label === prefLabel("null"), "header uses the null label");
    });
    sel(["G1", "G2"]);
    AEWheel.run("group");
    header().transform.position.setValue([1060, 540]);
    ok(nearV(toComp(lay("G1"), [200, 100]), [1060, 540], 0.05), "moving the header moves the group");
    sel([header().name]);
    step("fold", function () {
      ok(lay("G1").shy && lay("G2").shy && C.hideShyLayers && header().name.indexOf("\u25B8") === 0, "fold hides members");
    });
    lay("G1").shy = true;  // a member that was already shy must stay shy after fold + unfold
    sel([header().name]);
    AEWheel.run("fold");
    sel([header().name]);
    AEWheel.run("fold");
    ok(lay("G1").shy && !lay("G2").shy, "unfold restores each member's own shy flag");
    sel([header().name]);
    AEWheel.run("select");  // selection isn't an undo step, so no undo check here
    ok(header().selected && lay("G1").selected && lay("G2").selected, "select picks the header and its layers");
    sel([header().name]);
    step("ungroup", function () {
      ok(header() === null, "header removed");
      ok(!lay("G1").parent && nearV(toComp(lay("G1"), [200, 100]), [1060, 540], 0.05), "ungroup releases layers in place");
    });

    // shape and text layers (ExtendScript's instanceof doesn't count them as AVLayer)
    function rectShape(name) {
      var L = C.layers.addShape(), grp = L.property("ADBE Root Vectors Group").addProperty("ADBE Vector Group");
      grp.property("ADBE Vectors Group").addProperty("ADBE Vector Shape - Rect");
      grp.property("ADBE Vectors Group").addProperty("ADBE Vector Graphic - Fill");
      L.name = name;
      return L;
    }
    rectShape("S1");
    rectShape("S2");
    C.layers.addText("Hello").name = "T1";
    sel(["S1", "S2", "T1"]);
    step("anchor_tl", function () {
      var names = ["S1", "S2", "T1"];
      for (var i = 0; i < names.length; i++) {
        var L = lay(names[i]), r = L.sourceRectAtTime(C.time, false);
        ok(nearV(L.transform.anchorPoint.value, [r.left, r.top]), "anchor top-left on " + names[i]);
      }
    });
    sel(["S1", "S2"]);
    step("mirrorh", function () { ok(lay("S1").transform.scale.value[0] < 0 && lay("S2").transform.scale.value[0] < 0, "mirror on shapes"); });
    lay("S1").transform.position.setValue([300, 200]);  // a new shape already sits at the comp centre
    sel(["S1"]);
    step("center", function () { ok(nearV(toComp(lay("S1"), [0, 0]), [960, 540], 0.05), "center on a shape"); });

    // organize (Tidy-style)
    var mine = app.project.items.addFolder("My Stuff"), kept = app.project.items.addComp("Kept", 100, 100, 1, 1, 30);
    kept.parentFolder = mine;
    var keep = app.project.items.addFolder("_keep"), safe = app.project.items.addComp("Safe", 100, 100, 1, 1, 30);
    safe.parentFolder = keep;
    app.project.items.addFolder("Empty");
    var png = File(here.fsName + "/frame_test.png"), img = png.exists ? app.project.importFile(new ImportOptions(png)) : null;
    step("organize", function () {
      if (img) ok(img.parentFolder.name === "Images" && img.parentFolder.parentFolder.name === "Footage", "image sorted into Footage/Images");
      ok(C.parentFolder.name === "Comps", "unused comp sorted into Comps (" + C.parentFolder.name + ")");
      ok(N2.parentFolder.name === "Precomps", "used comp sorted into Precomps");
      ok(kept.parentFolder.name === "My Stuff", "own folders left alone");
      ok(safe.parentFolder.name === "_keep", "_keep folder protected");
      ok(!folderNamed("Empty"), "empty folder removed");
    });
  } catch (e) {
    ok(false, "test aborted: " + e.toString() + " at " + File(e.fileName).name + ":" + e.line);
  }
  $.global.AEWHEEL_TEST = false;
  finish();
})();
