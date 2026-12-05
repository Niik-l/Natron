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
  "generator": { "name": "usdhelper", "version": "0.1.0", "usd": "26.11" },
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
  "sceneObjects": [ ... ]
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
  "chanTr": -1, "chanRot": -1, "chanSc": -1, "chanWeights": -1
}
```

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
  "vertexColorsAreMaterial": false
}
```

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
meshes).

```jsonc
{
  "name": "Buildings",
  "path": "/MediterraneanHills/Buildings",
  "prototypes": [
    { "meshIndices": [4], "transforms": {offset,count,type:"f32"} }  // N*16
  ]
}
```

Prototype meshes are emitted as ordinary `meshes[]` entries only (the helper bakes
the prototype subtree's local-to-instancer transform into their vertices) and are
referenced by `prototypes[].meshIndices`; they have no owning node, so consumers
draw them only through the instancer. `GeoArchiveNodeData::isInstancerPrototype`
exists as a reserved flag for formats that do emit prototype nodes.

### sceneObjects[]

`{ "path", "name", "type" }` for cameras/lights (Archive Contents tree).

## v1 limits

Static sample only (no animation samplers); `UsdSkel` rest pose; curves are
tessellated to 4-sided tubes; deeper `UsdShade` deferred. See
`Engine/Dev/OPENUSD-SCOPE.md`.
