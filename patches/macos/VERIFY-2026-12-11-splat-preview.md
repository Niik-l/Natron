# Verification — macOS splat preview (2026-12-11, branch `mac-port` @ `2a7ca7c`)

The 3D viewport's per-splat preview was verified on the macOS VM after the
compatibility-layer and shader-attribute fixes (patch `0045/45`,
`gui: draw the splat preview with per-splat soft points`). The Windows half of
the same evidence is in that commit message; this is the core-profile half.

## Build

Incremental, on the existing `~/natron` checkout (`build-mac/` configured
before):

```sh
cd ~/natron && tools/mac-build/build-all.sh     # or 04-natron + 06-bundle
```

`04-natron` rebuilt 24 ninja targets (~2 min: Engine relink, `Gui/*` incl.
`Viewport3D.cpp`, shiboken wrappers, `Natron.app` link) and `06-bundle`
produced `dist/Natron.app` (580 MB, 153 dylibs) + `dist/Natron.dmg` (250 MB).

`06-bundle` failed on its first run at `shutil.rmtree(dist)`: **`OSError:
[Errno 66] Directory not empty`**. `dist/` held a single `.DS_Store` which
Finder recreated between `rmtree`'s scan and its final `rmdir`. `tools/macos-bundle.py`
now retries and exits with a message instead of a traceback.

## Splat preview

`Tests/raccoon.ntp` + `racoonfamily.spz` (23 MB) copied to `~/vp3d-test/`, the
project's absolute Windows path rewritten to the VM copy. The `.spz` is not in
the repo, so this is the only way to exercise `drawSplatsNode` on the Mac.

Run (GUI must be in the Aqua session, see `INSTALL_MACOS.md`):

```sh
sudo launchctl asuser $(id -u) sudo -u $USER env \
  NATRON_3D_LIVE_GRAB=1 NATRON_VP_TIMING=1 \
  dist/Natron.app/Contents/MacOS/Natron ~/vp3d-test/raccoon-vp3d.ntp
```

`NATRON_3D_LIVE_GRAB` writes `/tmp/vp3d_live.png` from `grabFramebuffer` every
second, which works over SSH — unlike `screencapture` (TCC blocks it).

**Pass.** 932 560 splats, SH degree 3, 221 MB uploaded to Metal for
`SplatRender`; the 3D viewport draws the cloud as coloured, variably sized soft
points over the grid, with white HUD text. Framebuffer readback (558×289):
22.0 % non-background, 10.0 % vivid colour — the same signature as Windows
(16.4 % / 8.6 % on a different framing). Colour survives in a *core* profile,
i.e. `aColor` at location 1 is bound from the legacy colour array by
`GLCompat`, and `gl_PointCoord` is defined without the `GL_POINT_SPRITE`
enable that the compatibility path needs. `[VPT]` laps after the first paint:
`sync` 0.2–0.5 ms, `draw` 0.2–0.6 ms.

## Found while setting up — cause and fix (2026-12-11, patch `0047/47`)

`saved` layouts do not restore a 3D viewport that shares a pane with a viewer:
pane1 in `raccoon.ntp` is `<Tabs>Viewer1, viewport3d1</Tabs>` with
`<Index>1</Index>`, and on macOS only `Viewer1` came back (no error in the log).

**It was not a restore bug and not macOS-specific in the code.** `ProjectGui::load`
only rebuilds the project's 3D viewport tabs inside `if (loadWorkspace)`, and
`loadWorkspace` is `getLoadProjectWorkspce()` unless the load is an autosave —
a preference whose default is **false** (`Engine/Settings.cpp:1747`). The Windows
machine has it enabled (`loadProjectWorkspace=true` in `HKCU\Software\INRIA\Natron`);
the macOS machine never wrote it (`defaults read com.inria.Natron
loadProjectWorkspace` -> absent), so it silently took the false default and the
whole restore block — viewports included — never ran. `NATRON_LAYOUT_DEBUG` made
that visible: with the preference off no `[LAYOUT]` line appeared at all, not even
the `removeTab` calls that `wipeLayout` makes when the workspace *is* restored.

Turning the preference on restores everything (`pane 'pane1': 2 tab(s) restored,
current index 1`, viewport paints), so the earlier "multi-tab pane" reading was
wrong: the single-tab variant worked in that session because the preference had
been enabled there.

That still left a real defect, fixed in patch `0047/47`
(`gui: recreate the project's 3D viewports without workspace restore`): the
viewports are now created *before* the `if (loadWorkspace)` branch, so a project
opened with the preference off keeps its 3D viewport (appended to the anchor
viewer pane, like histograms) instead of losing it — and, because
`<Viewport3Ds>` is written back from the live tabs
(`ProjectGuiSerialization.cpp:145`), instead of losing it permanently on the next
save.

Verified on the VM with `raccoon.ntp` in both modes: pref off -> `[LAYOUT] ...
workspace restore off`, `viewport3d1` created, tab next to `Viewer1`, 932 560
splats painted, live grab 215 KB; pref on -> layout restored unchanged, current
index 1. The macOS preference is now enabled, matching Windows.
