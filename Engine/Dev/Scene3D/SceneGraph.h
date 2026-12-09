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

#ifndef NATRON_ENGINE_SCENEGRAPH_H
#define NATRON_ENGINE_SCENEGRAPH_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "../../../Global/Macros.h"

#include <cmath>
#include <string>
#include <map>
#include <vector>

#include "../../EngineFwd.h"
#include "MeshData.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Type of object in the 3D scene.
 */
enum SceneNodeType {
    eSceneNodeGroup,
    eSceneNodeMesh,
    eSceneNodeCard,
    eSceneNodeCamera,
    eSceneNodePointCloud,
    eSceneNodeSphere,
    eSceneNodeCube,
    eSceneNodeCylinder,
    eSceneNodeParticles,
    eSceneNodeVolume,
    eSceneNodeLight,
    eSceneNodeTransform,
    eSceneNodePath,         // Path3D rail: control points are world space, local = identity
    eSceneNodeSplats,       // ReadSplats: Gaussian splat scene, local = the node's own transform
    eSceneNodeInstancer     // Native instancer (UsdGeom.PointInstancer): prototype meshes
                            // + per-instance transforms queried from ArchiveProvider
                            // (archiveEntryIdx identifies the instancer entry).
};

/**
 * @brief A single node in the 3D scene graph.
 *
 * Stores a local transform and a computed world transform (parent chain composed).
 * All matrices are column-major (GL-ready for glMultMatrixf).
 */
struct SceneNode {
    SceneNodeType type;
    std::string name;          // Script name of the source Natron node
    NodeWPtr sourceNode;       // Weak ref — null if node was deleted

    float localMatrix[16];     // Column-major 4x4, computed from node's TRS knobs
    float worldMatrix[16];     // Column-major 4x4, = parent.world * this.local

    int parentIndex;           // -1 = root (no parent)
    std::vector<int> childIndices;

    int subIndex;              // For cards: which card (0-3). -1 for others.
    bool visible;

    // Optional mesh geometry. When non-null, renderers read mesh data from here
    // directly instead of round-tripping through sourceNode (which is required
    // for nodes like ReadAlembicArchive that emit many mesh SceneNodes from one
    // Natron source). ReadGeo populates this too so the code path is uniform.
    MeshDataPtr meshData;

    // For SceneNodes emitted by a multi-emit source (currently only
    // ReadAlembicArchive), this is the entry index used to look up the
    // mesh + transform via getMeshDataAt(idx, time) / getEntryWorldMatrix(idx,
    // time, m). -1 for single-emit sources (ReadGeo, procedurals) and for the
    // root SceneNode of a multi-emit source. Used by CyclesRenderer's
    // motion-blur path to re-query upstream at sub-frame times.
    int archiveEntryIdx;

    // Cryptomatte object name of an archive entry: "<node>/<leaf>" the way Blender names
    // imported objects, lengthened to "<node>/<parent>/<leaf>" when two entries share a
    // leaf and left empty (= `name`, the full path) when even that collides. Set by
    // SceneGraph::rebuild for mesh entries; empty for everything else.
    std::string cryptoName;

    // Per-part material override (GeoMaterialOverride). When non-null, the
    // renderer shades this node with this node's material instead of the source
    // node's own material. Null = use the source node's material. Set during
    // SceneGraph::rebuild when a GeoMaterialOverride lists this entry's path.
    NodeWPtr materialNode;

    // Native-instancer prototype overrides: parallel to the instancer's
    // prototypes (GeoArchiveInstancerData::prototypes). A non-null entry
    // shades that prototype's meshes with this material; null falls back to
    // materialNode / the file material. Set during SceneGraph::rebuild when a
    // GeoMaterialOverride lists a prototype prim path, one of its mesh paths,
    // or a bare prototype/mesh leaf name. Empty for non-instancer nodes.
    std::vector<NodeWPtr> instancerPrototypeMaterial;

    // Rotation/scale pivot for this node's user transform, in the space where the
    // user T/R/S is applied (world / parent space). The user transform rotates and
    // scales around this point instead of the origin — set for ReadAlembicArchive
    // from its "Rotation Pivot" knob so the archive turns around its authored origin
    // or bbox centre rather than swinging around (0,0,0). {0,0,0} = origin (default
    // for every other node — no behaviour change). The gizmo reads it too so the
    // handle sits on the pivot.
    float pivot[3];

    // Local-space AABB of meshData, filled by SceneGraph::rebuild (cached by
    // pointer + version). Lets the pivot pass and the viewport proxy work from
    // 8 corners instead of scanning every vertex each paint.
    bool hasBounds;
    float boundsMin[3];
    float boundsMax[3];

    SceneNode()
        : type(eSceneNodeGroup)
        , parentIndex(-1)
        , subIndex(-1)
        , visible(true)
        , archiveEntryIdx(-1)
        , hasBounds(false)
    {
        setIdentity(localMatrix);
        setIdentity(worldMatrix);
        pivot[0] = pivot[1] = pivot[2] = 0.0f;
        boundsMin[0] = boundsMin[1] = boundsMin[2] = 0.0f;
        boundsMax[0] = boundsMax[1] = boundsMax[2] = 0.0f;
    }

    static void setIdentity(float m[16])
    {
        for (int i = 0; i < 16; ++i) m[i] = 0;
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    }
};

/**
 * @brief A lightweight scene graph for the 3D viewport.
 *
 * Owns a flat vector of SceneNodes with parent/child indices forming a tree.
 * Rebuilt from the Natron node graph each frame. World transforms are computed
 * in a single depth-first pass.
 *
 * All matrices are stored column-major (GL-ready).
 * No OpenGL dependencies — this class lives in Engine.
 */
class SceneGraph
{
public:

    SceneGraph();

    /**
     * @brief Rebuild the scene graph from the project's node list.
     * Call this once per frame before rendering.
     *
     * Three passes:
     *   1. Discover nodes and extract local transforms
     *   2. Link Group3D inputs to children via parent/child indices
     *   3. Compute world transforms (depth-first traversal)
     */
    void rebuild(const NodesList& allNodes, double time);

    /** @brief Get all scene nodes (read-only). */
    const std::vector<SceneNode>& nodes() const { return _nodes; }

    /** @brief Get root node indices (nodes with no parent). */
    const std::vector<int>& rootIndices() const { return _rootIndices; }

    /** @brief Find a node by name. Returns -1 if not found. */
    int findByName(const std::string& name) const;

    /** @brief Number of nodes in the scene. */
    int size() const { return (int)_nodes.size(); }

    /** @brief Copy the node list + root indices out (fallback snapshot). */
    void snapshot(std::vector<SceneNode>& nodes, std::vector<int>& roots) const {
        nodes = _nodes;
        roots = _rootIndices;
    }

    /** @brief Replace the node list + root indices (restore a snapshot). */
    void restore(std::vector<SceneNode> nodes, std::vector<int> roots) {
        _nodes = std::move(nodes);
        _rootIndices = std::move(roots);
    }

    // Matrix utilities (column-major, GL-ready)
    static void buildTRS(float tx, float ty, float tz,
                         float rx, float ry, float rz,
                         float sx, float sy, float sz,
                         float out[16]);

    // Like buildTRS but rotates/scales around `pivot` (px,py,pz) instead of the
    // origin: out = T(t) · T(P) · R · S · T(-P). At pivot=(0,0,0) it equals buildTRS.
    static void buildTRSPivot(float tx, float ty, float tz,
                              float rx, float ry, float rz,
                              float sx, float sy, float sz,
                              float px, float py, float pz,
                              float out[16]);

    // out = the transform that applies `a` FIRST and then `b`. On these
    // column-major (GL-layout) arrays that is the product B × A, i.e. the
    // opposite of what the argument order suggests: to parent `local` under
    // `parent` (world = Parent × Local) call multiply(local, parent, world).
    // The scene graph composed its hierarchy the other way round until
    // 2026-10-19 (children of a rotated / scaled parent stayed put and turned
    // in place; Blender-exported Alembic hierarchies landed in the wrong spot).
    static void multiply(const float a[16], const float b[16], float out[16]);

private:

    void computeWorldTransforms();
    void computeWorldRecursive(int nodeIdx);

    // Cached local AABB per MeshData (pointer + version). Bounded: the cache is
    // cleared if it grows past a large cap (per-frame baked meshes allocate new
    // pointers).
    struct CachedBounds {
        unsigned long long version;
        float mn[3];
        float mx[3];
    };
    std::map<const MeshData*, CachedBounds> _boundsCache;
    bool getMeshBounds(const MeshDataPtr& mesh, float mn[3], float mx[3]);

    std::vector<SceneNode> _nodes;
    std::vector<int> _rootIndices;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_SCENEGRAPH_H
