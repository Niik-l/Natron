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

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <QtCore/QThread>
#include <QtCore/QCoreApplication>
#include "CyclesRender.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <thread>
#include <set>
#include <vector>

#include "CyclesRenderer.h"
#include "../PostFX/LensTrace.h"
#include <fstream>
#include <sstream>
#include "../Deep/DeepImage.h"
#include "../Deep/DeepUtils.h"
#include "../../KnobFile.h"
#include "CyclesRenderSettings.h"
#include "CyclesPassRender.h"

#include "../DotUtils.h"
#include "../Scene3D/CameraProvider.h"
#include "../Scene3D/MaterialProvider.h"
#include "../Scene3D/SceneGraph.h"
#include "../Scene3D/Scene3D.h"
#include "../Scene3D/Group3D.h"
#include "../../AppManager.h"
#include "../../AppInstance.h"
#include "../../Image.h"
#include "../../ImagePlaneDesc.h"
#include "../../KnobTypes.h"
#include "../../Node.h"
#include "../../ThreadPool.h"
#include "../../AbortableRenderInfo.h"
#include "../../NodeMetadata.h"
#include "../../Format.h"
#include "../../Project.h"
#include "../Scene3D/Light3D.h"
#include "../Scene3D/Material3D.h"
#include "../Scene3D/CyclesRenderPass.h"
#include "../Scene3D/Volume3D.h"
#include "../Scene3D/ReadVDB.h"
#include "../../KnobFile.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

NATRON_NAMESPACE_ENTER

struct CyclesRenderPrivate
{
    KnobIntWPtr samples;
    KnobChoiceWPtr device;
    KnobStringWPtr settingsInfo;
    bool deviceWarned = false;
    KnobIntWPtr maxBounces;
    KnobIntWPtr diffuseBounces;
    KnobIntWPtr glossyBounces;
    KnobIntWPtr transmissionBounces;
    KnobBoolWPtr denoise;
    KnobBoolWPtr deepOutput;
    KnobIntWPtr  deepMaxSamples;
    KnobIntWPtr  deepLayers;
    KnobFileWPtr deepExrPath;
    KnobButtonWPtr deepWriteBtn;
    KnobChoiceWPtr deepChannels;
    KnobDoubleWPtr deepMergeThreshold;
    KnobDoubleWPtr deepAlphaMergeThreshold;
    KnobChoiceWPtr deepCompression;
    KnobBoolWPtr previewMode; // half-res render, upscaled to full
    KnobDoubleWPtr dicingScale, previewDicingScale, offscreenDicingScale; // subdivision dicing

    // Explicit output size — does NOT come from upstream input format.
    // (Mirror of ScanlineRender's outputWidth/outputHeight. Required: without
    // these, getOutputFormat() inherits transitively from input 1 (geometry
    // chain), so attaching a texture Read to a Sphere3D silently dictated the
    // Cycles render canvas — the 2K Earth daymap bug.)
    KnobIntWPtr outputWidth, outputHeight;
    KnobButtonWPtr syncToProject; // copies project default format → width/height

    // Depth of Field (render-side params; F-Stop lives on Camera3D Lens tab)
    KnobBoolWPtr dofEnabled;
    KnobDoubleWPtr focusDistance;
    KnobBoolWPtr focusFromCamera;
    KnobIntWPtr bokehBlades;
    KnobDoubleWPtr bladeRotation;
    // Real lens traced in the Cycles camera (the same lenses as LensDefocus)
    KnobChoiceWPtr lensModel;
    KnobFileWPtr lensFile;
    KnobBoolWPtr lensColour;
    KnobDoubleWPtr lensVignetting;
    bool lensWarned = false;

    // Motion blur
    KnobBoolWPtr motionBlur;
    KnobDoubleWPtr shutterTime;
    KnobChoiceWPtr shutterPosition;

    // AOV enable knobs
    KnobBoolWPtr aovDiffDir, aovDiffInd, aovDiffCol, aovDiffuse, aovTrans;
    KnobBoolWPtr aovGlossDir, aovGlossInd, aovGlossCol, aovGlossy;
    KnobBoolWPtr aovEmission, aovEnv, aovAO;
    KnobBoolWPtr aovNormal, aovDepth, aovUV, aovMist;
    KnobBoolWPtr aovCryptoObject, aovCryptoMaterial, aovCryptoAsset, aovCryptoCustom;
    KnobIntWPtr cryptoLevels;
    std::map<std::string, std::string> cachedCryptoManifests;   // from the last render

    // Focus helper
    KnobChoiceWPtr focusObject;
    KnobButtonWPtr refreshFocusBtn;
    KnobButtonWPtr setFocusBtn;

    // EXR output
    KnobFileWPtr exrOutputPath;
    KnobButtonWPtr saveExrBtn;

    // Forces a metadata + cache refresh so a changed AOV pass set re-publishes
    // and re-renders without having to scrub the timeline.
    KnobButtonWPtr refreshPassesBtn;

    // Render cache (multi-pass)
    std::map<std::string, std::vector<float>> cachedPassBuffers;
    U64 cachedHash = 0;
    int cachedWidth = 0;
    int cachedHeight = 0;

    // Active render session (for cancel/reuse)
    std::unique_ptr<CyclesRenderer> activeRenderer;
};

CyclesRender::CyclesRender(NodePtr node)
    : EffectInstance(node)
    , _imp(new CyclesRenderPrivate())
{
    setSupportsRenderScaleMaybe(eSupportsNo);
}

CyclesRender::~CyclesRender()
{
}

std::string
CyclesRender::getPluginDescription() const
{
    return tr("Render a 3D scene with Blender's Cycles path tracer.\n\n"
              "Input 0 (bg): Optional background image (composited behind)\n"
              "Input 1 (obj/scn): 3D geometry (Sphere3D, Card3D, Cube3D, etc.)\n"
              "Input 2 (cam): Camera (Camera3D or ReadAlembicCamera)\n\n"
              "Produces a path-traced 2D image with global illumination,\n"
              "soft shadows, and PBR materials.").toStdString();
}

std::string
CyclesRender::getInputLabel(int inputNb) const
{
    switch (inputNb) {
        case 0: return "bg";
        case 1: return "obj/scn";
        case 2: return "cam";
        case 3: return "settings";
        case 4: return "holdout";
        default: return "";
    }
}

bool
CyclesRender::isInputOptional(int inputNb) const
{
    // Everything except the obj/scn input (1) is optional.
    return (inputNb != 1);
}

void
CyclesRender::addAcceptedComponents(int /*inputNb*/, std::list<ImagePlaneDesc>* comps)
{
    comps->push_back(ImagePlaneDesc::getRGBAComponents());
}

void
CyclesRender::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

bool
CyclesRender::isHostChannelSelectorSupported(bool*, bool*, bool*, bool*) const
{
    return false;
}

void
CyclesRender::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Settings"));
    {
        // what a connected CyclesRenderSettings sets (refreshSettingsInfo); hidden otherwise
        KnobStringPtr k = AppManager::createKnob<KnobString>(this, tr("Render Settings"));
        k->setName("settingsInfo"); k->setAsLabel();
        k->setEvaluateOnChange(false);
        k->setIsPersistent(false);
        k->setSecret(true);
        k->setHintToolTip(tr("A CyclesRenderSettings node is connected: these come from it, and this "
                             "node's own Samples / Device / Denoise, Integrator, Depth of Field and Motion Blur are hidden."));
        page->addKnob(k); _imp->settingsInfo = k;
    }

    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Samples"));
        k->setName("samples"); k->setDefaultValue(6);
        k->setMinimum(1); k->setMaximum(8192);
        k->setDisplayMinimum(1); k->setDisplayMaximum(4096);
        k->setHintToolTip(tr("Number of path tracing samples. Higher = less noise, slower."));
        page->addKnob(k); _imp->samples = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Device"));
        k->setName("device");
        std::vector<ChoiceOption> o;
        o.push_back(ChoiceOption("cpu", "CPU", "Render on the processor."));
        o.push_back(ChoiceOption("cuda", "GPU (CUDA)", "Render on an NVIDIA graphics card. Needs a Natron "
                                                       "built with CUDA and kernels for the card; if the GPU "
                                                       "can't render, the CPU is used with a warning."));
        k->populateChoices(o);
        k->setDefaultValue(0);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("Where Cycles renders. GPU (CUDA) is usually several times faster on an "
                             "NVIDIA card; the image is the same up to noise. Falls back to the CPU (with "
                             "a warning above the viewer) when there is no usable GPU."));
        page->addKnob(k); _imp->device = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Max Bounces"));
        k->setName("maxBounces"); k->setDefaultValue(8);
        k->setMinimum(0); k->setMaximum(128);
        k->setDisplayMinimum(0); k->setDisplayMaximum(25);
        k->setHintToolTip(tr("Maximum total light bounces (all types combined)."));
        page->addKnob(k); _imp->maxBounces = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Diffuse Bounces"));
        k->setName("diffuseBounces"); k->setDefaultValue(4);
        k->setMinimum(0); k->setMaximum(128);
        k->setDisplayMinimum(0); k->setDisplayMaximum(16);
        k->setHintToolTip(tr("Maximum number of diffuse reflection bounces (0 = diffuse off)."));
        page->addKnob(k); _imp->diffuseBounces = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Glossy Bounces"));
        k->setName("glossyBounces"); k->setDefaultValue(4);
        k->setMinimum(0); k->setMaximum(128);
        k->setDisplayMinimum(0); k->setDisplayMaximum(16);
        k->setHintToolTip(tr("Maximum number of glossy/specular reflection bounces (0 = glossy off)."));
        page->addKnob(k); _imp->glossyBounces = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Transmission Bounces"));
        k->setName("transmissionBounces"); k->setDefaultValue(8);
        k->setMinimum(0); k->setMaximum(128);
        k->setDisplayMinimum(0); k->setDisplayMaximum(16);
        k->setHintToolTip(tr("Maximum number of transmission/refraction bounces (glass, water)."));
        page->addKnob(k); _imp->transmissionBounces = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Denoise"));
        k->setName("denoise"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Apply OpenImageDenoise after rendering."));
        page->addKnob(k); _imp->denoise = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Preview (half res)"));
        k->setName("previewMode"); k->setDefaultValue(true);
        k->setHintToolTip(tr("Render at half resolution and upscale. Faster for interactive work."));
        page->addKnob(k); _imp->previewMode = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Dicing Scale"));
        k->setName("dicingScale"); k->setDefaultValue(1.0);
        k->setMinimum(0.01); k->setDisplayMinimum(0.1); k->setDisplayMaximum(8.0);
        k->setHintToolTip(tr("Multiplies the Dicing Rate of every mesh node with Subdivide on "
                             "(its Subdivision (Cycles) group). 1 = the nodes' own rates; "
                             "larger = coarser dicing everywhere. Used for full-resolution renders."));
        page->addKnob(k); _imp->dicingScale = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Preview Dicing Scale"));
        k->setName("previewDicingScale"); k->setDefaultValue(8.0);
        k->setMinimum(0.01); k->setDisplayMinimum(0.1); k->setDisplayMaximum(32.0);
        k->setHintToolTip(tr("Dicing Scale used while Preview (half res) is on, so interactive "
                             "renders do not tessellate at final quality. Blender's "
                             "viewport/render split."));
        page->addKnob(k); _imp->previewDicingScale = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Offscreen Dicing Scale"));
        k->setName("offscreenDicingScale"); k->setDefaultValue(4.0);
        k->setMinimum(1.0); k->setDisplayMinimum(1.0); k->setDisplayMaximum(16.0);
        k->setHintToolTip(tr("How much coarser subdivided geometry outside the frame is diced. "
                             "1 = same as on screen (needed when off-screen detail shows in "
                             "reflections or shadows), 4 = four times coarser."));
        page->addKnob(k); _imp->offscreenDicingScale = k;
    }

    // Output size — explicit knobs. Cycles no longer inherits resolution from
    // upstream input metadata (which used to leak texture-Read sizes through
    // the geometry chain). Set these to match your plate, or drop a Reformat
    // upstream and match here.
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Width"));
        k->setName("outputWidth"); k->setDefaultValue(1920);
        k->setMinimum(1); k->setDisplayMinimum(320); k->setDisplayMaximum(4096);
        k->setHintToolTip(tr("Render output width in pixels. Independent of upstream input format."));
        page->addKnob(k); _imp->outputWidth = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Height"));
        k->setName("outputHeight"); k->setDefaultValue(1080);
        k->setMinimum(1); k->setDisplayMinimum(240); k->setDisplayMaximum(4096);
        k->setHintToolTip(tr("Render output height in pixels. Independent of upstream input format."));
        page->addKnob(k); _imp->outputHeight = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Sync to Project"));
        k->setName("syncToProject");
        k->setHintToolTip(tr("Copy the current project default format's width and "
                             "height into the Width/Height knobs above."));
        page->addKnob(k); _imp->syncToProject = k;
    }

    // AOV Passes page
    KnobPagePtr aovPage = AppManager::createKnob<KnobPage>(this, tr("AOV Passes"));
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Refresh Passes"));
        k->setName("refreshPasses");
        k->setHintToolTip(tr("Re-publish the output planes and force a re-render. Use this if "
                             "the viewer / downstream doesn't pick up newly toggled AOV passes "
                             "without scrubbing the timeline."));
        aovPage->addKnob(k); _imp->refreshPassesBtn = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Diffuse Direct")); k->setName("aovDiffDir"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovDiffDir = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Diffuse Indirect")); k->setName("aovDiffInd"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovDiffInd = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Diffuse Color")); k->setName("aovDiffCol"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovDiffCol = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Diffuse")); k->setName("aovDiffuse"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Combined diffuse contribution as it appears in the beauty: (Diffuse Direct + "
                             "Diffuse Indirect) \xc3\x97 Diffuse Color. Synthesized from the sub-passes."));
        aovPage->addKnob(k); _imp->aovDiffuse = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Glossy Direct")); k->setName("aovGlossDir"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovGlossDir = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Glossy Indirect")); k->setName("aovGlossInd"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovGlossInd = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Glossy Color")); k->setName("aovGlossCol"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovGlossCol = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Glossy")); k->setName("aovGlossy"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Combined glossy contribution as it appears in the beauty: (Glossy Direct + "
                             "Glossy Indirect) \xc3\x97 Glossy Color. Synthesized from the sub-passes, so it's "
                             "directly viewable without rebuilding it in comp."));
        aovPage->addKnob(k); _imp->aovGlossy = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Transmission")); k->setName("aovTrans"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Combined transmission contribution as it appears in the beauty: (Transmission "
                             "Direct + Transmission Indirect) \xc3\x97 Transmission Color. Synthesized from the "
                             "sub-passes (glass / refraction)."));
        aovPage->addKnob(k); _imp->aovTrans = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Emission")); k->setName("aovEmission"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovEmission = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Environment")); k->setName("aovEnv"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovEnv = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Ambient Occlusion")); k->setName("aovAO"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovAO = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Normal")); k->setName("aovNormal"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovNormal = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Depth")); k->setName("aovDepth"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovDepth = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("UV")); k->setName("aovUV"); k->setDefaultValue(false);
        aovPage->addKnob(k); _imp->aovUV = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Mist"));
        k->setName("aovMist"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Distance-attenuated mist factor [0,1]. "
            "Uses Cycles' default Film mist range; expose Mist Start / Depth / "
            "Falloff knobs later if tuning is needed."));
        aovPage->addKnob(k); _imp->aovMist = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Cryptomatte Object"));
        k->setName("aovCryptoObject"); k->setDefaultValue(false);
        k->setHintToolTip(tr("CryptoObject00.. planes: ID mattes per 3D node (archive parts by node/entry path). "
                             "Decode with the Cryptomatte node, which also lists the names."));
        aovPage->addKnob(k); _imp->aovCryptoObject = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Cryptomatte Material"));
        k->setName("aovCryptoMaterial"); k->setDefaultValue(false);
        k->setHintToolTip(tr("CryptoMaterial00.. planes: ID mattes per material (Material3D node name, "
                             "the geo node's own material, file_material, default_surface, volume...)."));
        aovPage->addKnob(k); _imp->aovCryptoMaterial = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Cryptomatte Asset"));
        k->setName("aovCryptoAsset"); k->setDefaultValue(false);
        k->setHintToolTip(tr("CryptoAsset00.. planes: ID mattes per asset. Each 3D node's Crypto Asset knob, "
                             "else inherited from the nearest Group3D that sets one, else the top-most group's "
                             "name, else the node itself (Blender's rule)."));
        aovPage->addKnob(k); _imp->aovCryptoAsset = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Cryptomatte Custom"));
        k->setName("aovCryptoCustom"); k->setDefaultValue(false);
        k->setHintToolTip(tr("CryptoCustom00.. planes: ID mattes by the free Crypto Custom tag on each 3D node "
                             "(inherited from groups; untagged objects are \"default\")."));
        aovPage->addKnob(k); _imp->aovCryptoCustom = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Cryptomatte Levels"));
        k->setName("cryptoLevels"); k->setDefaultValue(6);
        k->setMinimum(2); k->setMaximum(16);
        k->setDisplayMinimum(2); k->setDisplayMaximum(16);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("How many objects a pixel can keep per Cryptomatte layer (ID/coverage pairs). "
                             "Two per RGBA plane: 6 levels = 3 planes, the usual choice."));
        aovPage->addKnob(k); _imp->cryptoLevels = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Deep"));
        k->setName("deepOutput"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Accumulate per-pixel deep samples during the render "
                             "(surfaces at primary hits, volumes per ray segment) and "
                             "publish them as a deep image — connect this node to any "
                             "Deep node (DeepMerge, DeepRecolor, DeepFlatten, DeepWrite...). "
                             "Costs kernel time and memory (width x height x Max Samples). "
                             "Save to disk from the Output tab (Write Deep EXR)."));
        aovPage->addKnob(k); _imp->deepOutput = k;
    }

    // --- Depth of Field tab ---
    KnobPagePtr dofPage = AppManager::createKnob<KnobPage>(this, tr("Depth of Field"));
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Enable DOF"));
        k->setName("dofEnabled"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Enable depth of field. F-Stop is set on Camera3D's Lens tab."));
        dofPage->addKnob(k); _imp->dofEnabled = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Focus Distance"));
        k->setName("focusDistance"); k->setDefaultValue(10.0);
        k->setMinimum(0.001); k->setDisplayMinimum(0.1); k->setDisplayMaximum(1000.0);
        k->setHintToolTip(tr("Distance from the camera where objects are in perfect focus (world units)."));
        k->setAnimationEnabled(true);
        dofPage->addKnob(k); _imp->focusDistance = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Focus From Camera"));
        k->setName("focusFromCamera"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Use the connected camera's Focus Distance (Camera3D Lens tab, or an Alembic "
                             "camera's) instead of the one here, so the camera drives this render and "
                             "LensDefocus (Focus = Camera) alike. Set Focus then sets the camera's knob."));
        dofPage->addKnob(k); _imp->focusFromCamera = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Bokeh Blades"));
        k->setName("bokehBlades"); k->setDefaultValue(0);
        k->setMinimum(0); k->setDisplayMinimum(0); k->setDisplayMaximum(16);
        k->setHintToolTip(tr("Number of aperture blades. 0 = circular bokeh, 3+ = polygonal bokeh."));
        dofPage->addKnob(k); _imp->bokehBlades = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Blade Rotation"));
        k->setName("bladeRotation"); k->setDefaultValue(0.0);
        k->setDisplayMinimum(0.0); k->setDisplayMaximum(360.0);
        k->setHintToolTip(tr("Rotation of the aperture blades in degrees."));
        k->setAnimationEnabled(true);
        dofPage->addKnob(k); _imp->bladeRotation = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Lens"));
        k->setName("cyclesLens");
        std::vector<ChoiceOption> o;
        o.push_back(ChoiceOption("thin", "Thin Lens", "An ideal lens: a disc (or blade polygon) of the "
                                                     "camera's F-Stop, everything else pinhole."));
        for (const std::string& id : defocus::builtinLensIds()) {
            defocus::LensPrescription lp;
            defocus::builtinLens(id, &lp);
            o.push_back(ChoiceOption(id, lp.name, lp.source));
        }
        o.push_back(ChoiceOption("file", "From File", "A lens prescription file (pbrt / Kolb .dat format)."));
        k->populateChoices(o);
        k->setDefaultValue(0);
        k->setHintToolTip(tr("Thin Lens, or a real lens design: every camera ray is traced through its "
                             "glass, so the bokeh (cat's eye at the frame edges, aberrations), distortion, "
                             "focus breathing and vignetting come from the lens, with true occlusion. The "
                             "same lenses as LensDefocus. Scaled to the camera's focal length; F-Stop from "
                             "Camera3D (clamped to the widest the design allows); focused at Focus "
                             "Distance from the entrance pupil. Needs Enable DOF."));
        dofPage->addKnob(k); _imp->lensModel = k;
    }
    {
        KnobFilePtr k = AppManager::createKnob<KnobFile>(this, tr("Lens File"));
        k->setName("cyclesLensFile");
        k->setHintToolTip(tr("Lens prescription, one surface per line from the front: radius, thickness, "
                             "index, clear diameter (mm), optional Abbe number; radius 0 with index 0 = the "
                             "aperture stop."));
        k->setSecret(true);
        dofPage->addKnob(k); _imp->lensFile = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Lens Colour"));
        k->setName("cyclesLensColour");
        k->setDefaultValue(false);
        k->setHintToolTip(tr("Trace red, green and blue through the glass separately: axial and lateral "
                             "chromatic aberration. Needs more samples (each sample carries one channel)."));
        k->setSecret(true);
        dofPage->addKnob(k); _imp->lensColour = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Lens Vignetting"));
        k->setName("cyclesLensVignetting");
        k->setDefaultValue(1.0);
        k->setMinimum(0.0); k->setMaximum(1.0);
        k->setHintToolTip(tr("1 = the lens's natural vignetting (the light that gets through, falling off "
                             "towards the corners); 0 = even light across the frame (the bokeh shapes stay)."));
        k->setSecret(true);
        dofPage->addKnob(k); _imp->lensVignetting = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Focus Object"));
        k->setName("focusObject");
        k->setHintToolTip(tr("Select a scene object. Click 'Set Focus' to set Focus Distance to this object."));
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("(none)", "", "No object selected"));
        k->populateChoices(entries);
        k->setDefaultValue(0);
        dofPage->addKnob(k); _imp->focusObject = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Refresh Objects"));
        k->setName("refreshFocusObjects");
        k->setHintToolTip(tr("Re-scan the connected Scene for objects."));
        dofPage->addKnob(k); _imp->refreshFocusBtn = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Set Focus"));
        k->setName("setFocus");
        k->setHintToolTip(tr("Compute the distance from the camera to the selected object and set Focus Distance."));
        dofPage->addKnob(k); _imp->setFocusBtn = k;
    }

    // --- Motion Blur tab ---
    KnobPagePtr mbPage = AppManager::createKnob<KnobPage>(this, tr("Motion Blur"));
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Enable Motion Blur"));
        k->setName("motionBlur"); k->setDefaultValue(false);
        k->setHintToolTip(tr("Enable motion blur. Animated objects and particles will blur based on shutter time."));
        mbPage->addKnob(k); _imp->motionBlur = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Shutter Time"));
        k->setName("shutterTime"); k->setDefaultValue(0.5);
        k->setMinimum(0.0); k->setDisplayMinimum(0.0); k->setDisplayMaximum(2.0);
        k->setHintToolTip(tr("Shutter duration in frames. 0.5 = half frame of blur (common). 1.0 = full frame."));
        k->setAnimationEnabled(true);
        mbPage->addKnob(k); _imp->shutterTime = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Shutter Position"));
        k->setName("shutterPosition");
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("Start", "", "Shutter opens at current frame"));
        entries.push_back(ChoiceOption("Center", "", "Shutter centered on current frame (most common)"));
        entries.push_back(ChoiceOption("End", "", "Shutter closes at current frame"));
        k->populateChoices(entries);
        k->setDefaultValue(1);
        mbPage->addKnob(k); _imp->shutterPosition = k;
    }

    KnobPagePtr outPage = AppManager::createKnob<KnobPage>(this, tr("Output"));
    {
        KnobFilePtr k = AppManager::createKnob<KnobFile>(this, tr("EXR Output Path"));
        k->setName("exrOutputPath");
        k->setHintToolTip(tr("Path to save multi-layer EXR with all enabled AOV passes."));
        k->setDefaultValue("");
        outPage->addKnob(k); _imp->exrOutputPath = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Save Multi-Layer EXR"));
        k->setName("saveExr");
        k->setHintToolTip(tr("Render and save all enabled passes to a multi-layer EXR file."));
        outPage->addKnob(k); _imp->saveExrBtn = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Deep Max Samples"));
        k->setName("deepMaxSamples"); k->setDefaultValue(8);
        k->setMinimum(1); k->setDisplayMinimum(1); k->setDisplayMaximum(64);
        k->setHintToolTip(tr("Distinct depths kept per pixel (a surface, or a volume segment, each). Camera paths "
                             "hitting the same depth (within Deep Merge Threshold) add into one sample "
                             "while rendering, and when a pixel is full the extra paths join the nearest "
                             "depth, so nothing is lost; 8 holds most shots exactly. Memory is reserved "
                             "for this many per pixel (32 bytes each: 1920x1080 at 8 = 0.5 GB, on the GPU "
                             "too); raise it for dense volumes or many overlapping surfaces."));
        outPage->addKnob(k); _imp->deepMaxSamples = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Deep Layers"));
        k->setName("deepLayers"); k->setDefaultValue(1);
        k->setMinimum(1); k->setMaximum(8); k->setDisplayMinimum(1); k->setDisplayMaximum(4);
        k->setHintToolTip(tr("Hidden layers in the deep output. 1 = what the camera sees (a camera ray "
                             "stops at the first opaque surface). 2 or more render again with camera "
                             "rays passing through the first, second ... object along them, so the deep "
                             "image also holds the surfaces hidden behind the foreground, lit and shadowed "
                             "as in the scene: DeepDefocus / LensDefocus then show them through a blurred "
                             "foreground instead of guessing. Each layer costs about one more render."));
        outPage->addKnob(k); _imp->deepLayers = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Deep Channels"));
        k->setName("deepChannels");
        k->setHintToolTip(tr("RGBA: full recolored deep (R,G,B,A,Z,ZBack). "
                             "Alpha + Depth: DCM-style A/Z/ZBack only — smaller files, "
                             "recolor in comp with DeepRecolor (the Karma-DCM workflow)."));
        {
            std::vector<ChoiceOption> opts;
            opts.push_back(ChoiceOption("RGBA", "", "Full recolored deep samples"));
            opts.push_back(ChoiceOption("Alpha + Depth (DCM)", "", "A/Z/ZBack only, recolor in comp"));
            k->populateChoices(opts);
        }
        k->setDefaultValue(0);
        outPage->addKnob(k); _imp->deepChannels = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Deep Merge Threshold"));
        k->setName("deepMergeThreshold"); k->setDefaultValue(0.001);
        k->setMinimum(0.0); k->setDisplayMinimum(0.0); k->setDisplayMaximum(1.0);
        k->setHintToolTip(tr("Depth tolerance for merging nearby deep samples (sample "
                             "compression). Larger = fewer samples, smaller files, less "
                             "depth precision. 0 keeps every sample."));
        outPage->addKnob(k); _imp->deepMergeThreshold = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Deep Alpha Merge Threshold"));
        k->setName("deepAlphaMergeThreshold"); k->setDefaultValue(0.01);
        k->setMinimum(0.0); k->setDisplayMinimum(0.0); k->setDisplayMaximum(1.0);
        k->setHintToolTip(tr("Alpha tolerance for merging nearby deep samples. Larger = "
                             "fewer samples at soft edges/volumes."));
        outPage->addKnob(k); _imp->deepAlphaMergeThreshold = k;
    }
    {
        KnobFilePtr k = AppManager::createKnob<KnobFile>(this, tr("Deep EXR Path"));
        k->setName("deepExrPath");
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("Output path for Write Deep EXR (e.g. D:/renders/beauty_deep.exr)."));
        outPage->addKnob(k); _imp->deepExrPath = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Write Deep EXR"));
        k->setName("deepWriteExr");
        k->setHintToolTip(tr("Write the last render's deep samples to the Deep EXR Path. "
                             "Enable Deep Output (AOV Passes tab) and render once first."));
        outPage->addKnob(k); _imp->deepWriteBtn = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Deep Compression"));
        k->setName("deepCompression");
        k->setHintToolTip(tr("EXR compression for Write Deep EXR. Deep EXR supports "
                             "Zips (default, best), RLE, or None."));
        {
            std::vector<ChoiceOption> opts;
            opts.push_back(ChoiceOption("Zips", "", "zip per scanline (recommended)"));
            opts.push_back(ChoiceOption("RLE", "", "run-length encoding"));
            opts.push_back(ChoiceOption("None", "", "uncompressed"));
            k->populateChoices(opts);
        }
        k->setDefaultValue(0);
        outPage->addKnob(k); _imp->deepCompression = k;
    }

    {
        // Hidden knob that is always animated — forces Natron's cache to
        // include time in the ImageKey so render() is called every frame.
        // Without this, the cache ignores time for "non-animated" nodes
        // and serves stale renders when upstream lights/geo are keyframed.
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("frameTag"));
        k->setName("frameTag");
        k->setSecret(true);
        k->setAnimationEnabled(true);
        k->setValueAtTime(0.0, 0, ViewSpec::all(), 0);  // time=0, value=0
        k->setValueAtTime(1.0, 1, ViewSpec::all(), 0);  // time=1, value=1
        page->addKnob(k);
    }
}

StatusEnum
CyclesRender::getPreferredMetadata(NodeMetadata& metadata)
{
    // A 3D renderer always depends on the current frame — upstream geometry,
    // lights, and cameras may be animated.  Force the cache to include time
    // in the ImageKey so every frame triggers a fresh render().
    metadata.setIsFrameVarying(true);

    // Publish the explicit knob-driven output format. Without this override,
    // EffectInstance falls back to the first-optional-input format, which
    // transitively walks through the geometry chain and picks up texture-Read
    // dimensions — making any image plugged into a Sphere3D/Cube3D etc.
    // silently determine the Cycles render canvas.
    int w = _imp->outputWidth.lock()->getValue();
    int h = _imp->outputHeight.lock()->getValue();
    RectI fmt;
    fmt.x1 = 0; fmt.y1 = 0;
    fmt.x2 = std::max(1, w);
    fmt.y2 = std::max(1, h);
    metadata.setOutputFormat(fmt);

    return eStatusOK;
}

// Helper: collect enabled AOV pass names from knobs
static std::vector<std::string>
getEnabledPasses(const CyclesRenderPrivate* imp)
{
    std::vector<std::string> passes;
    passes.push_back("Combined"); // always

    auto check = [&](const KnobBoolWPtr& knob, const char* name) {
        KnobBoolPtr k = knob.lock();
        bool valid = (k != nullptr);
        bool val = valid ? k->getValue() : false;
        if (valid && val) passes.push_back(name);
    };
    check(imp->aovDiffDir,  "DiffDir");
    check(imp->aovDiffInd,  "DiffInd");
    check(imp->aovDiffCol,  "DiffCol");
    check(imp->aovDiffuse,  "Diffuse");
    check(imp->aovGlossDir, "GlossDir");
    check(imp->aovGlossInd, "GlossInd");
    check(imp->aovGlossCol, "GlossCol");
    check(imp->aovGlossy,   "Glossy");
    check(imp->aovTrans,    "Transmission");
    check(imp->aovEmission, "Emit");
    check(imp->aovEnv,      "Env");
    check(imp->aovAO,       "AO");
    check(imp->aovNormal,   "Normal");
    check(imp->aovDepth,    "Depth");
    check(imp->aovUV,       "UV");
    check(imp->aovMist,     "Mist");
    check(imp->aovCryptoObject,   "CryptoObject");
    check(imp->aovCryptoMaterial, "CryptoMaterial");
    check(imp->aovCryptoAsset,    "CryptoAsset");
    check(imp->aovCryptoCustom,   "CryptoCustom");
    return passes;
}

static int
getCryptoLevels(const CyclesRenderPrivate* imp)
{
    KnobIntPtr k = imp->cryptoLevels.lock();
    return k ? k->getValue() : 6;
}

// Helper: map pass name to an ImagePlaneDesc
static ImagePlaneDesc
passNameToPlane(const std::string& name)
{
    if (name == "Combined") return ImagePlaneDesc::getRGBAComponents();

    // 3-channel RGB passes
    static const char* rgb3[] = {"R", "G", "B"};
    if (name == "DiffDir")  return ImagePlaneDesc("DiffuseDirect",  "Diffuse Direct",  "", rgb3, 3);
    if (name == "DiffInd")  return ImagePlaneDesc("DiffuseIndirect","Diffuse Indirect", "", rgb3, 3);
    if (name == "DiffCol")  return ImagePlaneDesc("DiffuseColor",   "Diffuse Color",   "", rgb3, 3);
    if (name == "Diffuse")  return ImagePlaneDesc("Diffuse",        "Diffuse",         "", rgb3, 3);
    if (name == "GlossDir") return ImagePlaneDesc("GlossyDirect",   "Glossy Direct",   "", rgb3, 3);
    if (name == "GlossInd") return ImagePlaneDesc("GlossyIndirect", "Glossy Indirect",  "", rgb3, 3);
    if (name == "GlossCol") return ImagePlaneDesc("GlossyColor",    "Glossy Color",    "", rgb3, 3);
    if (name == "Glossy")   return ImagePlaneDesc("Glossy",         "Glossy",          "", rgb3, 3);
    if (name == "Transmission") return ImagePlaneDesc("Transmission", "Transmission",  "", rgb3, 3);
    if (name == "Emit")     return ImagePlaneDesc("Emission",       "Emission",        "", rgb3, 3);
    if (name == "Env")      return ImagePlaneDesc("Environment",    "Environment",     "", rgb3, 3);
    if (name == "Normal")   return ImagePlaneDesc("Normal",         "Normal",          "", rgb3, 3);
    if (name == "UV")       return ImagePlaneDesc("UV",             "UV",              "", rgb3, 3);

    // Single-value passes broadcast to 3-channel R/G/B so Natron's viewer
    // displays them as grayscale directly. (1-channel "A" planes render
    // black in the viewer's default RGB mode — display trap not data loss.)
    if (name == "AO")       return ImagePlaneDesc("AO",    "Ambient Occlusion", "", rgb3, 3);
    if (name == "Depth")    return ImagePlaneDesc("Depth", "Depth",             "", rgb3, 3);
    if (name == "Mist")     return ImagePlaneDesc("Mist",  "Mist",              "", rgb3, 3);

    // Light group passes (Combined_<name>)
    if (name.substr(0, 9) == "Combined_") {
        std::string grpName = name.substr(9);
        return ImagePlaneDesc("LightGroup_" + grpName, "LightGroup " + grpName, "", rgb3, 3);
    }

    // Cryptomatte layers (CryptoObject00, CryptoMaterial01 ...): raw ID/coverage pairs, 4 channels.
    if (name.size() > 6 && name.compare(0, 6, "Crypto") == 0) {
        static const char* rgba4[] = {"R", "G", "B", "A"};
        return ImagePlaneDesc(name, name, "", rgba4, 4);
    }

    return ImagePlaneDesc::getRGBAComponents();
}

void
CyclesRender::getComponentsNeededAndProduced(double /*time*/, ViewIdx /*view*/,
                                              EffectInstance::ComponentsNeededMap* comps,
                                              double* passThroughTime, int* passThroughView,
                                              int* passThroughInput)
{
    // Declare output planes for all enabled AOVs
    std::list<ImagePlaneDesc> produced;
    std::vector<std::string> passes = CyclesRenderer::expandCryptomattePassNames(getEnabledPasses(_imp.get()),
                                                                                  getCryptoLevels(_imp.get()));
    for (const std::string& p : passes) {
        produced.push_back(passNameToPlane(p));
    }
    printf("[CyclesRender] getComponentsNeededAndProduced: declaring %d planes\n", (int)produced.size());
    for (const auto& pl : produced) {
        printf("[CyclesRender]   plane: id='%s' nComps=%d\n", pl.getPlaneID().c_str(), pl.getNumComponents());
    }

    // Scan scene for light groups so they appear as output planes
    {
        AppInstancePtr app = getApp();
        if (app) {
            ProjectPtr project = app->getProject();
            if (project) {
                NodesList allNodes;
                project->getNodes_recursive(allNodes, true);
                std::set<std::string> groups;
                for (const NodePtr& n : allNodes) {
                    if (!n || !n->isActivated()) continue;
                    Light3D* light = dynamic_cast<Light3D*>(n->getEffectInstance().get());
                    if (!light) continue;
                    std::string grp = light->getLightGroup();
                    if (!grp.empty()) groups.insert(grp);
                }
                for (const std::string& g : groups) {
                    produced.push_back(passNameToPlane("Combined_" + g));
                }
            }
        }
    }

    (*comps)[-1] = produced;

    // Pass through background input for non-rendered planes
    *passThroughTime = 0;
    *passThroughView = 0;
    *passThroughInput = 0;
}

StatusEnum
CyclesRender::getRegionOfDefinition(U64 /*hash*/, double /*time*/, const RenderScale& /*scale*/,
                                    ViewIdx /*view*/, RectD* rod)
{
    // RoD from explicit knobs — NOT from upstream input format (see knob comment).
    int w = _imp->outputWidth.lock()->getValue();
    int h = _imp->outputHeight.lock()->getValue();
    rod->x1 = 0;
    rod->y1 = 0;
    rod->x2 = std::max(1, w);
    rod->y2 = std::max(1, h);
    return eStatusOK;
}

StatusEnum
CyclesRender::render(const RenderActionArgs& args)
{
    // One render at a time per node instance (see _renderMutex in the header):
    // concurrent calls queue here instead of racing the renderer lifecycle.
    // Held for the whole body, including the cache publish.
    std::lock_guard<std::mutex> renderLock(_renderMutex);
    assert(!args.outputPlanes.empty());
    printf("[CyclesRender] render() called with %d output planes:\n", (int)args.outputPlanes.size());
    for (const auto& pp : args.outputPlanes) {
        printf("[CyclesRender]   plane: id='%s' label='%s' nComps=%d\n",
               pp.first.getPlaneID().c_str(), pp.first.getPlaneLabel().c_str(),
               pp.first.getNumComponents());
    }
    ImagePtr outImg = args.outputPlanes.front().second;
    if (!outImg) return eStatusFailed;

    // Resolution from explicit knobs. Earlier versions used getOutputFormat()
    // which transitively inherited from input 1's geometry chain — meaning a
    // 2K texture on a Sphere3D dictated the render canvas. Fixed by the knobs.
    int outW = _imp->outputWidth.lock()->getValue();
    int outH = _imp->outputHeight.lock()->getValue();
    if (outW <= 0) outW = 1920;
    if (outH <= 0) outH = 1080;

    // Preview: render at half res, upscale to full RoD for display
    bool isPreview = false;
    {
        KnobBoolPtr pk = _imp->previewMode.lock();
        if (pk) isPreview = pk->getValue();
    }
    // --- Settings provider (input 3, optional) ---
    // When connected, all Render / Integrator / DOF / Motion Blur values are
    // pulled from the provider; local knobs are ignored (and hidden via
    // onInputChanged). The local-knob branches below remain so disconnecting
    // the Settings input falls cleanly back to standalone behavior.
    const CyclesRenderSettings* settings = nullptr;
    {
        EffectInstancePtr settingsEffect = skipDots(getInput(3));
        if (settingsEffect) {
            settings = dynamic_cast<const CyclesRenderSettings*>(settingsEffect.get());
        }
    }

    int renderW = isPreview ? std::max(64, outW / 2) : outW;
    int renderH = isPreview ? std::max(64, outH / 2) : outH;
    int renderSamples = settings
        ? settings->getSamples(args.time)
        : _imp->samples.lock()->getValue();

    // --- Get camera from input 2 (through any Dots) ---
    EffectInstancePtr camEffect = skipDots(getInput(2));
    CameraProvider* cam = camEffect ? dynamic_cast<CameraProvider*>(camEffect.get()) : NULL;

    double camTX = 0, camTY = 2, camTZ = -8;
    double camRX = 0, camRY = 0, camRZ = 0;
    double camFL = 50.0, camHA = 24.576, camVA = 18.672;

    if (cam) {
        cam->getCameraPosition(args.time, camTX, camTY, camTZ, camRX, camRY, camRZ);
        camFL = cam->getCameraFocalLength(args.time);
        camHA = cam->getCameraHAperture(args.time);
        camVA = cam->getCameraVAperture(args.time);
    }

    // --- DOF params (Enable/Focus/Bokeh from Settings or local knobs;
    //     F-Stop always from Camera3D since it's a lens property) ---
    CyclesRenderer::DOFParams dofParams;
    {
        bool dofOn = settings
            ? settings->getDOFEnabled(args.time)
            : (_imp->dofEnabled.lock() && _imp->dofEnabled.lock()->getValue());
        if (dofOn) {
            dofParams.enabled = true;
            double fstop = cam ? cam->getCameraFStop(args.time) : 2.8;
            if (fstop < 0.1) fstop = 0.1;
            dofParams.apertureSize = (float)(camFL / (2.0 * fstop) / 1000.0); // mm to meters
            double focusDist = settings
                ? settings->getFocusDistance(args.time)
                : _imp->focusDistance.lock()->getValueAtTime(args.time);
            if (cam && _imp->focusFromCamera.lock() && _imp->focusFromCamera.lock()->getValue()) {
                focusDist = std::max(0.001, cam->getCameraFocusDistance(args.time));
            }
            int blades = settings
                ? settings->getBokehBlades(args.time)
                : (_imp->bokehBlades.lock() ? _imp->bokehBlades.lock()->getValue() : 0);
            double rotDeg = settings
                ? settings->getBladeRotation(args.time)
                : _imp->bladeRotation.lock()->getValueAtTime(args.time);
            dofParams.focusDistance = (float)focusDist;
            dofParams.blades        = blades;
            dofParams.bladeRotation = (float)(rotDeg * M_PI / 180.0);
            // Real lens
            const std::string lensId = _imp->lensModel.lock() ? _imp->lensModel.lock()->getActiveEntry().id
                                                               : std::string();
            if (!lensId.empty() && lensId != "thin") {
                defocus::LensPrescription lp;
                bool lensOk = false;
                if (lensId == "file") {
                    std::string path = _imp->lensFile.lock()->getValue();
                    if (getApp() && getApp()->getProject()) {
                        getApp()->getProject()->canonicalizePath(path);
                    }
                    std::ifstream f(path.c_str());
                    if (f) {
                        std::ostringstream text;
                        text << f.rdbuf();
                        std::string err;
                        lensOk = defocus::parseLensFile(text.str(), &lp, &err);
                    }
                } else {
                    lensOk = defocus::builtinLens(lensId, &lp);
                }
                if (lensOk) {
                    for (const defocus::LensSurface& s : lp.surfaces) {
                        dofParams.lensSurfaces.push_back(s.stop ? 0.f : (float)s.radius);
                        dofParams.lensSurfaces.push_back((float)s.thickness);
                        dofParams.lensSurfaces.push_back(s.stop ? 0.f : (float)s.ior);
                        dofParams.lensSurfaces.push_back((float)(2. * s.semiAperture));
                        dofParams.lensSurfaces.push_back((float)s.abbe);
                    }
                    dofParams.lensFocalLength = (float)camFL;
                    dofParams.lensFStop = (float)fstop;
                    dofParams.lensChromatic = _imp->lensColour.lock()->getValue();
                    dofParams.lensVignetting = (float)_imp->lensVignetting.lock()->getValueAtTime(args.time);
                }
            }
        }
    }

    // --- Motion Blur params ---
    CyclesRenderer::MotionBlurParams mbParams;
    {
        bool mbOn = settings
            ? settings->getMotionBlurEnabled(args.time)
            : (_imp->motionBlur.lock() && _imp->motionBlur.lock()->getValue());
        if (mbOn) {
            mbParams.enabled = true;
            mbParams.shutterTime = (float)(settings
                ? settings->getShutterTime(args.time)
                : _imp->shutterTime.lock()->getValueAtTime(args.time));
            mbParams.shutterPosition = settings
                ? settings->getShutterPosition(args.time)
                : (_imp->shutterPosition.lock() ? _imp->shutterPosition.lock()->getValue() : 1);
        }
    }

    // --- Integrator params (Settings node wins; else local knobs).
    //     Resolved up here so the hash block below can fold them into the
    //     cache key — previously they were resolved inside the cache-miss
    //     branch and so changing maxBounces / diffuseBounces / glossyBounces
    //     / transmissionBounces silently failed to invalidate the cache. ---
    CyclesRenderer::IntegratorParams integParams;
    if (settings) {
        integParams.maxBounces          = settings->getMaxBounces(args.time);
        integParams.diffuseBounces      = settings->getDiffuseBounces(args.time);
        integParams.glossyBounces       = settings->getGlossyBounces(args.time);
        integParams.transmissionBounces = settings->getTransmissionBounces(args.time);
    } else {
        KnobIntPtr k;
        k = _imp->maxBounces.lock();           if (k) integParams.maxBounces          = k->getValue();
        k = _imp->diffuseBounces.lock();       if (k) integParams.diffuseBounces      = k->getValue();
        k = _imp->glossyBounces.lock();        if (k) integParams.glossyBounces       = k->getValue();
        k = _imp->transmissionBounces.lock();  if (k) integParams.transmissionBounces = k->getValue();
    }

    // Collect enabled passes early (needed for hash).
    std::vector<std::string> requestedPasses = getEnabledPasses(_imp.get());

    // --- Build the CyclesPassRequest and hand it to the shared helper
    //     for scene graph + Material3D bake + camera resolve. The helper
    //     also re-walks input 1 / input 2 internally; the local camera
    //     resolution above runs in parallel so the apertureSize calc has
    //     access to a CameraProvider* before this prepare call. ---
    CyclesPassRequest req;
    req.time            = args.time;
    req.view            = ViewIdx(0);
    req.width           = renderW;
    req.height          = renderH;
    req.samples         = renderSamples;
    req.requestedPasses = requestedPasses;
    req.cryptomatteLevels  = getCryptoLevels(_imp.get());
    req.outCryptoManifests = &_imp->cachedCryptoManifests;
    req.transparentBg   = false;
    // Denoise: CyclesRenderSettings (when connected) wins over the local knob,
    // mirroring how samples are resolved above.
    req.denoise         = settings ? settings->getDenoise(args.time)
                                    : (_imp->denoise.lock() && _imp->denoise.lock()->getValue());
    // Device: CyclesRenderSettings (when connected) wins, like Samples / Denoise.
    req.useGpu          = settings ? settings->getUseGpu(args.time)
                                   : (_imp->device.lock() && _imp->device.lock()->getValue() == 1);
    if (dofParams.enabled) req.dof = &dofParams;
    if (mbParams.enabled)  req.mb  = &mbParams;
    req.integrator = &integParams;
    // Subdivision dicing: per-node Dicing Rate x this scale. Preview renders
    // use the coarser preview scale.
    {
        KnobDoublePtr ds = _imp->dicingScale.lock();
        KnobDoublePtr ps = _imp->previewDicingScale.lock();
        KnobDoublePtr os = _imp->offscreenDicingScale.lock();
        const double scale = isPreview ? (ps ? ps->getValue() : 8.0) : (ds ? ds->getValue() : 1.0);
        req.subdivision.dicingScale    = (float)std::max(0.01, scale);
        req.subdivision.offscreenScale = (float)std::max(1.0, os ? os->getValue() : 4.0);
    }

    // Deep output (kernel deep samples -> published DeepImage, see below)
    const bool deepEnabled = _imp->deepOutput.lock() && _imp->deepOutput.lock()->getValue();
    const int  deepMaxSamplesVal = _imp->deepMaxSamples.lock()
                                   ? std::max(1, _imp->deepMaxSamples.lock()->getValue()) : 8;
    const bool deepAlphaOnly = _imp->deepChannels.lock()
                               && _imp->deepChannels.lock()->getValue() == 1;
    const float deepMergeVal = _imp->deepMergeThreshold.lock()
                               ? (float)_imp->deepMergeThreshold.lock()->getValue() : 0.001f;
    const float deepAlphaMergeVal = _imp->deepAlphaMergeThreshold.lock()
                               ? (float)_imp->deepAlphaMergeThreshold.lock()->getValue() : 0.01f;
    const int deepLayersVal = _imp->deepLayers.lock() ? std::max(1, std::min(8, _imp->deepLayers.lock()->getValue())) : 1;
    CyclesRenderer::DeepPixelData deepRaw;
    if (deepEnabled) {
        req.outDeep = &deepRaw;
        req.deepMaxSamples = deepMaxSamplesVal;
        req.deepMergeThreshold = deepMergeVal;
        req.deepAlphaMergeThreshold = deepAlphaMergeVal;
    }

    CyclesPassPrepared prepared;
    {
        std::string prepErr;
        if (!prepareCyclesPasses(this, req, prepared, prepErr)) {
            // Match the historical failure mode: silent eStatusFailed.
            // The helper's prepErr describes the reason (missing input 1,
            // empty scene graph, etc.) but CyclesRender doesn't surface
            // it through a persistent message — preserve that for now.
            return eStatusFailed;
        }
    }
    // Aliases so the hash block below reads naturally (the local sceneGraph
    // / renderPass names predate the helper split).
    const SceneGraph& sceneGraph = prepared.sceneGraph;
    CyclesRenderPass* renderPass = prepared.renderPass;

    // --- Build scene hash for cache check ---
    // Hash EVERYTHING that affects the render: camera, settings, AND all scene node transforms/params
    U64 sceneHash = 0;
    {
        auto hashCombine = [](U64 seed, U64 val) -> U64 {
            return seed ^ (val * 0x9e3779b97f4a7c15ULL + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
        };
        auto hashFloat = [&](double v) {
            union { double d; U64 u; } conv;
            conv.d = v;
            sceneHash = hashCombine(sceneHash, conv.u);
        };

        // Camera
        hashFloat(camTX); hashFloat(camTY); hashFloat(camTZ);
        hashFloat(camRX); hashFloat(camRY); hashFloat(camRZ);
        hashFloat(camFL); hashFloat(camHA); hashFloat(camVA);
        hashFloat(args.time);

        // Settings
        sceneHash = hashCombine(sceneHash, (U64)renderW);
        sceneHash = hashCombine(sceneHash, (U64)renderH);
        sceneHash = hashCombine(sceneHash, (U64)renderSamples);
        sceneHash = hashCombine(sceneHash, req.useGpu ? 1ULL : 0ULL);
        sceneHash = hashCombine(sceneHash, isPreview ? 1ULL : 0ULL);
        hashFloat(req.subdivision.dicingScale);
        hashFloat(req.subdivision.offscreenScale);
        sceneHash = hashCombine(sceneHash, deepEnabled ? 1ULL : 0ULL);
        sceneHash = hashCombine(sceneHash, (U64)deepMaxSamplesVal);
        sceneHash = hashCombine(sceneHash, (U64)deepLayersVal);
        sceneHash = hashCombine(sceneHash, deepAlphaOnly ? 1ULL : 0ULL);
        sceneHash = hashCombine(sceneHash, (U64)(deepMergeVal * 1e6f));
        sceneHash = hashCombine(sceneHash, (U64)(deepAlphaMergeVal * 1e6f));

        // Hash enabled AOV passes so changing checkboxes triggers re-render
        sceneHash = hashCombine(sceneHash, (U64)requestedPasses.size());
        sceneHash = hashCombine(sceneHash, (U64)getCryptoLevels(_imp.get()));
        for (const auto& pn : requestedPasses) {
            for (size_t ci = 0; ci < pn.size(); ++ci) {
                sceneHash = hashCombine(sceneHash, (U64)pn[ci]);
            }
        }

        // Scene graph: hash all node transforms + types + names + count
        const std::vector<SceneNode>& sgNodes = sceneGraph.nodes();
        sceneHash = hashCombine(sceneHash, (U64)sgNodes.size());
        for (size_t i = 0; i < sgNodes.size(); ++i) {
            const SceneNode& sn = sgNodes[i];
            sceneHash = hashCombine(sceneHash, (U64)sn.type);
            sceneHash = hashCombine(sceneHash, (U64)sn.visible);
            // Hash the world matrix (16 floats)
            for (int m = 0; m < 16; ++m) {
                hashFloat((double)sn.worldMatrix[m]);
            }
            // Hash light params if it's a light
            if (sn.type == eSceneNodeLight) {
                NodePtr node = sn.sourceNode.lock();
                if (node) {
                    Light3D* light3d = dynamic_cast<Light3D*>(node->getEffectInstance().get());
                    if (light3d) {
                        double ltx, lty, ltz, lr, lg, lb, lint, lexp;
                        light3d->getLightParams(args.time, ltx, lty, ltz, lr, lg, lb, lint, lexp);
                        hashFloat(ltx); hashFloat(lty); hashFloat(ltz);
                        hashFloat(lr); hashFloat(lg); hashFloat(lb);
                        hashFloat(lint); hashFloat(lexp);
                        sceneHash = hashCombine(sceneHash, (U64)light3d->getLightType());
                        // Hash light rotation knobs
                        EffectInstancePtr leff = node->getEffectInstance();
                        if (leff) {
                            KnobIPtr krx = leff->getKnobByName("rotateX");
                            KnobIPtr kry = leff->getKnobByName("rotateY");
                            KnobIPtr krz = leff->getKnobByName("rotateZ");
                            if (krx) hashFloat(dynamic_cast<KnobDouble*>(krx.get())->getValueAtTime(args.time));
                            if (kry) hashFloat(dynamic_cast<KnobDouble*>(kry.get())->getValueAtTime(args.time));
                            if (krz) hashFloat(dynamic_cast<KnobDouble*>(krz.get())->getValueAtTime(args.time));
                        }
                        // Hash spot/area light settings
                        hashFloat(light3d->getSpotAngle(args.time));
                        hashFloat(light3d->getSpotSmooth(args.time));
                        hashFloat(light3d->getAreaSizeU(args.time));
                        hashFloat(light3d->getAreaSizeV(args.time));
                        hashFloat(light3d->getSpread(args.time));
                    }
                }
            }
            // Hash material params. Mirror the renderer's per-node precedence:
            // a per-part override (sn.materialNode, from a GeoMaterialOverride)
            // wins over the source node's own material — so editing the override's
            // surface list OR its material busts the render cache and re-renders.
            {
                NodePtr matOverrideNode = sn.materialNode.lock(); // per-part override
                NodePtr srcNode = sn.sourceNode.lock();
                // Whether an override applies to this node — toggling a surface in
                // or out of the override flips this even if the two materials would
                // otherwise hash identically.
                sceneHash = hashCombine(sceneHash, matOverrideNode ? 1ULL : 0ULL);
                NodePtr node = matOverrideNode ? matOverrideNode : srcNode;
                if (node) {
                    MaterialProvider* matProv = dynamic_cast<MaterialProvider*>(node->getEffectInstance().get());
                    if (matProv) {
                        // Resolve connected material
                        MaterialProvider* mat = matProv;
                        if (mat->hasMaterialInput()) {
                            MaterialProvider* connected = mat->getConnectedMaterial();
                            if (connected) mat = connected;
                        }
                        double mr, mg, mb;
                        mat->getMaterialBaseColor(args.time, mr, mg, mb);
                        hashFloat(mr); hashFloat(mg); hashFloat(mb);
                        hashFloat(mat->getMaterialRoughness(args.time));
                        hashFloat(mat->getMaterialMetallic(args.time));
                        hashFloat(mat->getMaterialSpecular(args.time));
                        hashFloat(mat->getMaterialTransmission(args.time));
                        hashFloat(mat->getMaterialIOR(args.time));
                        double er, eg, eb, es;
                        mat->getMaterialEmission(args.time, er, eg, eb, es);
                        hashFloat(er); hashFloat(eg); hashFloat(eb); hashFloat(es);
                        std::string texFile = mat->getMaterialTextureFile();
                        for (size_t ci = 0; ci < texFile.size(); ++ci) {
                            sceneHash = hashCombine(sceneHash, (U64)texFile[ci]);
                        }
                        // ...and the upstream chains feeding the material's image
                        // inputs. Those get baked to a temp file named after the
                        // node, so the path above is byte-identical however the
                        // upstream nodes are edited — hashing it alone meant
                        // grading a connected albedo changed nothing and the
                        // cache replayed the previous render.
                        sceneHash = hashCombine(sceneHash,
                                                (U64)mat->getMaterialInputsHash(args.time));
                        // ...and the material node's own knob hash. Enumerating
                        // individual getters above has repeatedly gone stale:
                        // every map path, Normal Strength, Displacement Scale,
                        // Translucency Amount and Invert Opacity were invisible
                        // to the cache, so changing them left the previous
                        // render on screen and the knob looked broken. Hashing
                        // the node covers every knob it has now and every one
                        // added later.
                        if (EffectInstance* matEff = dynamic_cast<EffectInstance*>(mat)) {
                            sceneHash = hashCombine(sceneHash, matEff->getHash());
                        }
                    }
                    // The geo node's own knobs too — swapping a ReadGeo's file
                    // or LOD doesn't move its world matrix, so nothing else here
                    // would notice.
                    if (EffectInstancePtr srcEff = node->getEffectInstance()) {
                        sceneHash = hashCombine(sceneHash, srcEff->getHash());
                    }
                }
            }
            // Hash volume params if it's a volume
            if (sn.type == eSceneNodeVolume) {
                NodePtr node = sn.sourceNode.lock();
                if (node) {
                    Volume3D* vol3d = dynamic_cast<Volume3D*>(node->getEffectInstance().get());
                    if (vol3d) {
                        Volume3D::VolumeParams vp = vol3d->getVolumeParams(args.time);
                        hashFloat(vp.density); hashFloat(vp.colorR); hashFloat(vp.colorG); hashFloat(vp.colorB);
                        sceneHash = hashCombine(sceneHash, (U64)vp.resolution);
                        sceneHash = hashCombine(sceneHash, (U64)vp.volumeType);
                        hashFloat(vp.noiseScale); hashFloat(vp.noiseDetail);
                    }
                    ReadVDB* readVdb = dynamic_cast<ReadVDB*>(node->getEffectInstance().get());
                    if (readVdb) {
                        // Hash the file path and transform
                        KnobIPtr fk = node->getEffectInstance()->getKnobByName("filePath");
                        if (fk) {
                            std::string fp = dynamic_cast<KnobFile*>(fk.get())->getValue();
                            for (size_t ci = 0; ci < fp.size(); ++ci)
                                sceneHash = hashCombine(sceneHash, (U64)fp[ci]);
                        }
                    }
                }
            }
        }

        // Hash CyclesRenderPass visibility state
        if (renderPass) {
            renderPass->refreshObjectLists();
            std::map<std::string, ObjectVisibility> visMap = renderPass->getObjectVisibilityMap();
            for (const auto& entry : visMap) {
                for (size_t ci = 0; ci < entry.first.size(); ++ci) {
                    sceneHash = hashCombine(sceneHash, (U64)entry.first[ci]);
                }
                sceneHash = hashCombine(sceneHash, (U64)entry.second.rayVisibility);
                sceneHash = hashCombine(sceneHash, entry.second.isHoldout ? 1ULL : 0ULL);
                sceneHash = hashCombine(sceneHash, entry.second.isShadowCatcher ? 1ULL : 0ULL);
                sceneHash = hashCombine(sceneHash, entry.second.isExcluded ? 1ULL : 0ULL);
            }
            std::set<std::string> activeLightSet = renderPass->getActiveLights();
            for (const auto& ln : activeLightSet) {
                for (size_t ci = 0; ci < ln.size(); ++ci) {
                    sceneHash = hashCombine(sceneHash, (U64)ln[ci]);
                }
            }
            // Hash pass name too
            std::string passName = renderPass->getPassName();
            for (size_t ci = 0; ci < passName.size(); ++ci) {
                sceneHash = hashCombine(sceneHash, (U64)passName[ci]);
            }
        }

        // Hash DOF params
        if (dofParams.enabled) {
            sceneHash = hashCombine(sceneHash, 0xD0FULL);
            hashFloat(dofParams.apertureSize);
            hashFloat(dofParams.focusDistance);
            sceneHash = hashCombine(sceneHash, (U64)dofParams.blades);
            hashFloat(dofParams.bladeRotation);
            for (float v : dofParams.lensSurfaces) {
                hashFloat(v);
            }
            if (!dofParams.lensSurfaces.empty()) {
                hashFloat(dofParams.lensFocalLength);
                hashFloat(dofParams.lensFStop);
                sceneHash = hashCombine(sceneHash, (U64)dofParams.lensChromatic);
                hashFloat(dofParams.lensVignetting);
            }
        }

        // Hash motion blur params
        if (mbParams.enabled) {
            sceneHash = hashCombine(sceneHash, 0xBB11ULL);
            hashFloat(mbParams.shutterTime);
            sceneHash = hashCombine(sceneHash, (U64)mbParams.shutterPosition);

            // ...and the shutter-open/close world matrices that drive transform
            // motion blur. The centre matrices are hashed above, but centre
            // alone doesn't pin the blur: an object at the apex of a bounce (or
            // any two frames that share a position while moving differently)
            // has an unchanged centre and a different smear. Without this the
            // cache would serve the previous frame's streak.
            for (int pass = 0; pass < 2; ++pass) {
                const CyclesRenderer::MotionMatrixMap& mm =
                    (pass == 0) ? prepared.motionOpen : prepared.motionClose;
                for (CyclesRenderer::MotionMatrixMap::const_iterator it = mm.begin();
                     it != mm.end(); ++it) {
                    for (int mi = 0; mi < 16; ++mi) {
                        hashFloat(it->second.m[mi]);
                    }
                }
            }
        }

        // Hash integrator params — changing bounce counts now invalidates
        // the cache (previously a latent bug; harmless when the values
        // never change, surprising when they do).
        sceneHash = hashCombine(sceneHash, 0x12FAULL);
        sceneHash = hashCombine(sceneHash, (U64)integParams.maxBounces);
        sceneHash = hashCombine(sceneHash, (U64)integParams.diffuseBounces);
        sceneHash = hashCombine(sceneHash, (U64)integParams.glossyBounces);
        sceneHash = hashCombine(sceneHash, (U64)integParams.transmissionBounces);
    }

    // --- Cache check: skip render if nothing changed ---
    if (sceneHash == _imp->cachedHash &&
        !_imp->cachedPassBuffers.empty() &&
        _imp->cachedWidth == renderW &&
        _imp->cachedHeight == renderH) {
        // Use cached pixels — no re-render needed
    } else {
        // --- Cancel any active render ---
        if (_imp->activeRenderer) {
            _imp->activeRenderer->cancelRender();
            _imp->activeRenderer.reset();
        }

        // --- Build CyclesRenderPass visibility map (if connected) ---
        // Stored locally so the pointers in `req` remain valid for the
        // duration of executeCyclesPasses below.
        std::map<std::string, ObjectVisibility> visMap;
        std::set<std::string> activeLightSet;
        std::map<std::string, LightRayVis> lightRayVis;
        if (renderPass) {
            renderPass->refreshObjectLists();
            visMap = renderPass->getObjectVisibilityMap();
            activeLightSet = renderPass->getActiveLights();
            lightRayVis = renderPass->getLightRayVisibility();
            if (!visMap.empty())        req.visMap       = &visMap;
            if (!activeLightSet.empty()) req.activeLights = &activeLightSet;
            if (!lightRayVis.empty())   req.lightRayVis  = &lightRayVis;
        }

        // --- Render with Cycles via the shared helper ---
        _imp->activeRenderer = std::make_unique<CyclesRenderer>();

        // A Cycles render cannot be interrupted by itself, but its session can
        // be cancelled from another thread (Session::cancel - the same call the
        // Blender cancel button makes).  Natron aborts a viewer render the
        // moment the user scrubs to another frame; without this the render ran
        // to completion anyway, the aborted requests piled up (each new render
        // competing with the ones that never stopped) and AbortableRenderInfo's
        // 5 s watchdog popped "A Render is not responding anymore" over and
        // over - answering No leaves the work running, so it came straight
        // back.  Poll this render's abort flag and cancel the session.
        bool wRespToUser = false;
        AbortableRenderInfoPtr wAbortInfo;
        EffectInstancePtr wTreeRoot;
        if (AbortableThread* at = dynamic_cast<AbortableThread*>(QThread::currentThread())) {
            at->getAbortInfo(&wRespToUser, &wAbortInfo, &wTreeRoot);
        }
        CyclesRenderer* const wTarget = _imp->activeRenderer.get();
        std::atomic<bool> wDone(false);
        std::thread wWatcher;
        if (std::getenv("NATRON_RENDER_TIMING")) {
            std::fprintf(stderr, "[CYCABORT] watcher=%d abortable=%d\n",
                         wAbortInfo ? 1 : 0, dynamic_cast<AbortableThread*>(QThread::currentThread()) ? 1 : 0);
            std::fflush(stderr);
        }
        // NATRON_NO_CYCLES_CANCEL=1 turns the watcher off, so the abort path can
        // be A/B measured (it is the only behavioural difference of the cancel
        // wiring: a cancelled render leaves through the eStatusFailed path).
        if (std::getenv("NATRON_NO_CYCLES_CANCEL")) {
            wAbortInfo.reset();
        }
        if (wAbortInfo) {
            wWatcher = std::thread([&wDone, wAbortInfo, wTarget]() {
                while (!wDone.load()) {
                    if (wAbortInfo->isAborted()) {
                        if (std::getenv("NATRON_RENDER_TIMING")) {
                            std::fprintf(stderr, "[CYCABORT] cancelling an aborted render\n");
                            std::fflush(stderr);
                        }
                        wTarget->cancelRender();
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            });
        }

        std::string execErr;
        bool ok = executeCyclesPasses(*_imp->activeRenderer, prepared, req,
                                       _imp->cachedPassBuffers, execErr);
        if (!ok) {
            // The failed attempt may have partially written the cache buffers
            // — invalidate them so a later hash match can't serve torn data.
            _imp->cachedPassBuffers.clear();
            _imp->cachedHash = 0;
            _imp->activeRenderer.reset();
            return eStatusFailed;
        }

        // Deep hidden layers: render again with camera rays passing through the first k objects
        // and add those samples behind (each pixel's list stays front to back).
        if (deepEnabled && deepLayersVal > 1 && !deepRaw.empty()) {
            for (int layer = 1; layer < deepLayersVal; ++layer) {
                if (aborted()) {
                    return eStatusFailed;
                }
                CyclesRenderer layerRenderer;
                layerRenderer.setDeepPeel(layer);
                CyclesRenderer::DeepPixelData layerDeep;
                CyclesPassRequest layerReq = req;
                layerReq.outDeep = &layerDeep;
                std::map<std::string, std::vector<float>> layerBuffers;
                std::string layerErr;
                if (!executeCyclesPasses(layerRenderer, prepared, layerReq, layerBuffers, layerErr) ||
                    layerDeep.size() != deepRaw.size()) {
                    fprintf(stderr, "[CyclesDeep] hidden layer %d failed: %s\n", layer, layerErr.c_str());
                    break;
                }
                size_t added = 0;
                for (size_t p = 0; p < deepRaw.size(); ++p) {
                    if (layerDeep[p].empty()) {
                        continue;
                    }
                    std::vector<CyclesRenderer::DeepPixelSample>& px = deepRaw[p];
                    px.insert(px.end(), layerDeep[p].begin(), layerDeep[p].end());
                    std::stable_sort(px.begin(), px.end(),
                                     [](const CyclesRenderer::DeepPixelSample& a,
                                        const CyclesRenderer::DeepPixelSample& b) { return a.z < b.z; });
                    added += layerDeep[p].size();
                }
                fprintf(stderr, "[CyclesDeep] hidden layer %d: %zu samples\n", layer, added);
            }
        }

        wDone.store(true);
        if (wWatcher.joinable()) {
            wWatcher.join();
        }

        _imp->cachedHash = sceneHash;
        _imp->cachedWidth = renderW;
        _imp->cachedHeight = renderH;

        // A real lens Cycles couldn't set up (it renders with the plain camera then).
        {
            const std::string lm = _imp->activeRenderer->lensMessage();
            const std::string dm = _imp->activeRenderer->deviceMessage();
            if (!lm.empty()) {
                setPersistentMessage(eMessageTypeWarning, lm + " (rendering without it)." +
                                     (dm.empty() ? std::string() : "\n" + dm + "."));
                _imp->lensWarned = true;
            } else if (!dm.empty()) {
                setPersistentMessage(eMessageTypeWarning, dm + ".");
                _imp->deviceWarned = true;
            } else if (_imp->lensWarned || _imp->deviceWarned) {
                clearPersistentMessage(false);
                _imp->lensWarned = false;
                _imp->deviceWarned = false;
            }
        }

        // Convert the harvested deep samples into a DeepImage and publish it
        // for the deep suite (getDeepImage side channel). Cycles rows are
        // bottom-up; DeepImage is top-down — flip rows here. Published as a
        // fresh immutable snapshot (provider contract). On a cache hit above
        // this block is skipped and the previous snapshot (same hash — same
        // render) stays published.
        if (deepEnabled) {
            DeepImagePtr deep = deepImageFromCyclesDeepData(deepRaw, renderW, renderH,
                                                            deepAlphaOnly, outW, outH);
            if (deep) {
                {
                std::lock_guard<std::mutex> l(_deepMutex);
                _lastDeepImage = deep;
            }
                fprintf(stderr, "[CyclesDeep] published %zu deep samples (%dx%d%s)\n",
                        (size_t)deep->totalSamples(), renderW, renderH,
                        deepAlphaOnly ? ", A/Z/ZBack" : "");
                if (deep->totalSamples() == 0) {
                    setPersistentMessage(eMessageTypeWarning,
                        tr("Deep Output produced 0 samples — the kernel deep path "
                           "returned no data for this scene.").toStdString());
                }
            } else {
                fprintf(stderr, "[CyclesDeep] deep enabled but driver returned %zu pixels "
                        "(expected %d)\n", deepRaw.size(), renderW * renderH);
                setPersistentMessage(eMessageTypeWarning,
                    tr("Deep Output enabled but no deep data came back from Cycles — "
                       "see console for details.").toStdString());
                { std::lock_guard<std::mutex> l(_deepMutex); _lastDeepImage.reset(); }
            }
        } else {
            { std::lock_guard<std::mutex> l(_deepMutex); _lastDeepImage.reset(); }
        }
    }

    int srcW = _imp->cachedWidth;
    int srcH = _imp->cachedHeight;

    // --- TEST: write gradient for non-Color planes to verify pipeline ---
    for (auto& planePair : args.outputPlanes) {
        const ImagePlaneDesc& planeDesc = planePair.first;
        ImagePtr planeImg = planePair.second;
        if (!planeImg) continue;

        // If this is NOT the main Color plane, write a test gradient
        if (planeDesc.getPlaneID() != "uk.co.thefoundry.OfxImagePlaneColour") {
            RectI testBounds = planeImg->getBounds();
            int tw = testBounds.width();
            int th = testBounds.height();
            int nc = planeDesc.getNumComponents();
            printf("[TEST] Writing gradient for plane '%s' (%dx%d, %d comps)\n",
                   planeDesc.getPlaneID().c_str(), tw, th, nc);
            Image::WriteAccess wa(planeImg.get());
            for (int y = testBounds.y1; y < testBounds.y2; ++y) {
                for (int x = testBounds.x1; x < testBounds.x2; ++x) {
                    float* dst = (float*)wa.pixelAt(x, y);
                    if (!dst) continue;
                    float u = (float)(x - testBounds.x1) / (float)tw;
                    float v = (float)(y - testBounds.y1) / (float)th;
                    dst[0] = u; // red = horizontal gradient
                    if (nc > 1) dst[1] = v; // green = vertical gradient
                    if (nc > 2) dst[2] = 0.5f;
                    if (nc > 3) dst[3] = 1.0f;
                }
            }
            continue; // skip normal pass processing for this plane
        }
    }

    // --- Fill each output plane from its corresponding pass buffer ---
    for (auto& planePair : args.outputPlanes) {
        const ImagePlaneDesc& planeDesc = planePair.first;
        ImagePtr planeImg = planePair.second;
        if (!planeImg) continue;

        // Find the matching pass buffer
        std::string passName;
        for (const std::string& p : requestedPasses) {
            if (passNameToPlane(p).getPlaneID() == planeDesc.getPlaneID()) {
                passName = p;
                break;
            }
        }
        // Also check light group passes in cached buffers
        if (passName.empty()) {
            for (auto& cached : _imp->cachedPassBuffers) {
                if (passNameToPlane(cached.first).getPlaneID() == planeDesc.getPlaneID()) {
                    passName = cached.first;
                    break;
                }
            }
        }

        // Default to Combined for the main RGBA output
        if (passName.empty() && planeDesc.getNumComponents() == 4) {
            passName = "Combined";
        }
        printf("[CyclesRender]   plane '%s' → pass '%s' (found=%s)\n",
               planeDesc.getPlaneID().c_str(), passName.c_str(),
               passName.empty() ? "NO" : "YES");
        if (passName.empty()) continue;

        auto it = _imp->cachedPassBuffers.find(passName);
        if (it == _imp->cachedPassBuffers.end()) continue;
        const std::vector<float>& srcPixels = it->second;
        if (srcPixels.empty()) continue;

        int numOutComps = planeDesc.getNumComponents();
        RectI outBounds = planeImg->getBounds();

        Image::WriteAccess wa(planeImg.get());

        // Optional: composite Combined over background
        ImagePtr bgImg;
        Image::ReadAccess* bgRa = NULL;
        RectI bgBounds;
        bool isCombined = (passName == "Combined");
        if (isCombined) {
            EffectInstancePtr bgEffect = getInput(0);
            if (bgEffect) {
                RectI bgRoi;
                bgImg = getImage(0, args.time, RenderScale(), args.view,
                                 NULL, NULL, false, true,
                                 eStorageModeRAM, 0, &bgRoi);
            }
            if (bgImg) {
                bgRa = new Image::ReadAccess(bgImg.get());
                bgBounds = bgImg->getBounds();
            }
        }

        for (int y = outBounds.y1; y < outBounds.y2; ++y) {
            for (int x = outBounds.x1; x < outBounds.x2; ++x) {
                float* dst = (float*)wa.pixelAt(x, y);
                if (!dst) continue;

                int fbX = x - outBounds.x1;
                int fbY = y - outBounds.y1;
                int dstW = outBounds.width();
                int dstH = outBounds.height();
                int srcX = (srcW == dstW) ? fbX : (fbX * srcW / dstW);
                int srcY = (srcH == dstH) ? fbY : (fbY * srcH / dstH);
                srcX = std::min(srcX, srcW - 1);
                srcY = std::min(srcY, srcH - 1);

                // All pass buffers are stored as 4 channels from Cycles
                int idx = (srcY * srcW + srcX) * 4;
                float r = srcPixels[idx + 0];
                float g = srcPixels[idx + 1];
                float b = srcPixels[idx + 2];
                float a = srcPixels[idx + 3];

                // Depth pass: output raw camera-space Z as grayscale.
                // Use Grade node in comp to remap range.
                if (passName == "Depth") {
                    if (r >= 1e9f) r = 0.0f; // infinity → black
                    g = b = r;
                    a = 1.0f;
                }
                // Mist / AO: single-value passes — broadcast R to G/B for
                // grayscale display. Cycles writes the scalar to R; G/B may
                // contain stale values from the 4-channel buffer.
                else if (passName == "Mist" || passName == "AO") {
                    g = b = r;
                    a = 1.0f;
                }

                if (isCombined && bgRa && bgBounds.contains(x, y)) {
                    const float* bgPix = (const float*)bgRa->pixelAt(x, y);
                    if (bgPix) {
                        dst[0] = r + bgPix[0] * (1.0f - a);
                        if (numOutComps > 1) dst[1] = g + bgPix[1] * (1.0f - a);
                        if (numOutComps > 2) dst[2] = b + bgPix[2] * (1.0f - a);
                        if (numOutComps > 3) dst[3] = a + bgPix[3] * (1.0f - a);
                        continue;
                    }
                }

                dst[0] = r;
                if (numOutComps > 1) dst[1] = g;
                if (numOutComps > 2) dst[2] = b;
                if (numOutComps > 3) dst[3] = a;
            }
        }

        delete bgRa;
    }

    return eStatusOK;
}

std::string
CyclesRender::getCryptomatteManifest(const std::string& prefix) const
{
    // cachedCryptoManifests is written under _renderMutex at the end of a render; a render in
    // flight means there is nothing newer to hand out yet.
    std::unique_lock<std::mutex> lock(_renderMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return std::string();
    }
    std::map<std::string, std::string>::const_iterator it = _imp->cachedCryptoManifests.find(prefix);
    return it == _imp->cachedCryptoManifests.end() ? std::string() : it->second;
}

bool
CyclesRender::knobChanged(KnobI* k, ValueChangedReasonEnum reason,
                           ViewSpec /*view*/, double time, bool /*originatedFromMainThread*/)
{
    if (k && _imp->lensModel.lock() && k == _imp->lensModel.lock().get()) {
        refreshLensKnobs();
    }
    // Write Deep EXR button — writes the last render's published deep snapshot.
    if (k && _imp->deepWriteBtn.lock() && k == _imp->deepWriteBtn.lock().get()) {
        DeepImagePtr deepSnap;
        {
            std::lock_guard<std::mutex> l(_deepMutex);
            deepSnap = _lastDeepImage;
        }
        if (!deepSnap) {
            setPersistentMessage(eMessageTypeError,
                tr("No deep data available — enable Deep Output and render once "
                   "(view the node) before writing.").toStdString());
            return true;
        }
        const std::string path = _imp->deepExrPath.lock()
                                 ? _imp->deepExrPath.lock()->getValue() : std::string();
        std::string compression = "zips";
        if (_imp->deepCompression.lock()) {
            const int ci = _imp->deepCompression.lock()->getValue();
            compression = (ci == 1) ? "rle" : (ci == 2) ? "none" : "zips";
        }
        std::string err;
        if (!writeDeepImageEXR(deepSnap, path, &err, compression)) {
            setPersistentMessage(eMessageTypeError, "Write Deep EXR failed: " + err);
            return true;
        }
        clearPersistentMessage(false);
        fprintf(stderr, "[CyclesDeep] deep EXR written: %s (%zu samples)\n",
                path.c_str(), (size_t)deepSnap->totalSamples());
        return true;
    }

    // --- Sync to Project — copy project default format → width/height ---
    KnobButtonPtr syncBtn = _imp->syncToProject.lock();
    if (syncBtn && k == syncBtn.get()) {
        AppInstancePtr app = getApp();
        if (app && app->getProject()) {
            Format fmt;
            app->getProject()->getProjectDefaultFormat(&fmt);
            const int pw = fmt.width();
            const int ph = fmt.height();
            KnobIntPtr wk = _imp->outputWidth.lock();
            KnobIntPtr hk = _imp->outputHeight.lock();
            if (pw > 0 && ph > 0 && wk && hk) {
                wk->setValue(pw);
                hk->setValue(ph);
            }
        }
        return true;
    }

    // --- Focus Helper: Set Focus button ---
    if (_imp->setFocusBtn.lock().get() == k) {
        // Get camera (through any Dots)
        EffectInstancePtr camEffect = skipDots(getInput(2));
        CameraProvider* cam = camEffect ? dynamic_cast<CameraProvider*>(camEffect.get()) : NULL;
        if (!cam) {
            setPersistentMessage(eMessageTypeError, "No camera connected to input 2.");
            return true;
        }

        // Get selected object name
        KnobChoicePtr focusKnob = _imp->focusObject.lock();
        if (!focusKnob || focusKnob->getValue() == 0) {
            setPersistentMessage(eMessageTypeError, "Select an object first.");
            return true;
        }
        ChoiceOption selected = focusKnob->getActiveEntry();
        std::string objName = selected.id;

        // Get scene and find the object's position
        EffectInstancePtr geoEffect = getInput(1);
        if (!geoEffect) {
            setPersistentMessage(eMessageTypeError, "No scene connected.");
            return true;
        }

        // Follow through CyclesRenderPass if present
        CyclesRenderPass* renderPass = dynamic_cast<CyclesRenderPass*>(geoEffect.get());
        if (renderPass) {
            geoEffect = renderPass->getInput(0);
            if (!geoEffect) { setPersistentMessage(eMessageTypeError, "CyclesRenderPass has no scene."); return true; }
        }

        // Find the object in scene inputs
        double objTX = 0, objTY = 0, objTZ = 0;
        bool found = false;
        Scene3D* scene3d = dynamic_cast<Scene3D*>(geoEffect.get());
        Group3D* group3d = dynamic_cast<Group3D*>(geoEffect.get());
        int numInputs = scene3d ? scene3d->getNInputs() : (group3d ? group3d->getNumChildInputs() : 0);
        EffectInstance* sceneNode = scene3d ? (EffectInstance*)scene3d : (EffectInstance*)group3d;

        for (int i = 0; i < numInputs && !found; ++i) {
            EffectInstancePtr inp = sceneNode->getInput(i);
            if (!inp) continue;
            NodePtr node = inp->getNode();
            if (!node || node->getScriptName_mt_safe() != objName) continue;

            // Read translate knobs from the object
            KnobIPtr kTX = inp->getKnobByName("translateX");
            KnobIPtr kTY = inp->getKnobByName("translateY");
            KnobIPtr kTZ = inp->getKnobByName("translateZ");
            if (kTX) objTX = dynamic_cast<KnobDouble*>(kTX.get())->getValueAtTime(time);
            if (kTY) objTY = dynamic_cast<KnobDouble*>(kTY.get())->getValueAtTime(time);
            if (kTZ) objTZ = dynamic_cast<KnobDouble*>(kTZ.get())->getValueAtTime(time);
            found = true;
        }

        if (!found) {
            setPersistentMessage(eMessageTypeError, "Object '" + objName + "' not found in scene.");
            return true;
        }

        // Get camera position
        double camTX = 0, camTY = 0, camTZ = 0, camRX = 0, camRY = 0, camRZ = 0;
        cam->getCameraPosition(time, camTX, camTY, camTZ, camRX, camRY, camRZ);

        // Compute distance
        double dx = objTX - camTX;
        double dy = objTY - camTY;
        double dz = objTZ - camTZ;
        double dist = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (dist < 0.001) dist = 0.001;

        // Set this node's focusDistance knob, or the camera's (Focus From Camera); keyed when animated
        KnobDoublePtr fd = _imp->focusDistance.lock();
        if (_imp->focusFromCamera.lock() && _imp->focusFromCamera.lock()->getValue()) {
            fd = std::dynamic_pointer_cast<KnobDouble>(camEffect->getKnobByName("focusDistance"));
        }
        if (fd) {
            if (fd->isAnimated(0)) {
                fd->setValueAtTime(time, dist, ViewSpec::all(), 0);
            } else {
                fd->setValue(dist);
            }
            clearPersistentMessage(false);
        }
        return true;
    }

    // --- Focus Helper: Refresh Objects button ---
    if (_imp->refreshFocusBtn.lock().get() == k) {
        KnobChoicePtr focusKnob = _imp->focusObject.lock();
        if (!focusKnob) return true;

        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("(none)", "", "No object selected"));

        EffectInstancePtr geoEffect = skipDots(getInput(1));
        if (geoEffect) {
            CyclesRenderPass* rp = dynamic_cast<CyclesRenderPass*>(geoEffect.get());
            if (rp) geoEffect = skipDots(rp->getInput(0));
        }
        if (geoEffect) {
            Scene3D* scene3d = dynamic_cast<Scene3D*>(geoEffect.get());
            Group3D* group3d = dynamic_cast<Group3D*>(geoEffect.get());
            int numInputs = scene3d ? scene3d->getNInputs() : (group3d ? group3d->getNumChildInputs() : 0);
            EffectInstance* scn = scene3d ? (EffectInstance*)scene3d : (EffectInstance*)group3d;
            for (int i = 0; i < numInputs; ++i) {
                EffectInstancePtr inp = scn ? scn->getInput(i) : EffectInstancePtr();
                if (!inp) continue;
                NodePtr node = inp->getNode();
                if (!node) continue;
                std::string name = node->getScriptName_mt_safe();
                entries.push_back(ChoiceOption(name, "", name));
            }
        }
        focusKnob->populateChoices(entries);
        return true;
    }

    if (_imp->saveExrBtn.lock().get() == k) {
        std::string outPath = _imp->exrOutputPath.lock()->getValue();
        if (outPath.empty()) {
            setPersistentMessage(eMessageTypeError, "Set EXR output path first.");
            return true;
        }
        // Try to hold the render mutex: reading cachedPassBuffers while a
        // worker-thread render is replacing/clearing the map is a torn read.
        // Never block the main thread on an in-flight render — just report.
        std::unique_lock<std::mutex> renderLock(_renderMutex, std::try_to_lock);
        if (!renderLock.owns_lock()) {
            setPersistentMessage(eMessageTypeWarning, "A render is in progress; try saving again in a moment.");
            return true;
        }
        if (_imp->cachedPassBuffers.empty() || _imp->cachedWidth <= 0) {
            setPersistentMessage(eMessageTypeError, "No render cached. Render first, then save.");
            return true;
        }

        bool ok = CyclesRenderer::saveMultiLayerEXR(outPath, _imp->cachedPassBuffers,
                                                      _imp->cachedWidth, _imp->cachedHeight,
                                                      CyclesRenderer::ExrOutputOptions(),
                                                      &_imp->cachedCryptoManifests);
        if (ok) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeError, "Failed to write EXR: " + outPath);
        }
        return true;
    }

    // --- Refresh Passes — re-publish output planes + force a re-render ---
    if (_imp->refreshPassesBtn.lock().get() == k) {
        // Clearing the cache while a worker render is publishing into it is a
        // race (torn map) — only clear when no render is in flight. If one is,
        // the in-flight render will publish a fresh cache at its end anyway.
        std::unique_lock<std::mutex> renderLock(_renderMutex, std::try_to_lock);
        if (renderLock.owns_lock()) {
            _imp->cachedHash = 0;
            _imp->cachedPassBuffers.clear();
        } else {
            setPersistentMessage(eMessageTypeWarning, "A render is in progress; the pass cache will refresh when it finishes.");
        }
        // ...and re-run metadata so the (possibly changed) AOV plane set is
        // re-published to downstream / the viewer without scrubbing the timeline.
        refreshMetadata_public(true);
        clearPersistentMessage(false);
        // Force the viewers to re-pull at the current frame (what scrubbing did).
        AppInstancePtr app = getApp();
        if (app) {
            app->renderAllViewers(true);
        }
        return true;
    }

    return false;
}

// Toggle visibility of the Render / Integrator / DOF / Motion Blur knobs
// based on whether a CyclesRenderSettings is wired to input slot 3. When
// connected, those knobs become read-from-the-settings-node and showing the
// local ones would be misleading. Output / AOV / Focus / EXR knobs stay
// visible since they're CyclesRender-only concerns.
static void
setSettingsKnobsSecret(CyclesRenderPrivate* p, bool secret)
{
    auto hide = [secret](const auto& wp) {
        auto k = wp.lock();
        if (k) k->setSecret(secret);
    };
    // Render tab
    hide(p->samples);
    hide(p->denoise);
    hide(p->device);
    // Integrator
    hide(p->maxBounces);
    hide(p->diffuseBounces);
    hide(p->glossyBounces);
    hide(p->transmissionBounces);
    // DOF (focus helper buttons stay — they target focusDistance which is now
    // also hidden, but the buttons themselves remain visible; that's a minor
    // UX wart we'll fix when the focus helper learns to write to the
    // upstream Settings node directly.)
    hide(p->dofEnabled);
    hide(p->focusDistance);
    hide(p->bokehBlades);
    hide(p->bladeRotation);
    // Motion blur
    hide(p->motionBlur);
    hide(p->shutterTime);
    hide(p->shutterPosition);
}

void
CyclesRender::onInputChanged(int inputNo)
{
    if (inputNo != 3) return;
    refreshSettingsInfo();      // hides the overridden knobs, shows what the settings node sets
}

void
CyclesRender::refreshSettingsInfo()
{
    KnobStringPtr k = _imp->settingsInfo.lock();
    if (!k) {
        return;
    }
    EffectInstancePtr se = skipDots( getInput(3) );
    const CyclesRenderSettings* settings = dynamic_cast<const CyclesRenderSettings*>( se.get() );
    setSettingsKnobsSecret(_imp.get(), settings != nullptr);
    if (settings) {
        k->setValue( "From " + se->getNode()->getLabel() + ": " + settings->describe( getCurrentTime() ) );
    }
    k->setSecret(!settings);
}

void
CyclesRender::refreshLensKnobs()
{
    const KnobChoicePtr m = _imp->lensModel.lock();
    if (!m) {
        return;
    }
    const std::string id = m->getActiveEntry().id;
    const bool real = !id.empty() && id != "thin";
    _imp->lensFile.lock()->setSecret(id != "file");
    _imp->lensColour.lock()->setSecret(!real);
    _imp->lensVignetting.lock()->setSecret(!real);
}

void
CyclesRender::onKnobsLoaded()
{
    refreshLensKnobs();
    refreshSettingsInfo();
}

// Inputs reconnected while a project loads don't call onInputChanged; metadata is refreshed once the
// graph is complete, so the settings line (and hidden knobs) are set up here too.
void
CyclesRender::onMetadataRefreshed(const NodeMetadata& /*metadata*/)
{
    if ( QThread::currentThread() == qApp->thread() ) {
        refreshSettingsInfo();
    }
}

NATRON_NAMESPACE_EXIT

#include "moc_CyclesRender.cpp"
