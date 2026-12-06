#pragma once

#include <ORGModuleServices/Modules/ModuleRootAbi.h>

// The pass constant slots by the names the VSM's root-constant headers use (shaders/PerPassRootConstants/vsm*.h and
// clodVirtualShadow*.h: #define CLOD_VIRTUAL_SHADOW_..._COUNT UintRootConstant3). Those headers are shared with HLSL, where
// the names are global, so they are global here too: the module ABI's, the same ones a host that names them takes.
using enum org::modules::abi::MiscUintRootConstant;
