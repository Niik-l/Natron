/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef NATRON_ENGINE_CYCLESRENDERER_H
#define NATRON_ENGINE_CYCLESRENDERER_H

#include "../../../Global/Macros.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <functional>

// Global-scope forward decl — MaterialProvider lives outside the
// Natron namespace (same convention as CameraProvider).
class MaterialProvider;

NATRON_NAMESPACE_ENTER

class SceneGraph;
struct ObjectVisibility;
struct LightRayVis;

/**
 * @brief Bridge between Natron's SceneGraph and Blender's Cycles renderer.
 *
 * Owns a ccl::Session and translates SceneGraph nodes into Cycles geometry.
 * Rendering happens on a background thread managed by Cycles internally.
 *
 * Usage:
 *   CyclesRenderer renderer;
 *   renderer.renderToBufferWithCamera(sceneGraph, camT/R/S, pixels, w, h, samples, time);
 */
class CyclesRenderer
{
public:
    // Why the real lens is off after the last sync (empty when it is on or wasn't asked for).
    std::string lensMessage() const;
    // Deep hidden layers: with k > 0 the next deep render's camera rays pass through their first
    // k objects, recording what lies behind them (layer k), with a transparent film so its alpha
    // is that layer's coverage.
    void setDeepPeel(int k);
    // Render on the GPU (CUDA) when this build and the machine have one; otherwise, or when the
    // GPU render fails (e.g. no kernels for this card), on the CPU. deviceMessage() says why the
    // GPU wasn't used (empty when it was, or wasn't asked for); gpuFailedLastRender() is true once
    // after a failed GPU render, so the caller can render again (on the CPU).
    void setUseGpu(bool gpu);
    std::string deviceMessage() const;
    bool gpuFailedLastRender();

    CyclesRenderer();
    ~CyclesRenderer();

    /**
     * @brief Set per-light ray-visibility overrides for the next render (light name
     * -> flags). Pass null to clear. Applied to the dome (background visibility) and
     * to point/area/spot light wrapper-object visibility during scene sync.
     */
    void setLightRayVisibility(const std::map<std::string, LightRayVis>* overrides);

    /**
     * @brief Initialize the render session with given resolution.
     * Must be called before syncScene or startRender.
     */
    bool initialize(int width, int height, int samples = 64);

    /**
     * @brief Sync scene with raw camera parameters (used by CyclesRender node).
     * Position and rotation in world space, focal length and aperture for FOV.
     */
    struct DOFParams {
        bool enabled = false;
        float apertureSize = 0.0f;  // pre-computed: focalLength / (2 * fstop)
        float focusDistance = 10.0f;
        int blades = 0;             // 0=circular, 3+=polygonal
        float bladeRotation = 0.0f; // radians
        // Real lens traced in the camera (empty = the thin lens above): 5 values per surface from
        // the front, radius / thickness / n_d / clear diameter (mm) / Abbe (LensTrace's format;
        // the stop has radius 0 and n_d 0). Focus at focusDistance from the entrance pupil.
        std::vector<float> lensSurfaces;
        float lensFocalLength = 50.0f;  // mm (the camera's)
        float lensFStop = 2.8f;
        float lensMmPerUnit = 1000.0f;  // world units are metres
        bool lensChromatic = false;     // trace R, G, B separately (axial / lateral colour)
        float lensVignetting = 1.0f;    // 1 = the lens's natural vignetting, 0 = even light
    };

    struct MotionBlurParams {
        bool enabled = false;
        float shutterTime = 0.5f;   // in frames
        int shutterPosition = 1;    // 0=Start, 1=Center, 2=End
    };

    /**
     * @brief One column-major 4x4 world matrix, sampled at a shutter time.
     */
    struct MotionMatrix { float m[16]; };

    /**
     * @brief Per-node world matrices at one shutter time, keyed by
     * SceneNode::name (the same key the visibility map uses). Keyed rather
     * than indexed so a sub-time rebuild that emits a different node count
     * can't silently mis-pair transforms.
     */
    typedef std::map<std::string, MotionMatrix> MotionMatrixMap;

    /**
     * @brief Supply per-node world matrices sampled at shutter open/close for
     * TRANSFORM motion blur (a keyframed geo node, an animated Group3D parent,
     * or a rigid Alembic with a baked xform). Deformation blur — vertices that
     * move — is handled separately during scene sync and needs nothing here.
     *
     * Both maps empty (the default) = no transform motion blur, i.e. the
     * pre-2026-08 behaviour. Applies to the next render only in the sense that
     * the maps are copied; call again per frame.
     */
    void setMotionTransforms(const MotionMatrixMap& open,
                             const MotionMatrixMap& close);

    struct IntegratorParams {
        int maxBounces = 7;
        int diffuseBounces = 7;
        int glossyBounces = 7;
        int transmissionBounces = 7;
        float aoFactor = 0.0f;       // 0 = disabled (proper GI), 1 = full AO
        int aoBounces = 0;
        float aoDistance = 10.0f;
    };

    /**
     * @brief Global dicing controls for meshes whose node has Subdivide on
     * (SubdivisionProvider). dicingScale multiplies every node's Dicing Rate
     * (pixels per edge): 1 for final renders, larger for previews, like
     * Blender's render/viewport dicing split. offscreenScale coarsens
     * geometry outside the frame (Cycles' Camera::offscreen_dicing_scale).
     */
    struct SubdivisionSettings {
        float dicingScale    = 1.0f;
        float offscreenScale = 4.0f;
    };
    void setSubdivisionSettings(const SubdivisionSettings& s);

    void syncSceneWithCamera(const SceneGraph& sg,
                             double camTX, double camTY, double camTZ,
                             double camRX, double camRY, double camRZ,
                             double focalLength, double hAperture, double vAperture,
                             double time = 0,
                             const std::vector<std::string>& requestedPasses = std::vector<std::string>(),
                             const std::map<std::string, ObjectVisibility>* visibilityMap = nullptr,
                             const std::set<std::string>* activeLights = nullptr,
                             const DOFParams* dof = nullptr,
                             const MotionBlurParams* motionBlur = nullptr,
                             const IntegratorParams* integrator = nullptr,
                             MaterialProvider* materialOverride = nullptr,
                             const std::set<std::string>* holdoutObjects = nullptr,
                             double lensShiftX = 0.0, double lensShiftY = 0.0,
                                   double nearClip = 0.1, double farClip = 10000.0);

    /**
     * @brief Start rendering (non-blocking). Cycles renders on its own thread.
     */
    void startRender();

    /**
     * @brief Cancel an in-progress render.
     */
    void cancelRender();

    /**
     * @brief Block until the current render finishes.
     */
    void waitForRender();

    /**
     * @brief Is a render currently in progress?
     */
    bool isRendering() const;

    /**
     * @brief Get the current render progress (0.0 - 1.0).
     */
    float getProgress() const;

    /**
     * @brief Get current sample count.
     */
    int getCurrentSample() const;

    /**
     * @brief Copy rendered pixels to an RGBA float buffer.
     * Buffer must be at least width * height * 4 floats.
     * Returns true if pixels were available.
     */
    bool getPixels(float* rgba, int width, int height) const;

    /**
     * @brief One deep sample: premultiplied RGBA + front/back depth.
     * Matches the layout produced by Cycles' DeepOutputDriver after its
     * Deep Recolor post-process (Combined RGB distributed into samples).
     */
    struct DeepPixelSample {
        float r, g, b, a;
        float z, zback;
    };
    /** Per-pixel deep sample lists, row-major in CYCLES orientation
     *  (bottom-up rows), size width*height. */
    typedef std::vector<std::vector<DeepPixelSample>> DeepPixelData;

    /**
     * @brief Render to a memory buffer (blocking) using raw camera parameters.
     *
     * @param outDeep         Optional: when non-null, deep output is enabled
     *                        (kernel accumulates per-pixel alpha+depth samples;
     *                        surfaces at primary hits, volumes per ray segment)
     *                        and the recolored deep samples are returned here.
     * @param deepMaxSamples  Kernel-side per-pixel sample cap (fixed-size
     *                        buffers; memory = W*H*cap*sizeof(sample)).
     */
    bool renderToBufferWithCamera(const SceneGraph& sg,
                                   double camTX, double camTY, double camTZ,
                                   double camRX, double camRY, double camRZ,
                                   double focalLength, double hAperture, double vAperture,
                                   std::vector<float>& outPixels,
                                   int width, int height, int samples = 64,
                                   double time = 0,
                                   DeepPixelData* outDeep = nullptr,
                                   int deepMaxSamples = 32,
                                   float deepMergeThreshold = 0.001f,
                                   float deepAlphaMergeThreshold = 0.01f,
                                   double lensShiftX = 0.0, double lensShiftY = 0.0,
                                   double nearClip = 0.1, double farClip = 10000.0);

    /**
     * @brief Render to memory buffers (blocking) with multiple AOV passes and light groups.
     *
     * @param requestedPasses  List of pass names to render (e.g. "Combined", "DiffDir", "Normal").
     *                         "Combined" is always included even if not listed.
     * @param outPassBuffers   Output map: pass name -> RGBA float pixel buffer (width*height*4).
     *                         Light group passes are named "Combined_<groupName>".
     */
    bool renderToBufferWithCameraMultiPass(const SceneGraph& sg,
                                            double camTX, double camTY, double camTZ,
                                            double camRX, double camRY, double camRZ,
                                            double focalLength, double hAperture, double vAperture,
                                            const std::vector<std::string>& requestedPasses,
                                            std::map<std::string, std::vector<float>>& outPassBuffers,
                                            int width, int height, int samples = 64,
                                            double time = 0,
                                            const std::map<std::string, ObjectVisibility>* visibilityMap = nullptr,
                                            const std::set<std::string>* activeLights = nullptr,
                                            const DOFParams* dof = nullptr,
                                            const MotionBlurParams* motionBlur = nullptr,
                                            const IntegratorParams* integrator = nullptr,
                                            MaterialProvider* materialOverride = nullptr,
                                            const std::set<std::string>* holdoutObjects = nullptr,
                                            DeepPixelData* outDeep = nullptr,
                                            int deepMaxSamples = 32,
                                            float deepMergeThreshold = 0.001f,
                                            float deepAlphaMergeThreshold = 0.01f,
                                            double lensShiftX = 0.0, double lensShiftY = 0.0,
                                   double nearClip = 0.1, double farClip = 10000.0);

    /**
     * @brief Set the number of samples for the next render.
     */
    void setSamples(int samples);

    /**
     * @brief Cryptomatte levels (ID/coverage pairs per pixel, 2..16, default 6). Each layer type
     * requested through the pass names "CryptoObject", "CryptoMaterial", "CryptoAsset" and
     * "CryptoCustom" produces ceil(levels/2) RGBA planes named <Type>00, <Type>01, ...
     */
    void setCryptomatteLevels(int levels);

    /// The pass list with every Cryptomatte type token replaced by its <Type>NN plane names.
    static std::vector<std::string> expandCryptomattePassNames(const std::vector<std::string>& passes, int levels);

    /// The manifests ({"name":"hex",...}) of the Cryptomatte layers of the last synced scene,
    /// keyed by layer prefix ("CryptoObject" ...). Empty until a scene with those passes was synced.
    std::map<std::string, std::string> getCryptomatteManifests() const;

    /**
     * @brief Enable/disable denoising.
     */
    void setDenoise(bool enabled);

    /**
     * @brief Get render width/height.
     */
    int getWidth() const;
    int getHeight() const;

    /**
     * @brief Save pass buffers to a multi-layer EXR file using OIIO.
     * Each entry maps pass name → float buffer (w*h*4 floats).
     */
    /**
     * @brief Output settings overlay for saveMultiLayerEXR.
     * Strings are matched case-insensitively; unknown values fall back
     * to defaults so a user-typed JSON spec can't silently break the
     * write path.
     */
    struct ExrOutputOptions {
        // Pixel type. "32-bit Full" (default), "16-bit Half", or
        // "8-bit Integer" (ignored for EXR — falls back to half).
        std::string bitDepth;
        // EXR compression: ZIP (default), ZIPS, PIZ, DWAA, DWAB, RLE,
        // PXR24, B44, B44A, None.
        std::string compression;
        // Output colorspace for LDR (PNG/JPG/TIFF) writes: the rendered
        // scene-linear pixels are converted to this OCIO colorspace before
        // quantizing. Empty / "Raw" / the scene_linear name = no conversion.
        // EXR ignores this (always written scene-linear + tagged).
        std::string colorspace;
    };

    // Existing 3-arg form kept for backward compatibility with the
    // manual "Save Multi-Layer EXR" button in CyclesRender.
    static bool saveMultiLayerEXR(const std::string& filepath,
                                   const std::map<std::string, std::vector<float>>& passBuffers,
                                   int width, int height);

    // Per-pass form — used by CyclesRenderPassManager so each pass can
    // carry its own bit-depth / compression spec from the JSON.
    static bool saveMultiLayerEXR(const std::string& filepath,
                                   const std::map<std::string, std::vector<float>>& passBuffers,
                                   int width, int height,
                                   const ExrOutputOptions& opts,
                                   const std::map<std::string, std::string>* cryptoManifests = nullptr);

    /**
     * @brief Save a single 4-float RGBA buffer to PNG / TIFF / JPEG via OIIO.
     *
     * Dispatch is by file extension on `filepath` (.png / .tif / .tiff /
     * .jpg / .jpeg). The renderer always produces RGBA float; this writer
     * narrows to the destination format:
     *   - PNG  : 8 or 16 bit (per opts.bitDepth), RGBA if isCombined else RGB.
     *   - TIFF : 8/16/32 bit + ZIP/LZW/none compression, RGBA if isCombined else RGB.
     *   - JPEG : 8 bit RGB only; alpha always dropped; compression treated as quality 1-100.
     *
     * Y is flipped (Cycles bottom-up → image top-down). Returns false on
     * any OIIO open / write failure or unknown extension. The CyclesRender
     * Pass Manager uses this as the per-AOV save path when an output
     * filePath doesn't end in .exr.
     */
    static bool saveSingleImage(const std::string& filepath,
                                 const std::vector<float>& rgbaBuffer,
                                 int width, int height,
                                 bool isCombined,
                                 const ExrOutputOptions& opts);

    /**
     * @brief Quick smoke test — create and destroy a session.
     * Returns true if Cycles is functional.
     */
    static bool smokeTest();

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_CYCLESRENDERER_H
