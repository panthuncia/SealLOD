// SPECULAR_IBL_CLASS (SpecularIBLPass): two draws, each lighting the pixels of one class and discarding the rest. 2: the simple
// class, with the one-closure surface (FORM_SURFACE_CLASS 2); 4: the complex classes, with the any-class surface. Each pixel
// adds once. Undefined: one draw lights every pixel.
#if defined(SPECULAR_IBL_CLASS) && SPECULAR_IBL_CLASS == 2
#define FORM_SURFACE_CLASS 2
#endif
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "fullscreenVS.hlsli"
#include "include/IBL.hlsli"
#include "include/utilities.hlsli"
#include "include/debugPayload.hlsli"
// Stored pixels (storage layout 7, any lighting class) through the shared closure API; SpecularIBLPass declares
// Materials::Slab::*, the surface and the prefiltered cubemaps.
#include "include/slab/slabLighting.hlsli"
#include "include/slab/formSurface.hlsli"

// UintRootConstant0 is screen-space reflection SRV
// UintRootConstan1 is depth texture SRV
float4 PSMain(FULLSCREEN_VS_OUTPUT input) : SV_Target
{
#if defined(SPECULAR_IBL_CLASS)
    if ((MaterialsClassifyHeader(FormSurfaceHeader(uint2(input.position.xy))) > MATERIALS_LIGHTING_SIMPLE) != (SPECULAR_IBL_CLASS != 2))
    {
        discard;
        return 0.0f.xxxx;
    }
#endif
    float2 texCoord = input.uv;
    
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    uint2 screenRes = float2(perFrameBuffer.screenResX, perFrameBuffer.screenResY);
    texCoord.y = 1.0f - texCoord.y;

    uint2 screenAddress = (uint2) (texCoord * screenRes);
    
    Texture2D<float4> screenSpaceReflection = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PostProcessing::ScreenSpaceReflections)];
    float3 reflectionColor = screenSpaceReflection[screenAddress].xyz;
    
    // Basically another deferred pass
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    Camera mainCamera = cameras[perFrameBuffer.mainCameraIndex];
    
    Texture2D<float> depthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::DepthTexture)];
    float depth = depthTexture[input.position.xy];
    
    float linearZ = unprojectDepth(depth, mainCamera.zNear, mainCamera.zFar);
    
    float2 pixel = input.position.xy;
    //float2 uv = (pixel) / float2(perFrameBuffer.screenResX, perFrameBuffer.screenResY); // [0,1] over screen
    float2 ndc = input.uv * 2.0f - 1.0f;
    
    float4 clipPos = float4(ndc, 1.0f, 1.0f);

    // unproject back into view space:
    float4 viewPosH = mul(clipPos, mainCamera.projectionInverse);

    float3 positionVS = viewPosH.xyz * linearZ;
    //positionVS.y = -positionVS.y;
    
    float4 worldPosH = mul(float4(positionVS, 1.0f), mainCamera.viewInverse);
    float3 positionWS = worldPosH.xyz;
    
    float3 viewDirWS = normalize(mainCamera.positionWorldSpace.xyz - positionWS.xyz);
    
    // A domain pixel (layout 5, P5b.3) is its contributor's to light: no specular IBL from the generic surface model.
    const uint header = FormSurfaceHeader(uint2(input.position.xy));
    if (MaterialsHeaderIsDomain(header))
    {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }

    FragmentInfo fragmentInfo;
    GetFragmentInfoCanonicalSurface(input.position.xy, viewDirWS, positionVS, positionWS, GetRootScreenSpaceAOMode(), fragmentInfo);
    
    // A pixel the header does not cover has no closure to reflect.
    float3 specularIBL = 0.0f.xxx;
    FormSurface surface;
    if (FormSurfaceLoad(fragmentInfo, header, surface))
    {
        // The reflection sample was traced for V1 NormalRoughness, basis 0, the top visible interface (D6): the coat's
        // reflection on a coated pixel; the other closures take the prefiltered environment (MaterialsTreeGuideClosure).
        specularIBL = LightingSurfaceIBL(surface, fragmentInfo.viewWS, fragmentInfo.bentNormalWS, fragmentInfo.diffuseAmbientOcclusion,
            perFrameBuffer.activeEnvironmentIndex, false, true, true, reflectionColor.rgb).specular;
    }

    if (perFrameBuffer.outputType == OUTPUT_SPECULAR_IBL) {
        RWTexture2D<uint2> debugVisTex = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)];
        WriteDebugPixel(debugVisTex, screenAddress, PackDebugFloat3(specularIBL));
    }

    return float4(specularIBL, 1.0);
}
