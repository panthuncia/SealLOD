#ifndef CLOD_ASSEMBLY_HLSLI
#define CLOD_ASSEMBLY_HLSLI

// CLod's merge-hierarchy assembly code (docs/merge_hierarchies.md): material palettes (clodMaterialPalette.hlsli) and
// assembly transform composition (clodAssemblyTransforms.hlsli). Both read CLod's own tables and reach host data only
// through host/clod_scene.hlsli. The host's scene implementation includes the two parts itself, each at the point its
// text has always had in the preprocessed output (the engine numbers descriptor slots by first appearance), so including
// this header after host/clod_scene.hlsli adds nothing; it names the unit CLod owns.

#include "host/clod_scene.hlsli"
#include "include/clod/clodMaterialPalette.hlsli"
#include "include/clod/clodAssemblyTransforms.hlsli"

#endif // CLOD_ASSEMBLY_HLSLI
