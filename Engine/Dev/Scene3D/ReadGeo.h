/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_ENGINE_READGEO_H
#define NATRON_ENGINE_READGEO_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "../../../Global/Macros.h"

#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "../../EffectInstance.h"
#include "../../ViewIdx.h"
#include "../../EngineFwd.h"
#include "ArchiveProvider.h"
#include "MaterialProvider.h"
#include "MeshProvider.h"
#include "SubdivisionProvider.h"
#include "MeshData.h"
#include "GeoSequence.h"
#include "ReadGeoImport.h"

NATRON_NAMESPACE_ENTER

// Alembic multi-emit entry (the ReadAlembicArchive engine model) — declared
// here so ReadGeo.h's private members can store them; defined in ReadGeo.cpp
// (unconditional forwards: the GUI TUs include this header without the
// Alembic compile definition).
struct RgAbcEntry;
struct RgAbcFrame;

struct ReadGeoPrivate;

/**
 * @brief Import geometry from .glb/.gltf (glTF), .fbx, .abc (Alembic) or
 * .obj (Wavefront) files.
 * Parser dispatches on file extension. Displays meshes in the 3D viewport.
 *
 * Universal double-interface node: the "Output Single Mesh" knob switches
 * between the two consumes modes below.
 * - Single mesh (default): the classic ReadGeo — one merged/selected mesh
 *   through MeshProvider::getMeshData.
 * - Object hierarchy (multi-emit): the file's full node tree is exposed as
 *   many SceneNodes through the ArchiveProvider accessors (the
 *   ReadGeoArchive behavior; glTF/FBX files in Phase 1).
 */
class ReadGeo
    : public EffectInstance
    , public MaterialProvider
    , public SubdivisionProvider
    , public MeshProvider
    , public ArchiveProvider
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static EffectInstance* BuildEffect(NodePtr n) { return new ReadGeo(n); }

    ReadGeo(NodePtr node);
    virtual ~ReadGeo();

    // SubdivisionProvider: Subdivision (Cycles) group, render-time dicing
    virtual bool getSubdivisionParams(double time, SubdivisionParams* out) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 0; }
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual bool getCanTransform() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return PLUGINID_NATRON_READGEO; }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return "ReadGeo"; }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL
    { grouping->push_back("3D"); }

    virtual bool isInputOptional(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return true; }

    virtual void addAcceptedComponents(int inputNb, std::list<ImagePlaneDesc>* comps) OVERRIDE FINAL;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return eRenderSafetyInstanceSafe; }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual bool supportsMultiResolution() const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual bool getCreateChannelSelectorKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual bool isHostChannelSelectorSupported(bool*, bool*, bool*, bool*) const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Get the mesh data for 3D viewport rendering.
     * @param time Current time for animated transforms. Pass -1 for frame 0.
     */
    virtual MeshDataPtr getMeshData(double time = -1) const OVERRIDE;
    // Scene formats (single mode): return the cached built snapshot (stable
    // pointer, no per-call deep copy). Falls back to getMeshData() for
    // sequences / legacy/non-scene sources.
    virtual MeshDataPtr getMeshDataForDisplay(double time = -1) const OVERRIDE;

    /**
     * @brief Update the transform matrix for the given time.
     */
    void updateTransformAtTime(MeshData* mesh, double time) const;

    /**
     * @brief Update the vertex positions for the given time. Used by animated
     * (deforming) meshes — for static meshes this is a no-op. Topology stays
     * constant across samples; only positions change.
     */
    void updateVerticesAtTime(MeshData* mesh, double time) const;

    // MaterialProvider interface
    virtual void getMaterialBaseColor(double time, double& r, double& g, double& b) const OVERRIDE;
    virtual double getMaterialRoughness(double time) const OVERRIDE;
    virtual double getMaterialMetallic(double time) const OVERRIDE;
    virtual double getMaterialSpecular(double time) const OVERRIDE;
    virtual void getMaterialEmission(double time, double& r, double& g, double& b, double& strength) const OVERRIDE;
    virtual double getMaterialTransmission(double time) const OVERRIDE;
    virtual double getMaterialIOR(double time) const OVERRIDE;
    virtual std::string getMaterialTextureFile() const OVERRIDE;
    virtual std::string getMaterialDiffuseColorspace() const OVERRIDE;
    virtual std::string getMaterialNormalMapFile() const OVERRIDE;
    virtual std::string getMaterialRoughnessMapFile() const OVERRIDE;
    virtual std::string getMaterialMetallicMapFile() const OVERRIDE;
    virtual std::string getMaterialOpacityMapFile() const OVERRIDE;
    virtual bool hasMaterialInput() const OVERRIDE;
    virtual MaterialProvider* getConnectedMaterial() const OVERRIDE;

    /**
     * @brief The file material the node-level material getters present in
     * single-mesh mode: the selected part's material (Object menu), else the
     * first part that carries one — the same selection
     * applyImportedMaterialKnobs() mirrored into the material knobs at load.
     * Returns null when nothing is loaded or the file has no material.
     */
    const GeoImportMaterial* activeFileMaterial() const;

    /**
     * @brief True when the node's material SCALAR knobs (base color,
     * roughness, metallic, specular, transmission, ior) have DIVERGED from
     * activeFileMaterial() — the single-mode merged slot providers then
     * serve the knob values over the file's scalars (maps stay
     * file-sourced). Evaluated live at render time: a knob drag takes over,
     * and matching the file values again restores the file-faithful look.
     * Time-aware so animated material knobs evaluate at the render frame.
     */
    bool materialKnobsOverrideActive(double time) const;

    /**
     * @brief True when the diffuse-texture knob itself differs from the
     * active file material's diffuse map — the node-level texture override
     * for the merged slot providers. Keys off the texture ONLY: a scalar
     * drag must keep every slot's own texture.
     */
    bool textureKnobOverrideActive() const;

    // --- ArchiveProvider interface (active when Output Single Mesh is OFF) ---
    // Ported from ReadGeoArchive — the consumers (SceneGraph::rebuild,
    // ScanlineRender, CyclesRenderer) route through whichever interface
    // isMultiEmit() points at.
    int getSceneNodeCount() const OVERRIDE;
    bool getSceneNodeAt(int idx, double time,
                        std::string& outName,
                        int& outParentLocalIndex,
                        bool& outIsMesh,
                        float outLocalMatrix[16]) const OVERRIDE;
    MeshDataPtr getMeshDataAt(int idx, double time = -1.0) const OVERRIDE;

    // Caller must hold the mesh mutex — the wrapper (getMeshDataAt) takes it
    // so its canvas-side edge build is serialized with the payload walk.
    MeshDataPtr getMeshDataAtImpl(int idx, double time = -1.0) const;
    std::vector<ArchiveTreeEntry> getEntryTree() const OVERRIDE;
    bool getEntryWorldMatrix(int idx, double time, float outWorld[16]) const OVERRIDE;
    bool getRootMatrix(float outRoot[16]) const OVERRIDE;
    MaterialProvider* getEntryMaterialProvider(int idx) const OVERRIDE;
    bool isInstancerAt(int idx) const OVERRIDE;
    bool getInstancerAt(int idx, GeoArchiveInstancerData& out) const OVERRIDE;
    MeshDataPtr getMeshDataByMeshIndex(int meshIndex, double time = -1.0) const OVERRIDE;
    MaterialProvider* getMeshMaterialProviderByMeshIndex(int meshIndex) const OVERRIDE;
    /** @brief Per-face file materials of the single-mode MERGED mesh
     *  (the Cycles consumer). count = distinct file materials present on the
     *  last merged build (0 = none — consumers fall back to the node-level
     *  material knobs); i indexes that distinct set, first-use order. */
    int getMergedMaterialCount() const;
    MaterialProvider* getMergedMaterialProvider(int i) const;
    /** @brief Mode flag: false = single mesh (getMeshData path), true = the
     *  multi-emit hierarchy above. The knob's missing-from-project fallback
     *  is single-mesh (the default knob value is ON). */
    bool isMultiEmit() const OVERRIDE;

Q_SIGNALS:
    // Archive contents tree auto-refresh (ArchiveTreeWidget connects to this
    // signal by name on any ArchiveProvider node). The unified node was
    // merged from the archive node WITHOUT it — the tree was built once at
    // panel construction and never refreshed on load / mode flip / Reload.
    void archiveReloaded();

private:

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    // Project load: recreate the morph-weight knobs from the saved target
    // list BEFORE loadKnobs runs, so the saved values + keyframes restore by
    // knob name (dynamic knobs are absent from the holder during loadKnobs
    // otherwise).
    virtual void onKnobsAboutToBeLoaded(const NodeSerializationPtr& serialization) OVERRIDE FINAL;
    // Called once after all knobs are restored from a saved project. Loads the
    // geometry from the restored file path so the scene shows up without the
    // user having to hit "Reload" manually.
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale& scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadata(NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE WARN_UNUSED_RETURN;

    // --- Morph Weights (glTF shape keys / FBX blend shapes) ---
    // Enumerate the file's distinct morph sets into an ordered target list
    // (caller holds _meshMutex; reads rt.data).
    void collectMorphTargets(std::vector<GeoMorphTargetRef>* out) const;
    // Sync the per-target weight knobs to `targets`: re-label existing
    // morphW<i> knobs, create missing ones, delete extras. When the list
    // changed since the last sync, knob values reset to the new rest weights.
    // Returns true when the knob structure changed (the caller then calls
    // recreateKnobs(true) — ReadGeoArchive must do that outside its mutex).
    // Caller holds _meshMutex; GUI-thread only.
    bool syncMorphWeightKnobs(const std::vector<GeoMorphTargetRef>& targets);
    // Fill the runtime's override store from the weight knobs at `time`
    // (caller holds _meshMutex). No-op when Use File Morph Weights is on.
    void applyMorphOverrideAt(double time) const;

    void loadAlembicGeo(const std::string& path);
    void loadObjGeo(const std::string& path);
    // OBJ (.obj) multi-emit: Wavefront groups become one root-level mesh
    // entry each (per-group vertices pruned out of the file's global pool —
    // the archive machinery indexes piece-local vertices). Parsed into
    // _imp->rt.data, then the shared finishArchiveGeo tail.
    void loadObjArchiveGeo(const std::string& path);
    // Alembic (.abc) multi-emit: the ReadAlembicArchive engine behavior
    // (IXform/IPolyMesh walk, per-entry sample times/matrices, animated-vert
    // pre-load) onto ReadGeo's own state. Abc multi-emit carries no file
    // materials, and Bake Transforms does not apply (the legacy node has no
    // bake pass) — the mode still hides/shows the same knob groups. Caller
    // holds _meshMutex (loadGeoFromFile side).
    void loadAbcArchiveGeo(const std::string& path);
    // Shared post-parse tail of the archive loaders (caller holds _meshMutex,
    // rt.data already filled): Bake Transforms flag, objectFilter /
    // includeMeshes / excludedPaths subtree filter, info line, morph-knob
    // sync. Split from loadArchiveGeo so the OBJ loader shares it.
    void finishArchiveGeo(const std::string& path);
    // glTF 2.0 (.gltf/.glb) via cgltf and FBX (.fbx) via ufbx, read through
    // the shared GeoArchiveRuntime (ReadGeoImport.h) — the same parse +
    // per-frame evaluation machinery ReadGeoArchive uses. Loads the whole
    // scene once, fills the Object dropdown ("All parts (merged)" + one entry
    // per mesh part) and publishes the initial mesh; per-frame fetches go
    // through buildSceneMesh().
    void loadSceneGeo(const std::string& path, const std::function<bool(double)>* progress = nullptr);
    // Object-hierarchy (multi-emit) loader: the ReadGeoArchive::loadArchiveFile
    // behavior onto ReadGeo's own state (rt / visible / entryMaterials /
    // seqRt under _meshMutex — the caller holds it). The knob-visibility
    // switch, filter application and info line mirror the archive node.
    void loadArchiveGeo(const std::string& path,
                        const std::function<bool(double)>* progress = nullptr);
    // Re-build Materials: standalone ReadGeo + Material3D node set beside this
    // node that replicates the archive-mode output (ported from
    // ReadGeoArchive::rebuildMaterialsSet). Multi-emit mode only.
    void rebuildMaterialsSet();
    // "Import Cameras" / "Import Lights": parse the USD file (a second,
    // lightweight pass) and spawn one Camera3D / Light3D per imported object
    // with its rest world transform baked onto the node, then wire everything
    // — this ReadGeo plus the imported objects — into a single Scene3D.
    void importUsdSceneObjects(bool wantCameras);
    // Seed this (freshly created) node from an ALREADY-PARSED archive instead
    // of re-reading the file: used by Re-build Materials so N part nodes share
    // the parent's single parse. `partArchive` is a self-contained, minimal
    // archive for one mesh part (its ancestor chain + that one mesh, sharing
    // the MeshDataPtr). Static only (no Stage): rebuilt parts are rest-pose.
    bool adoptSharedArchivePart(const GeoArchiveResult& partArchive,
                                const std::string& filePath);
    // Build the MeshData for the current selection at `time` (caller holds
    // _meshMutex): merged = every mesh entry's evaluated vertices baked
    // through its world matrix, concatenated; single part = that part's
    // vertices with its world matrix either baked (Bake Transforms on) or
    // carried in MeshData::transform (off). Cached per (frame, selection,
    // bake) — a merged animated asset costs one bake per visited frame.
    MeshDataPtr buildSceneMesh(double time, const std::function<bool(double)>* progress = nullptr) const;
    // Write file-authored PBR values into the material knobs (Material page +
    // Texture Maps page). Only called when the file actually had a material.
    void applyImportedMaterialKnobs(const GeoImportMaterial& material);
    // Reset the material knobs to the no-material defaults + clear the
    // texture — a newly loaded file that carries NO material must not
    // inherit the previous file's material (the stale-texture bug: swap
    // mixamo.fbx to a material-less liquid sequence and Cycles renders a
    // texture that no longer exists). Deliberately NOT run when the file has
    // a material: applyImportedMaterialKnobs overwrites everything in that
    // case. Caller holds _meshMutex, GUI thread.
    void resetMaterialKnobs();
    // True when the material knobs still mirror the file's material (a fresh
    // node's defaults, or a just-applied mirror). A same-file reload then
    // re-seeds; a user-diverged set keeps their edits instead of snapping the
    // sliders back to the loaded values.
    bool materialKnobsMatchFile(const GeoImportMaterial& material) const;
    // Time-aware variant used by materialKnobsOverrideActive at render time
    // (getValueAtTime so animated material knobs evaluate at the frame).
    bool materialKnobsMatchFileAt(double time, const GeoImportMaterial& material) const;
    // Scalar / texture halves of materialKnobsMatchFileAt — the merged-slot
    // override keys its getters off them separately.
    bool materialScalarsMatchFileAt(double time, const GeoImportMaterial& material) const;
    bool materialTextureMatchesFile(const GeoImportMaterial& material) const;
    // True when the mirrored material knobs still sit at the resetMaterialKnobs
    // factory values (nothing loaded or written into them yet) — qualifies a
    // fresh instance's FIRST load for the mirror seed.
    bool materialKnobsAtDefaults() const;
    // Dispatch on file extension (.obj/.abc), guarded by _imp->isLoading, then
    // refresh metadata. Shared by knobChanged (file/reload/object change) and
    // onKnobsLoaded (project load).
    void loadGeoFromFile(const std::string& path);

    // --- File sequence (one file per frame, '#' pattern from the file dialog)
    // Per-frame mesh fetch of a detected sequence (caller holds _meshMutex):
    // clamps `time` into the sequence's file-frame range (holding the ends
    // and gaps), serves the built mesh from/to the bounded LRU frame cache.
    MeshDataPtr getMeshDataAtSeqFrame(double time) const;
    // Frame builders: each parses ONE frame file into *out / returns the
    // built mesh (caller holds _meshMutex). OBJ: via the shared group
    // parser; Alembic: direct single-sample read of the reference's
    // selected object; scene formats: one throwaway GeoArchiveRuntime per
    // frame (frame-0 evaluation).
    bool buildObjSeqFrame(int frame, MeshData* out, std::string* err) const;
    bool buildAbcSeqFrame(int frame, MeshData* out, std::string* err) const;
    MeshDataPtr buildSceneSeqFrame(int frame, std::string* err) const;

    // --- Object-hierarchy (multi-emit) helpers — ported from ReadGeoArchive ---
    // FPS for the file-animation time mapping (fps knob when set, else the
    // project frame rate).
    double archiveFps() const;
    // Resolve the per-frame runtime for timeline `time` in sequence mode
    // (caller holds _meshMutex). NULL / *outFallbackToReference = sample the
    // reference rt (agent comment in ReadGeoArchive::ensureSequenceFrame).
    std::shared_ptr<GeoArchiveRuntime> ensureSequenceFrameArch(double time,
                                                               bool* outFallbackToReference) const;
    // Alembic multi-emit sequence: the RgAbcFrame runtime for timeline `time`
    // (caller holds _meshMutex) — per-frame files parse standalone, hold the
    // reference on failure/hierarchy mismatch.
    std::shared_ptr<RgAbcFrame> ensureAbcSequenceFrame(double time,
                                                       bool* outFallbackToReference) const;
    // Show/hide the per-mode knob groups (setSecret) to match the current
    // Output Single Mesh value. Also called from initializeKnobs.
    void applyModeVisibility();

    std::unique_ptr<ReadGeoPrivate> _imp;
    // Guards _lastMeshData and the loaded animation-sample state: file (re)load
    // runs on the GUI thread (knobChanged/onKnobsLoaded) while getMeshData is
    // called from render workers and the 3D-viewport paint.
    mutable std::mutex _meshMutex;
    mutable MeshDataPtr _lastMeshData;
    // Last mesh successfully handed to display-only consumers. Kept across a
    // reload so a frame change during a re-parse keeps the previous geometry
    // on screen instead of dropping the SceneNode for 1-2 s.
    mutable MeshDataPtr _lastDisplayMesh;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_READGEO_H
