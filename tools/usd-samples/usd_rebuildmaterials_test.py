# Re-build Materials (shared-parse) smoke test for ReadGeo USD.
#
#   NatronRenderer.exe Natron\tools\usd-samples\usd_rebuild_test.py
#
# Loads a 2-part USD in object-hierarchy mode, triggers "Re-build Materials",
# and checks the per-part ReadGeo copies were created, carry the right part's
# geometry (1 part / 8 verts / 6 faces each) and have Bake Transforms forced on.
# These copies are seeded from the parent's SINGLE parse (adoptSharedArchivePart)
# instead of re-reading the file per part — the Classroom OOM/freeze fix.

import os
import sys
import time
import traceback


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_rebuildmaterials_test.py":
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
FIXTURE = os.path.join(ASSETS, "usd_nested.usda")

FAILS = []


def emit(msg):
    sys.stderr.write("USD REBUILD %s\n" % msg)
    sys.stderr.flush()


def all_nodes():
    for name in ("getChildren", "getNodes"):
        fn = getattr(app, name, None)
        if fn:
            got = fn()
            if got is not None:
                return list(got)
    return []


def main():
    emit("RESULT_BEGIN")
    if not os.path.isfile(FIXTURE):
        emit("SKIP fixture missing: %s" % FIXTURE)
        emit("RESULT DONE_OK")
        return

    try:
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("probeRB")
        geo.getParam("outputSingleMesh").setValue(0)  # object-hierarchy mode
        geo.getParam("filename").setValue(FIXTURE)
        time.sleep(2.5)
        try:
            geo.getParam("reload").trigger()
        except Exception:
            pass
        time.sleep(1.0)
        info0 = str(geo.getParam("info").get())
        emit("multi info=%r" % info0)

        t0 = time.time()
        geo.getParam("rebuildMaterials").trigger()
        elapsed = time.time() - t0
        time.sleep(1.5)
        emit("rebuild elapsed=%.2fs" % elapsed)

        # Collect the per-part ReadGeo copies (label = part path).
        parts = []
        for n in all_nodes():
            try:
                if (n.getPluginID() == "fr.inria.built-in.ReadGeo"
                        and n.getScriptName() != "probeRB"):
                    parts.append(n)
            except Exception:
                pass

        if len(parts) != 2:
            FAILS.append("part_count")
            emit("FAIL part_count | got %d, expected 2" % len(parts))
        else:
            emit("PASS part_count | 2 ReadGeo copies")

        for n in parts:
            tag = None
            try:
                tag = str(n.getLabel())
            except Exception:
                tag = "?"
            try:
                inf = str(n.getParam("info").get())
            except Exception as exc:
                FAILS.append("info")
                emit("FAIL info | %s read error %s" % (tag, exc))
                continue
            ok = ("1 parts" in inf and "8 verts" in inf and
                  "6 faces" in inf and "| USD" in inf)
            if ok:
                emit("PASS part_info | %s -> %r" % (tag, inf))
            else:
                FAILS.append("part_info")
                emit("FAIL part_info | %s -> %r" % (tag, inf))
            try:
                bake = int(n.getParam("bakeTransforms").get())
            except Exception:
                bake = -1
            if bake != 1:
                FAILS.append("bake")
                emit("FAIL bake | %s bakeTransforms=%d" % (tag, bake))
            else:
                emit("PASS bake | %s" % tag)

        # A root group must have been created.
        grp = None
        for n in all_nodes():
            try:
                if str(n.getLabel()).startswith("Group3d_RebuiltMaterials"):
                    grp = n
                    break
            except Exception:
                pass
        if grp is None:
            FAILS.append("group")
            emit("FAIL group | no Group3d_RebuiltMaterials_* node")
        else:
            emit("PASS group | %r" % grp.getLabel())

    except Exception:
        FAILS.append("exception")
        emit("FAIL exception | %s" % traceback.format_exc().replace("\n", " "))
    finally:
        try:
            c = app.createNode("fr.inria.built-in.Constant")
            w = app.createWriter(os.path.join(os.environ.get("TEMP", "."), "_usd_rebuild_dummy.png"))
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
