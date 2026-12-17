#pragma once

#include <rhi.h>

namespace org { class PixelBuffer; }

enum class UpscalingMode {
    None,
    FSR3,
    DLSS,
    DLSSRayReconstruction
};

static constexpr const char* UpscalingModeNames[] = {
    "None",
    "FSR3",
    "DLSS",
    "DLSS Ray Reconstruction",
};
// Modes the upscaling combo always offers. Ray Reconstruction is excluded: the
// menu offers it separately, and only when the adapter supports it.
static constexpr int UpscalingModeCount = static_cast<int>(UpscalingMode::DLSSRayReconstruction);

// One texture an upscaler evaluation reads or writes, as the upscaling pass declared it. The object gives only its description
// (size, format, mips); its backing and views are this run's, resolved through the pass's declaration when it records. An
// evaluation never reads the object's current backing: the pass records at execution, and an attach may place the graph's
// transients again while a run is queued (D117).
struct UpscalingTexture {
    const org::PixelBuffer* description = nullptr;
    rhi::Resource resource{};
    rhi::DescriptorSlot view{};      // an input's shader-resource view; the output's shader-visible unordered-access view (Vulkan)
    rhi::DescriptorSlot clearView{}; // the output's non-shader-visible unordered-access view, where declared for a clear
    explicit operator bool() const { return description != nullptr; }
};

// The guides are read only by DLSSRayReconstruction and are empty in other modes.
struct UpscalingInputs {
    UpscalingTexture color;
    UpscalingTexture output;
    UpscalingTexture depth;
    UpscalingTexture motionVectors;
    UpscalingTexture diffuseAlbedo;
    UpscalingTexture specularAlbedo;
    UpscalingTexture normalRoughness;
    UpscalingTexture specularHitDistance;
    // An extension's reactive mask (a module's, through IUpscalerHintsService), or empty.
    UpscalingTexture reactiveMask;
};

enum class UpscaleQualityMode {
    DLAA,
	//UltraQuality, // DLSS UltraQuality returns a resolution of 0? What is this?
    Quality,
    Balanced,
    Performance,
    UltraPerformance
};

static constexpr const char* UpscaleQualityModeNames[] = {
    "DLAA",
    //"UltraQuality",
    "Quality",
    "Balanced",
    "Performance",
    "UltraPerformance"
};
static constexpr int UpscaleQualityModeCount = sizeof(UpscaleQualityModeNames) / sizeof(UpscaleQualityModeNames[0]);

