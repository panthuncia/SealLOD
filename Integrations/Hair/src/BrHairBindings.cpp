#include "HairIntegration/BrHairBindings.h"

#include "Hair/HairExtension.h"

#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <BasicRenderer/Extensions/DynamicWindField.h>
#include <BasicRenderer/Extensions/FrameEpochs.h>
#include <CLod/Runtime/CLodAnchors.h>

#include <string>

namespace br::hair {

org::ModuleBindings MakeBrHairBindings()
{
    org::ModuleBindings bindings;
    bindings.resources = {
        { kHairOpaqueVisibility, std::string(Builtin::PrimaryCamera::VisibilityTexture) },
        { kHairSceneColor, std::string(Builtin::Color::HDRColorTarget) },
        { kHairSceneMotion, std::string(Builtin::Surface::Motion) },
        { kHairProjectedDepth, std::string(Builtin::PrimaryCamera::ProjectedDepthTexture) },
        { kHairPresentation, std::string(Builtin::PresentationColor) },
        // What BasicRenderer's hair.view.v1, hair.scene.v1 and hair.surface.read.v1 read (shaders/hair*.v1.hlsli).
        { kHairCameras, std::string(Builtin::CameraBuffer) },
        { kHairFrame, std::string(Builtin::PerFrameBuffer) },
        { kHairInstanceTransforms, std::string(Builtin::PerObjectBuffer) },
        { kHairSkinningInstances, std::string(Builtin::SkeletonResources::SkinningInstanceInfo) },
        { kHairBoneMatrices, std::string(Builtin::SkeletonResources::BoneTransforms) },
        { kHairLinearDepth, std::string(Builtin::PrimaryCamera::LinearDepthMap) },
        { kHairDeviceDepth, std::string(Builtin::Surface::DeviceDepth) },
        { kHairNormalRoughness, std::string(Builtin::Surface::NormalRoughness) },
        // The ProceduralWind plugin's field, when it is in the graph.
        { kHairWindFrameState, br::extensions::DynamicWindFrameStateResourceName },
        { kHairWindFieldSlice0, br::extensions::DynamicWindFieldSlice0ResourceName },
        { kHairWindFieldSlice1, br::extensions::DynamicWindFieldSlice1ResourceName },
    };
    // The passes hair placed itself against before it was a module. The CLod ones are CLod's exported anchors' passes.
    bindings.anchors = {
        { "vis.before-culling", std::string(clod::CLodAnchorPassName(clod::kAnchorBeforeCulling)) },
        { "vis.streaming-begin", std::string(clod::CLodAnchorPassName(clod::kAnchorStreamingBegin)) },
        { "vis.after-material-histogram", "MaterialHistogramPass" },
        { "vis.before-material-evaluation", "EvaluateMaterialGroupsPass" },
        { "vis.after-material-evaluation", "EvaluateMaterialGroupsPass" },
        { "vis.after-depth-copy", std::string(clod::CLodAnchorPassName(clod::kAnchorAfterDepthCopy)) },
        // The renderer's phase-2 depth pyramid (br::render::kDepthPyramidPhase2PassName), which reduces the depth hair writes.
        { "vis.before-depth-downsample", "DepthPyramid::Phase2" },
        { "shading.after-lighting", "DeferredShadingPass" },
        { "shading.after-ssr", "Screen-Space Reflections Pass" },
        { "shading.after-ssr-composite", "Specular IBL & SSR Composite Pass" },
        { "shading.after-rtr", "Ray Traced Reflections Pass" },
        { "shading.after-rtr-composite", "Specular IBL & RT Reflections Composite Pass" },
        { "post.after-tonemap", "TonemappingPass" },
    };
    bindings.epochs = {
        { "visibility", br::render::kVisibilityEpoch },
        { "shading", br::render::kShadingEpoch },
        { "overlay", br::render::kOverlayEpoch },
    };
    return bindings;
}

} // namespace br::hair
