#pragma once

#include <ORGModuleServices/Modules/ModuleRootAbi.h>

// The pass constant slots by the names the transparency module's root-constant headers use (OIT/RootConstants/*.h:
// #define CLOD_AVBOIT_..._DESCRIPTOR_INDEX UintRootConstant2). Those headers are shared with HLSL, where the names are global,
// so they are global here too: the module ABI's.
using enum org::modules::abi::MiscUintRootConstant;
