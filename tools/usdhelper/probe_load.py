"""Headless probe: load one USD via ReadGeo and print its info/counts.

Run with NatronRenderer (helper enabled via NATRON_USD_OPENUSD=1):
  $env:NATRON_USD_PROBE='.../city.usd'
  Natron-install\\Renderer\\NatronRenderer.exe Natron\\tools\\usdhelper\\probe_load.py
"""
import os
import sys
import time

path = os.environ.get("NATRON_USD_PROBE")
single = os.environ.get("NATRON_USD_PROBE_SINGLE", "0") == "1"
if not path:
    sys.stderr.write("PROBE no NATRON_USD_PROBE set\n")
    sys.exit(2)


def emit(m):
    sys.stderr.write("PROBE %s\n" % m)
    sys.stderr.flush()


geo = app.createNode("fr.inria.built-in.ReadGeo")
geo.setScriptName("usd_probe")
geo.getParam("outputSingleMesh").setValue(1 if single else 0)
geo.getParam("filename").setValue(path)

info = ""
deadline = time.time() + 180
while time.time() < deadline:
    time.sleep(2)
    try:
        info = str(geo.getParam("info").get())
    except Exception:
        info = ""
    if "USD" in info:
        break

try:
    geo.getParam("reload").trigger()
except Exception:
    pass
time.sleep(2)
try:
    info2 = str(geo.getParam("info").get())
    if "USD" in info2:
        info = info2
except Exception:
    pass

nodes = "?"
try:
    nodes = geo.getSceneNodeCount()
except Exception as exc:
    nodes = "n/a (%s)" % exc

emit("path=%s single=%s" % (path, single))
emit("info=%r" % info)
emit("nodes=%s" % (nodes,))

# Keep headless Natron happy on shutdown.
try:
    c = app.createNode("fr.inria.built-in.Constant")
    w = app.createWriter(os.path.join(os.environ.get("TEMP", "."), "_usd_probe_dummy.png"))
    w.connectInput(0, c)
except Exception:
    pass
emit("DONE")
