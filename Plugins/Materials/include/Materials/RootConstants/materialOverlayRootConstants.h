#ifndef MATERIALS_OVERLAY_ROOT_CONSTANTS_H
#define MATERIALS_OVERLAY_ROOT_CONSTANTS_H

// The compose stages' constants (Materials_Overhaul_Plan.md §7, OP7.6; MaterialEvaluation.h Stage::Compose). Shared by C++
// (Materials/RootConstants/) and HLSL (staged as MaterialsShaders/include/). MaterialEvaluation.cpp writes them; a host keeps its own
// constants clear of kMaterialsOverlayRootConstantMask (64 bits: the slot is past 31). (OP7.5's screen overlay target and layer
// constants, slots 20-36, went with the screen overlay in OP7.6.)

#ifdef __cplusplus
#include <cstdint>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
using enum org::modules::abi::MiscUintRootConstant;
#endif

// The compose lists (OP7.6; MaterialEvaluation.h Options::compose, include/composeList.hlsli), in the stages that touch them (Reset,
// PixelList, Compose, ComposeForm): MATERIALS_COMPOSE_LISTS_ON, the classification clears the commands and lists its pixels to
// compose.
#define MATERIALS_COMPOSE_FLAGS UintRootConstant37
#define MATERIALS_COMPOSE_LISTS_ON 1u

#ifdef __cplusplus
inline constexpr std::uint32_t kMaterialsOverlayFirstRootConstant = MATERIALS_COMPOSE_FLAGS;
inline constexpr std::uint32_t kMaterialsOverlayRootConstantCount = 1u;
inline constexpr std::uint64_t kMaterialsOverlayRootConstantMask = ((std::uint64_t{ 1 } << kMaterialsOverlayRootConstantCount) - 1u)
	<< kMaterialsOverlayFirstRootConstant;
#endif

#endif // MATERIALS_OVERLAY_ROOT_CONSTANTS_H
