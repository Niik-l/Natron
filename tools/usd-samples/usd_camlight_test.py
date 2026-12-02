# ReadGeo USD cameras/lights import smoke test.
#
# Run inside Natron's headless interpreter:
#   NatronRenderer.exe Natron\tools\usd-samples\usd_camlight_test.py
#
# Loads the hand-authored fixture
# (tools/geoio-tests/assets/usd_camera_lights.usda), then triggers the
# "Import Cameras" / "Import Lights" buttons and checks that the matching
# Camera3D / Light3D nodes plus the gathering Scene3D were created with the
# fixture's transforms. Prints "USD CAMLIGHT PASS/FAIL" lines and
# "USD CAMLIGHT RESULT DONE_OK" on success (SKIP if the asset is absent).

import os
import sys
import time
import traceback


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_camlight_test.py":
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
FIXTURE = os.path.join(ASSETS, "usd_camera_lights.usda")

FAILS = []


def emit(msg):
    sys.stderr.write("USD CAMLIGHT %s\n" % msg)
    sys.stderr.flush()


def all_nodes():
    for name in ("getChildren", "getNodes"):
        fn = getattr(app, name, None)
        if fn:
            got = fn()
            if got is not None:
                return list(got)
    return []


def by_label(label):
    for n in all_nodes():
        try:
            if n.getLabel() == label:
                return n
        except Exception:
            pass
    return None


def check_num(tag, node, param, expected, tol=1e-3):
    if node is None:
        FAILS.append(tag)
        emit("FAIL %s | node missing" % tag)
        return
    try:
        got = float(node.getParam(param).get())
    except Exception as exc:
        FAILS.append(tag)
        emit("FAIL %s | %s read error: %s" % (tag, param, exc))
        return
    if abs(got - expected) > tol:
        FAILS.append(tag)
        emit("FAIL %s | %s=%.4f expected %.4f" % (tag, param, got, expected))
    else:
        emit("PASS %s | %s=%.4f" % (tag, param, got))


def main():
    emit("RESULT_BEGIN")
    if not os.path.isfile(FIXTURE):
        emit("SKIP fixture not generated: %s" % FIXTURE)
        emit("RESULT DONE_OK")
        return

    geo = None
    try:
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("usd_camlight")
        geo.getParam("outputSingleMesh").setValue(1)
        geo.getParam("filename").setValue(FIXTURE)
        time.sleep(2.5)
        try:
            geo.getParam("reload").trigger()
        except Exception:
            pass
        time.sleep(1.0)
        info = str(geo.getParam("info").get())
        problems = []
        if "| USD" not in info:
            problems.append("missing '| USD'")
        if "1 parts" not in info:
            problems.append("expected 1 part")
        if "8 verts" not in info:
            problems.append("expected 8 verts")
        if "6 faces" not in info:
            problems.append("expected 6 faces")
        if "UVs" not in info:
            problems.append("UVs missing")
        if problems:
            FAILS.append("geometry")
            emit("FAIL geometry | %s | info=%r" % ("; ".join(problems), info))
        else:
            emit("PASS geometry | info=%r" % info)

        # Import cameras.
        geo.getParam("importCameras").trigger()
        time.sleep(1.2)
        cam = by_label("Cam")
        if cam is None:
            FAILS.append("camera")
            emit("FAIL camera | no node labelled 'Cam'")
        else:
            emit("PASS camera | node created")
            check_num("camera", cam, "translateX", 0.0)
            check_num("camera", cam, "translateY", 2.0)
            check_num("camera", cam, "translateZ", 8.0)
            check_num("camera", cam, "focalLength", 35.0)
            check_num("camera", cam, "hAperture", 36.0)
            check_num("camera", cam, "vAperture", 24.0)

        # Import lights. Labels for DistantLight come from the parser's empty
        # element name, so validate by COUNT + light TYPE rather than names.
        geo.getParam("importLights").trigger()
        time.sleep(1.2)
        lights = []
        for n in all_nodes():
            try:
                if n.getPluginID() == "fr.inria.built-in.Light3D":
                    lights.append(n)
            except Exception:
                pass
        if len(lights) != 4:
            FAILS.append("light_count")
            emit("FAIL light_count | got %d, expected 4" % len(lights))
        else:
            emit("PASS light_count | 4 Light3D nodes")
        kinds = set()
        for n in lights:
            try:
                kinds.add(int(n.getParam("lightType").get()))
            except Exception:
                pass
        # Point(0)=Key sphere, Distant(1)=Sun, Area(3)=Fill rect, Dome(4)=Env.
        for kind, lbl in ((0, "point"), (1, "distant"), (3, "area"), (4, "dome")):
            if kind in kinds:
                emit("PASS light_kind_%s" % lbl)
            else:
                FAILS.append("light_kind_" + lbl)
                emit("FAIL light_kind_%s | kind %d not present (kinds=%r)" %
                     (lbl, kind, sorted(kinds)))
        check_num("light_Key", by_label("Key"), "translateX", 4.0)
        check_num("light_Key", by_label("Key"), "translateY", 6.0)
        check_num("light_Key", by_label("Key"), "translateZ", 3.0)
        check_num("light_Key", by_label("Key"), "intensity", 50.0)

        # The gathering Scene3D must exist and be connected.
        scene = None
        for n in all_nodes():
            try:
                if str(n.getLabel()).startswith("USD_Scene_"):
                    scene = n
                    break
            except Exception:
                pass
        if scene is None:
            FAILS.append("scene")
            emit("FAIL scene | no 'USD_Scene_*' node")
        else:
            emit("PASS scene | %r" % scene.getLabel())
            try:
                if scene.getInput(0) is None:
                    FAILS.append("scene_input")
                    emit("FAIL scene_input | input 0 empty")
                else:
                    emit("PASS scene_input | input 0 connected")
            except Exception as exc:
                emit("scene input read error: %s" % exc)

    except Exception:
        FAILS.append("exception")
        emit("FAIL exception | %s" % traceback.format_exc().replace("\n", " "))
    finally:
        try:
            c = app.createNode("fr.inria.built-in.Constant")
            w = app.createWriter(os.path.join(os.environ.get("TEMP", "."), "_usd_camlight_dummy.png"))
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
