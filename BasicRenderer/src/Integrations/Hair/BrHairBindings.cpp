#include "Integrations/Hair/BrHairBindings.h"

#include "ORGHair/HairExtension.h"

#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <BasicRenderer/Extensions/DynamicWindField.h>
#include <BasicRenderer/Extensions/FrameEpochs.h>
#include <ORGClusterLOD/Runtime/CLodAnchors.h>

#include <string>

namespace br::render {

org::ModuleBindings MakeBrHairBindings()
{
    org::ModuleBindings bindings;
    bindings.resources = {
        { org::hair::kHairOpaqueVisibility, std::string(Builtin::PrimaryCamera::VisibilityTexture) },
        { org::hair::kHairSceneColor, std::string(Builtin::Color::HDRColorTarget) },
        { org::hair::kHairSceneMotion, std::string(Builtin::Surface::Motion) },
        { org::hair::kHairProjectedDepth, std::string(Builtin::PrimaryCamera::ProjectedDepthTexture) },
        { org::hair::kHairPresentation, std::string(Builtin::PresentationColor) },
        // What BasicRenderer's hair.view, hair.scene and hair.surface.read read (shaders/hair*.hlsli).
        { org::hair::kHairCameras, std::string(Builtin::CameraBuffer) },
        { org::hair::kHairFrame, std::string(Builtin::PerFrameBuffer) },
        { org::hair::kHairInstanceTransforms, std::string(Builtin::PerObjectBuffer) },
        { org::hair::kHairSkinningInstances, std::string(Builtin::SkeletonResources::SkinningInstanceInfo) },
        { org::hair::kHairBoneMatrices, std::string(Builtin::SkeletonResources::BoneTransforms) },
        { org::hair::kHairLinearDepth, std::string(Builtin::PrimaryCamera::LinearDepthMap) },
        { org::hair::kHairDeviceDepth, std::string(Builtin::Surface::DeviceDepth) },
        { org::hair::kHairNormalRoughness, std::string(Builtin::Surface::NormalRoughness) },
        // The ProceduralWind plugin's field, when it is in the graph.
        { org::hair::kHairWindFrameState, br::extensions::DynamicWindFrameStateResourceName },
        { org::hair::kHairWindFieldSlice0, br::extensions::DynamicWindFieldSlice0ResourceName },
        { org::hair::kHairWindFieldSlice1, br::extensions::DynamicWindFieldSlice1ResourceName },
    };
    // The passes hair placed itself against before it was a module. The CLod ones are CLod's exported anchors' passes.
    bindings.anchors = {
        { "vis.before-culling", std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorBeforeCulling)) },
        { "vis.streaming-begin", std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorStreamingBegin)) },
        { "vis.after-material-histogram", "MaterialHistogramPass" },
        { "vis.before-material-evaluation", "EvaluateMaterialGroupsPass" },
        { "vis.after-material-evaluation", "EvaluateMaterialGroupsPass" },
        { "vis.after-depth-copy", std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorAfterDepthCopy)) },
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

} // namespace br::render
