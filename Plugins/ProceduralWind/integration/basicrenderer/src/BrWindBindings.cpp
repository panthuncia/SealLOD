#include "ProceduralWindIntegration/BrWindBindings.h"

#include "ProceduralWind/ProceduralWindExtension.h"

#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <BasicRenderer/Extensions/FrameEpochs.h>

#include <ORGClusterLOD/Runtime/CLodAnchors.h>

#include <string>

namespace br::wind {

org::ModuleBindings MakeBrWindBindings()
{
    org::ModuleBindings bindings;
    bindings.resources = {
        // Imports.
        { kWindInSkinningInstances, std::string(Builtin::SkeletonResources::SkinningInstanceInfo) },
        { kWindInBonePalette, std::string(Builtin::SkeletonResources::BoneTransforms) },
        { kWindInInverseSkinPalette, std::string(Builtin::SkeletonResources::InverseSkinMatrices) },
        { kWindInInverseBindMatrices, std::string(Builtin::SkeletonResources::InverseBindMatrices) },
        { kWindInSkinnedPlacements, std::string(Builtin::SkinnedAssemblyPlacements) },
        { kWindInActiveSkinnedPlacements, std::string(Builtin::ActiveSkinnedAssemblyPlacements) },
        { kWindInLinearDepth, std::string(Builtin::PrimaryCamera::LinearDepthMap) },
        { kWindInInstanceDrawRecords, std::string(Builtin::InstanceDrawRecordBuffer) },
        { kWindInPerMeshInstances, std::string(Builtin::PerMeshInstanceBuffer) },
        { kWindInPresentation, std::string(Builtin::PresentationColor) },
        { kWindInInstanceTransforms, std::string(Builtin::PerInstanceTransformBuffer) },
        { kWindInCameras, std::string(Builtin::CameraBuffer) },
        { kWindInFrame, std::string(Builtin::PerFrameBuffer) },
        // Exports: the names the renderer's readers used before wind was a module.
        { kWindFieldSlice0, DynamicWindFieldSlice0ResourceName },
        { kWindFieldSlice1, DynamicWindFieldSlice1ResourceName },
        { kWindFrameState, DynamicWindFrameStateResourceName },
        { kWindVisibleSkeletons, DynamicWindVisibleSkeletonsResourceName },
        { kWindVisibleSkeletonCounter, DynamicWindVisibleSkeletonCounterResourceName },
        { kWindVisibleSkeletonMembership, DynamicWindVisibleSkeletonMembershipResourceName },
    };
    // The passes wind placed itself against before it was a module. The CLod ones are CLod's exported anchors' passes.
    bindings.anchors = {
        { "vis.before-culling", std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorBeforeCulling)) },
        { "vis.after-early-depth-downsample", "DepthPyramid::Phase1" }, // br::render::kDepthPyramidPhase1PassName
        { "vis.before-late-culling", std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorBeforeLateCulling)) },
        { "vis.before-shadow-culling", std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorBeforeShadowCulling)) },
        { "post.after-tonemap", "TonemappingPass" },
    };
    bindings.epochs = {
        { "visibility", br::render::kVisibilityEpoch },
        { "overlay", br::render::kOverlayEpoch },
    };
    return bindings;
}

} // namespace br::wind
