# Natron neutral geometry archive (`.usdarc`) v1

Produced by `usdhelper.py` (OpenUSD/pxr) and read by
`Engine/Dev/Scene3D/ReadGeoArchiveUsdNeutral.cpp`. It is the out-of-process
hand-off between pxr and Natron's `GeoArchiveResult` contract. Natron never
links pxr.

## Container

```
offset 0   : magic  = "USDARC1\n"            (8 bytes)
offset 8   : uint64  jsonLength (little-endian)
offset 16  : manifest JSON (UTF-8, jsonLength bytes)
offset 16+n: buffers blob
```

All numeric arrays live in the buffers blob and are referenced from the JSON
by `{ "offset": <bytes>, "count": <elements>, "type": "f32"|"i32"|"u32"|"f64" }`.

## Manifest

```jsonc
{
  "format": "natron-geoarchive",
  "version": 1,
  "generator": { "name": "usdhelper", "version": "0.2.0", "usd": "26.11" },
  "source": "C:/.../scene.usd",
  "upAxis": "Y" | "Z",
  "metersPerUnit": 1.0,
  "timeCodeUsed": 184.0,            // null = default time
  "timeCodesPerSecond": 24.0,
  "rootMatrix": [16 floats],        // Natron column-major, mpu + upAxis baked
  "animTimeBegin": 0.0,             // v1 is static
  "animTimeEnd": 0.0,
  "reverseWinding": false,
  "nodes":  [ ... ],
  "meshes": [ ... ],
  "materials": [ ... ],
  "instancers": [ ... ],
  "sceneObjects": [ ... ],
  "cameras": [ ... ],
  "lights": [ ... ]
}
```

### nodes[]

Parents-before-children. `parent` indexes `nodes`, -1 = root.

```jsonc
{
  "path": "/World/Geom/Cube",
  "name": "Cube",
  "parent": 3,
  "isMesh": false,
  "meshIndex": -1,
  "isInstancer": false,
  "instancerIndex": -1,
  "role": "",                  // "prototype" for hidden instancer prototypes
  "hasTrs": false,
  "matrix": [16 floats],       // rest local, Natron column-major
  "chanTr": -1, "chanRot": -1, "chanSc": -1, "chanWeights": -1,
  "anim": {                    // OPTIONAL: xform time samples
    "times": [0.0417, 1.0],    // absolute source seconds (timeCode / tps)
    "matrices": {offset,count,type:"f32"}   // N*16, column-major
  }
}
```

Node `anim.matrices` are the composed local matrix at each authored xformOp
time code. The frame evaluator linearly interpolates between samples; integer
frames land exactly on a sample for normal frame-rate playback.

### meshes[]

Vertex arrays are in the mesh prim's local frame (prototype meshes are baked
into their instancer's local frame).

```jsonc
{
  "material": 2,               // index into materials[], -1 = none
  "skin": -1,
  "numVertices": 8,
  "numFaces": 6,
  "vertices":    {offset,count,type:"f32"},   // x,y,z
  "faceIndices": {offset,count,type:"i32"},
  "faceCounts":  {offset,count,type:"i32"},
  "uvs":         {offset,count,type:"f32"},   // per-corner u,v (optional)
  "hasUVs": true,
  "texCoordComponents": 2,
  "vertexColors": {offset,count,type:"f32"},  // per-corner r,g,b (optional)
  "hasVertexColors": false,
  "vertexColorsAreMaterial": false,
  "anim": {                    // OPTIONAL: point (vertex) time samples
    "times": [0.0417, 1.0],
    "points": {offset,count,type:"f32"}     // N * numVertices * 3
  }
}
```

Mesh `anim` carries per-time vertex positions (same vertex count, so topology,
UVs and vertex colors are reused). Topology animation is not carried; instancer
transforms are still a single static sample in v1.

### materials[]

Mirrors `GeoImportMaterial` (see `ReadGeoImport.h`): `present`, `name`,
`baseColor[3]`, `roughness`, `metallic`, `specular`, `emission[3]`,
`emissionStrength`, `transmission`, `ior`, `diffuseMapPath`,
`opacityMapPath`, `opacity`, `textureUsesAlpha`, `metallicRoughnessMapPath`,
`roughnessMapChannel`, `metallicMapChannel`, `normalMapPath`,
`baseColorFromVertexColor`, `ormMetallicEnabled`.

### instancers[]  (native instancing)

One record per `UsdGeom.PointInstancer`. Each prototype group lists the mesh
indices it instantiates (a USD prototype may be a multi-mesh subtree) plus the
per-instance column-major transforms for the instances that use it. Instance
transforms exclude the prototype's own xform (it is baked into the prototype
meshes). Each prototype also carries its USD prim path/name, the per-mesh
prim paths/names (parallel to `meshIndices`), and the number of instances using
it, so the Archive Contents tree and the material-override picker can address
prototypes by their real USD paths.

```jsonc
{
  "name": "Buildings",
  "path": "/MediterraneanHills/Buildings",
  "prototypes": [
    {
      "path": "/MediterraneanHills/Buildings/Prototypes/prototype_0",
      "name": "prototype_0",
      "instanceCount": 5000,
      "meshIndices": [4],
      "meshPaths": ["/MediterraneanHills/Buildings/Prototypes/prototype_0/mesh_0"],
      "meshNames": ["mesh_0"],
      "transforms": {offset,count,type:"f32"}  // N*16, optional
    }
  ]
}
```

Prototype meshes are emitted as ordinary `meshes[]` entries only (the helper bakes
the prototype subtree's local-to-instancer transform into their vertices) and are
referenced by `prototypes[].meshIndices`; they have no owning node, so consumers
draw them only through the instancer. `GeoArchiveNodeData::isInstancerPrototype`
exists as a reserved flag for formats that do emit prototype nodes. Older
archives without `path`/`name`/`meshPaths`/`meshNames`/`instanceCount` still
load; the tree then falls back to synthesized labels.

### sceneObjects[]

`{ "path", "name", "type" }` for cameras/lights (Archive Contents tree).

### cameras[] / lights[]

Full rest-pose data for ReadGeo's **Import Cameras / Import Lights** buttons
(consumed via `listUsdSceneObjectsViaHelper`). Matrices are the composed world
matrix with `rootMatrix` (upAxis + metersPerUnit) baked in, Natron
column-major. Lens/light attributes are sampled at `timeCodeUsed` and only when
authored, matching the tinyusdz `listUsdSceneObjects` leg.

```jsonc
// cameras[]
{
  "path": "/World/Camera", "name": "Camera",
  "world": [16 floats],
  "focalLength": 50.0, "hAperture": 20.955, "vAperture": 15.2908,  // mm
  "nearClip": 0.1, "farClip": 1000000.0,
  "orthographic": false,
  "shiftX": 0.0, "shiftY": 0.0,   // apertureOffset / aperture
  "sensorFit": 1                   // 0 Independent, 1 Horizontal, 2 Vertical
}

// lights[]   kind: 0 Point, 1 Distant, 2 Spot, 3 Area, 4 Dome
{
  "path": "/World/Key", "name": "Key", "type": "RectLight",
  "world": [16 floats],
  "kind": 3,
  "color": [1.0, 1.0, 1.0],
  "intensity": 1.0, "exposure": 0.0,
  "radius": 0.5,                   // sphere/disk/cylinder
  "width": 1.0, "height": 1.0,     // RectLight
  "length": 1.0,                   // CylinderLight
  "angle": 1.06,                   // DistantLight: 2 * authored angle (deg)
  "textureFile": "C:/.../env.exr"  // DomeLight HDRI (optional)
}
```

## v1 limits

Xform + mesh-point animation samplers are carried (absolute-time seconds); the
neutral evaluator interpolates them. Not carried: topology animation, `UsdSkel`
skinning (rest pose only), morph targets, animated instancer transforms. Curves
are tessellated to 4-sided tubes; deeper `UsdShade` deferred. See
`Engine/Dev/OPENUSD-SCOPE.md`.
