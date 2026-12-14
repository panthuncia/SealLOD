#ifndef MATERIALS_OVERLAY_ROOT_CONSTANTS_H
#define MATERIALS_OVERLAY_ROOT_CONSTANTS_H

// The screen overlay's constants (Materials_Overhaul_Plan.md §7, OP7.5; MaterialEvaluation.h Stage::Overlay): the per-pixel
// overlay target, which the Overlay stage accumulates program evaluations into and the Compose stage composes over the stored
// surface (overlayLayers.hlsli), and the layer the Overlay stage's step accumulates (materialOverlayAccumulate.hlsl). Shared by C++
// (Materials/RootConstants/) and HLSL (staged as MaterialsShaders/include/). MaterialEvaluation.cpp writes them; a host keeps its own
// constants clear of kMaterialsOverlayRootConstantMask (64 bits: the slots are past 31).

#ifdef __cplusplus
#include <cstdint>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
using enum org::modules::abi::MiscUintRootConstant;
#endif

// The overlay target's descriptor index (the Overlay stage's UAV, the Compose stage's SRV).
#define MATERIALS_OVERLAY_TARGET UintRootConstant20
// The Overlay stage's layer: rows 0-2 of its world-to-layer transform (3x4, row-major, as float bits: the layer is the unit box
// centred on the origin, projected along its z), its instance row, operator (0 MixOver, 1 LayerOver), weight and LayerOver
// thickness (float bits).
#define MATERIALS_OVERLAY_LAYER_M00 UintRootConstant21
#define MATERIALS_OVERLAY_LAYER_M01 UintRootConstant22
#define MATERIALS_OVERLAY_LAYER_M02 UintRootConstant23
#define MATERIALS_OVERLAY_LAYER_M03 UintRootConstant24
#define MATERIALS_OVERLAY_LAYER_M10 UintRootConstant25
#define MATERIALS_OVERLAY_LAYER_M11 UintRootConstant26
#define MATERIALS_OVERLAY_LAYER_M12 UintRootConstant27
#define MATERIALS_OVERLAY_LAYER_M13 UintRootConstant28
#define MATERIALS_OVERLAY_LAYER_M20 UintRootConstant29
#define MATERIALS_OVERLAY_LAYER_M21 UintRootConstant30
#define MATERIALS_OVERLAY_LAYER_M22 UintRootConstant31
#define MATERIALS_OVERLAY_LAYER_M23 UintRootConstant32
#define MATERIALS_OVERLAY_LAYER_ROW UintRootConstant33
#define MATERIALS_OVERLAY_LAYER_OP UintRootConstant34
#define MATERIALS_OVERLAY_LAYER_WEIGHT UintRootConstant35
#define MATERIALS_OVERLAY_LAYER_THICKNESS UintRootConstant36

#ifdef __cplusplus
inline constexpr std::uint32_t kMaterialsOverlayFirstRootConstant = MATERIALS_OVERLAY_TARGET;
inline constexpr std::uint32_t kMaterialsOverlayLayerFirstRootConstant = MATERIALS_OVERLAY_LAYER_M00;
inline constexpr std::uint32_t kMaterialsOverlayRootConstantCount = 17u;
inline constexpr std::uint64_t kMaterialsOverlayRootConstantMask = ((std::uint64_t{ 1 } << kMaterialsOverlayRootConstantCount) - 1u)
	<< kMaterialsOverlayFirstRootConstant;
#endif

#endif // MATERIALS_OVERLAY_ROOT_CONSTANTS_H
