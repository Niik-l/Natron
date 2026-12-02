# ReadGeo USD smoke test (Phase 1, static import).
#
# Run inside Natron's headless interpreter (from the workspace root or any
# directory; the script locates itself):
#   Natron-install\Renderer\NatronRenderer.exe Natron\tools\usd-samples\usd_read_test.py
#
# The .usd/.usda/.usdc/.usdz assets are local-only and gitignored.  Generate
# them first with:
#   blender -b --factory-startup --python Natron\tools\usd-samples\make_usd_samples.py
#
# Prints "USD PASS/FAIL <asset>" lines and "USD RESULT DONE_OK" on success.

import json
import os
import re
import sys
import tempfile
import time


def find_script_dir():
    # Natron executes the script with `__file__` undefined, so locate this
    # folder from argv or by walking up from cwd.
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_read_test.py":
            cands.append(os.path.dirname(os.path.abspath(str(a))))
    probe = os.path.abspath(os.getcwd())
    while True:
        for sub in ("tools/usd-samples", "Natron/tools/usd-samples"):
            p = os.path.join(probe, *sub.split("/"))
            if os.path.isdir(p):
                cands.append(p)
        parent = os.path.dirname(probe)
        if parent == probe:
            break
        probe = parent
    for c in cands:
        if c and os.path.isdir(c):
            return os.path.abspath(c)
    return os.getcwd()


HERE = find_script_dir()
ASSETS = os.environ.get(
    "NATRON_USD_ASSETS",
    os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets")),
)
MANIFEST = os.path.join(ASSETS, "usd_manifest.json")

FAILS = []


def emit(msg):
    sys.stderr.write("USD %s\n" % msg)
    sys.stderr.flush()


def default_cases():
    return [
        {"file": "usd_cube.usda", "parts": 1, "verts": 8, "faces": 6},
        {"file": "usd_cube.usd", "parts": 1, "verts": 8, "faces": 6},
        {"file": "usd_cube.usdc", "parts": 1, "verts": 8, "faces": 6},
        {"file": "usd_cube.usdz", "parts": 1, "verts": 8, "faces": 6},
        {"file": "usd_zup_cube.usda", "parts": 1, "verts": 8, "faces": 6},
        {"file": "usd_nested.usda", "parts": 2, "verts": 16, "faces": 12},
        {"file": "usd_nomat.usda", "parts": 1, "verts": 8, "faces": 6},
        {"file": "usd_anim_cube.usda", "parts": 1, "verts": 8, "faces": 6, "anim": True},
        {"file": "usd_camera_lights.usda", "parts": 1, "verts": 8, "faces": 6},
    ]


def load_cases():
    if os.path.isfile(MANIFEST):
        try:
            with open(MANIFEST, "r", encoding="utf-8") as f:
                return json.load(f).get("assets", default_cases())
        except Exception as exc:
            emit("manifest parse failed (%s), using defaults" % exc)
    return default_cases()


def info_for(path, single, tag):
    geo = app.createNode("fr.inria.built-in.ReadGeo")
    geo.setScriptName("usd_" + tag)
    geo.getParam("outputSingleMesh").setValue(1 if single else 0)
    geo.getParam("filename").setValue(path)
    time.sleep(2.5)
    try:
        geo.getParam("reload").trigger()
    except Exception as exc:
        emit("reload failed for %s: %s" % (tag, exc))
    time.sleep(1.5)
    return str(geo.getParam("info").get())


def check(case, single):
    path = os.path.join(ASSETS, case["file"])
    tag = os.path.basename(case["file"]) + ("_single" if single else "_multi")
    if not os.path.isfile(path):
        emit("SKIP %s (asset not generated)" % case["file"])
        return
    info = info_for(path, single, tag)
    problems = []
    if "| USD" not in info:
        problems.append("missing '| USD' tag")
    if single:
        if ("%d parts" % case["parts"]) not in info:
            problems.append("expected %d parts" % case["parts"])
        if ("%d verts" % case["verts"]) not in info:
            problems.append("expected %d verts" % case["verts"])
        if ("%d faces" % case["faces"]) not in info:
            problems.append("expected %d faces" % case["faces"])
        if "UVs" not in info:
            problems.append("UVs missing")
        if "nomat" in case["file"]:
            if "no material" not in info:
                problems.append("expected no material")
        elif "no material" in info:
            problems.append("material not applied")
        if case.get("anim"):
            if "| anim" not in info:
                problems.append("expected '| anim' (time-sampled data not detected)")
        elif "| anim" in info:
            problems.append("unexpected '| anim' on a static asset")
    else:
        if "entries" not in info:
            problems.append("missing hierarchy entries")
        m = re.search(r"(\d+) mesh", info)
        if not m or int(m.group(1)) != case["parts"]:
            problems.append("expected %d mesh entries" % case["parts"])
    if problems:
        FAILS.append(tag)
        emit("FAIL %s | %s | info=%r" % (tag, "; ".join(problems), info))
    else:
        emit("PASS %s | info=%r" % (tag, info))


def main():
    emit("RESULT_BEGIN")
    cases = load_cases()
    for case in cases:
        try:
            check(case, True)
            check(case, False)
        except Exception as exc:
            FAILS.append(case.get("file", "?"))
            emit("FAIL %s | exception: %s" % (case.get("file", "?"), exc))

    # A writer keeps headless Natron from complaining about an unrenderable
    # project on shutdown; failures here are irrelevant to the test.
    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(tempfile.gettempdir(), "_usd_test_dummy.png"))
        w.connectInput(0, c)
    except Exception:
        pass

    emit("RESULT_END")
    if FAILS:
        emit("RESULT FAIL %d" % len(FAILS))
        try:
            sys.exit(1)
        except SystemExit:
            pass
    else:
        emit("RESULT DONE_OK")
        try:
            sys.exit(0)
        except SystemExit:
            pass


if __name__ == "__main__":
    main()
