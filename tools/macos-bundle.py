#!/usr/bin/env python3
"""Assemble a self-contained Natron.app for macOS.

    python3 tools/macos-bundle.py --build build-mac --out dist

Copies the app, resources, PyPlugs and the OFX bundles into the bundle, then
collects every non-system dylib into Contents/Frameworks, points the Mach-O
images at @rpath, and ad-hoc signs the result. No environment variables are
needed to run it (Global/MacBundlePaths.h derives them from the bundle).
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys

SYSTEM_PREFIXES = ("/usr/lib/", "/System/", "/Library/Apple/")

OTOOL_LINE = re.compile(r"^\s+(\S+) \(compatibility version")


def run(cmd, check=True):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if check and r.returncode != 0:
        raise RuntimeError("%s failed: %s%s" % (" ".join(cmd), r.stdout, r.stderr))
    return r


def deps(path):
    out = run(["otool", "-L", path]).stdout
    res = []
    for line in out.splitlines()[1:]:
        m = OTOOL_LINE.match(line)
        if m:
            res.append(m.group(1))
    return res


def is_macho(path):
    try:
        with open(path, "rb") as f:
            magic = f.read(4)
    except OSError:
        return False
    return magic in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xbf\xba\xfe\xca")


def copy_tree(src, dst):
    if not os.path.isdir(src):
        return
    for root, dirs, files in os.walk(src):
        for d in dirs:
            rel = os.path.relpath(os.path.join(root, d), src)
            os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for f in files:
            s = os.path.join(root, f)
            rel = os.path.relpath(s, src)
            t = os.path.join(dst, rel)
            os.makedirs(os.path.dirname(t), exist_ok=True)
            if os.path.islink(s):
                link = os.readlink(s)
                if not os.path.isabs(link):
                    if os.path.lexists(t):
                        os.remove(t)
                    os.symlink(link, t)
                    continue
                # absolute symlink (fonts, etc.): copy the target's content
                if os.path.exists(s):
                    shutil.copy2(os.path.realpath(s), t)
                continue
            shutil.copy2(s, t)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build-mac")
    ap.add_argument("--out", default="dist")
    ap.add_argument("--env", default=os.path.expanduser("~/miniforge3/envs/natron"))
    ap.add_argument("--full-ocio", action="store_true",
                    help="ship every OCIO config (aces_1.0.1 alone is ~830 MB)")
    ap.add_argument("--ofx", action="append", metavar="DIR",
                    help="directory holding *.ofx.bundle (repeatable; default: "
                         "~/openfx-io/build/Plugins and ~/openfx-misc/build)")
    args = ap.parse_args()
    if not args.ofx:
        args.ofx = [os.path.expanduser("~/openfx-io/build/Plugins"),
                    os.path.expanduser("~/openfx-misc/build")]

    E = args.env
    root = os.path.dirname(os.path.abspath(args.build))
    app_src = os.path.join(args.build, "App", "Natron.app")
    app = os.path.join(args.out, "Natron.app")
    contents = os.path.join(app, "Contents")
    frameworks = os.path.join(contents, "Frameworks")

    if not os.path.isdir(app_src):
        sys.exit("no %s - build first" % app_src)

    if os.path.isdir(args.out):
        # Finder and Spotlight recreate .DS_Store inside the tree as fast as
        # rmtree deletes it, so its final rmdir dies with ENOTEMPTY ("Directory
        # not empty") before anything is bundled. Retry, clearing whatever came
        # back, and fail with a readable message instead of a traceback.
        for _ in range(3):
            shutil.rmtree(args.out, ignore_errors=True)
            if not os.path.isdir(args.out):
                break
            for name in os.listdir(args.out):
                try:
                    os.remove(os.path.join(args.out, name))
                except OSError:
                    pass
            try:
                os.rmdir(args.out)
            except OSError:
                pass
        if os.path.isdir(args.out):
            sys.exit("cannot clear %s - something keeps writing into it" % args.out)
    os.makedirs(args.out)
    copy_tree(app_src, app)
    # stale intermediate binary from older builds (the real one is Natron)
    stale = os.path.join(contents, "MacOS", "Natron-bin")
    if os.path.exists(stale) and os.path.exists(os.path.join(contents, "MacOS", "Natron")):
        os.remove(stale)

    # --- resources -------------------------------------------------------
    res = os.path.join(contents, "Resources")
    os.makedirs(res, exist_ok=True)
    copy_tree(os.path.join(root, "Resources"), res)
    ocio_src = os.path.join(args.build, "Resources", "OpenColorIO-Configs")
    ocio_dst = os.path.join(res, "OpenColorIO-Configs")
    if os.path.isdir(ocio_src):
        configs = sorted(os.listdir(ocio_src)) if args.full_ocio else ["natron"]
        for cfg in configs:
            copy_tree(os.path.join(ocio_src, cfg), os.path.join(ocio_dst, cfg))
    copy_tree(os.path.join(E, "etc", "fonts"), os.path.join(res, "etc", "fonts"))
    # CFBundleIconFile is Icon.icns; without the file Finder shows a generic icon
    icon = os.path.join(root, "Gui", "Resources", "Images", "natronIcon.icns")
    if os.path.exists(icon):
        shutil.copy2(icon, os.path.join(res, "Icon.icns"))
    # fontconfig still needs the env's font files on some setups
    fonts_conf = os.path.join(res, "etc", "fonts", "fonts.conf")
    if os.path.exists(fonts_conf):
        txt = open(fonts_conf).read().replace(E, ".")
        open(fonts_conf, "w").write(txt)

    # --- plugins ---------------------------------------------------------
    plugins = os.path.join(contents, "PlugIns")
    copy_tree(os.path.join(args.build, "Plugins", "PyPlugs"),
              os.path.join(plugins, "PyPlugs"))
    ofx = os.path.join(plugins, "OFX")
    os.makedirs(ofx, exist_ok=True)
    for src in args.ofx:
        if not os.path.isdir(src):
            continue
        for name in os.listdir(src):
            if name.endswith(".ofx.bundle"):
                copy_tree(os.path.join(src, name), os.path.join(ofx, name))

    # --- python ----------------------------------------------------------
    pyhome = os.path.join(frameworks, "python")
    # stdlib without site-packages (numpy/pip/setuptools/sqlalchemy are not used
    # by Natron itself and pull openblas/lapack, ~400 MB)
    libdst = os.path.join(pyhome, "lib", "python3.12")
    for entry in os.listdir(os.path.join(E, "lib", "python3.12")):
        if entry in ("site-packages", "test", "__pycache__"):
            continue
        src = os.path.join(E, "lib", "python3.12", entry)
        dst = os.path.join(libdst, entry)
        if os.path.isdir(src):
            copy_tree(src, dst)
        else:
            os.makedirs(libdst, exist_ok=True)
            shutil.copy2(src, dst) if not os.path.islink(src) else None
    # PySide6/shiboken6 ARE required at runtime: libshiboken imports
    # PySide6.QtCore to initialise the bindings even when no user script uses it.
    # qtpy is what Engine/AppManager.cpp imports on startup to reach the same
    # bindings from the Python side; without it every launch logs
    # "Failed to import qtpy.QtCore" and PyPlugs that use Qt cannot run.
    # packaging is qtpy's only dependency.
    sp = os.path.join(pyhome, "lib", "python3.12", "site-packages")
    for pkg in ("PySide6", "shiboken6", "qtpy", "packaging"):
        srcpkg = os.path.join(E, "lib", "python3.12", "site-packages", pkg)
        if not os.path.isdir(srcpkg):
            continue
        copy_tree(srcpkg, os.path.join(sp, pkg))

    # --- dylibs ----------------------------------------------------------
    os.makedirs(frameworks, exist_ok=True)
    search = [os.path.join(E, "lib"), os.path.join(E, "lib", "qt6", "lib"),
              os.path.join(os.path.expanduser("~"), "openpgl-install", "lib"),
              os.path.join(os.path.expanduser("~"), "wgpu", "lib"),
              os.path.join(args.build, "App", "Natron.app", "Contents", "MacOS"),
              os.path.join(args.build, "Renderer")]

    def find_lib(name):
        for d in search:
            p = os.path.join(d, name)
            if os.path.exists(p):
                return os.path.realpath(p)
        return None

    machos = []
    for base, dirs, files in os.walk(contents):
        for f in files:
            p = os.path.join(base, f)
            if os.path.isfile(p) and not os.path.islink(p) and is_macho(p):
                machos.append(p)

    copied = {}
    queue = list(machos)
    while queue:
        m = queue.pop()
        for dep in deps(m):
            if dep.startswith(SYSTEM_PREFIXES):
                continue
            name = os.path.basename(dep)
            if name == os.path.basename(m) or name.endswith(".ofx"):
                continue  # the image's own install name
            if name not in copied:
                src = find_lib(name)
                if src is None:
                    print("  !! missing dep %s (needed by %s)" % (name, os.path.basename(m)))
                    continue
                dst = os.path.join(frameworks, name)
                shutil.copy2(src, dst)
                copied[name] = dst
                queue.append(dst)
            dst = copied[name]
            if not dep.startswith("@rpath/"):
                run(["install_name_tool", "-change", dep, "@rpath/" + name, m], check=False)

    # every dylib: identity + rpath so the images find each other
    for name, path in copied.items():
        run(["install_name_tool", "-id", "@rpath/" + name, path], check=False)
        run(["install_name_tool", "-add_rpath", "@loader_path", path], check=False)

    # executables: the app and the CLI renderer
    exes = [os.path.join(contents, "MacOS", n)
            for n in os.listdir(os.path.join(contents, "MacOS"))
            if is_macho(os.path.join(contents, "MacOS", n))]
    renderer_src = os.path.join(args.build, "Renderer", "NatronRenderer")
    if os.path.exists(renderer_src):
        shutil.copy2(renderer_src, os.path.join(contents, "MacOS", "NatronRenderer"))
        exes.append(os.path.join(contents, "MacOS", "NatronRenderer"))
    for exe in exes:
        run(["install_name_tool", "-add_rpath", "@executable_path/../Frameworks", exe], check=False)

    # OFX bundles: their binaries live deeper, add the matching rpath
    for base, dirs, files in os.walk(ofx):
        if not base.endswith("MacOS"):
            continue
        for f in files:
            p = os.path.join(base, f)
            if is_macho(p):
                run(["install_name_tool", "-add_rpath",
                     "@loader_path/../../../../../Frameworks", p], check=False)

    # --- sign (ad hoc) ---------------------------------------------------
    for name, path in copied.items():
        run(["codesign", "--force", "--sign", "-", path], check=False)
    for base, dirs, files in os.walk(ofx):
        for f in files:
            p = os.path.join(base, f)
            if is_macho(p):
                run(["codesign", "--force", "--sign", "-", p], check=False)
    for bundle in list(os.listdir(ofx)) if os.path.isdir(ofx) else []:
        run(["codesign", "--force", "--sign", "-", os.path.join(ofx, bundle)], check=False)
    run(["codesign", "--force", "--sign", "-", app], check=False)

    # --- report ----------------------------------------------------------
    total = 0
    for base, dirs, files in os.walk(app):
        for f in files:
            p = os.path.join(base, f)
            try:
                total += os.path.getsize(p)
            except OSError:
                pass
    print("bundle: %s (%.0f MB, %d dylibs)" % (app, total / 1e6, len(copied)))


if __name__ == "__main__":
    main()
