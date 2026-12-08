#ifndef SLAB_TEMPLATES_HLSLI
#define SLAB_TEMPLATES_HLSLI

// Program templates (docs/material/Slab_Implementation_Plan.md P2.6, decision D4): the fixed surface shapes a compiled
// program takes, numbered as SlabCore's ProgramTemplate (SlabProgram.h). A shader compiled for one template sizes the
// composer to it, so its loops run exactly that template's node count and its arrays hold nothing more:
//
//   SLAB_TEMPLATE_SINGLE           Slab
//   SLAB_TEMPLATE_SINGLE_COVERAGE  Weight(Slab)
//   SLAB_TEMPLATE_MIX2             W?(Mix(W?(Slab), W?(Slab)))
//   SLAB_TEMPLATE_LAYER            W?(Layer(W?(Slab), W?(Slab)))
//   SLAB_TEMPLATE_LAYER_MIX2       W?(Layer(W?(Slab), W?(Mix(W?(Slab), W?(Slab)))))
//   SLAB_TEMPLATE_LAYER2           W?(Layer(W?(Slab), W?(Layer(W?(Slab), W?(Slab)))))
//
// Node counts below are the largest instance of each shape, every optional Weight present. The compiler's tier pass
// (SlabCompiler.h) guarantees a program matches its template; nodes are in topological order with the root last.
// Define SLAB_TEMPLATE before including this file; without it the composer keeps its general maximums.

#include "MaterialsShaders/include/slabTemplateIds.hlsli"

#if defined(SLAB_TEMPLATE)
#if SLAB_TEMPLATE == SLAB_TEMPLATE_SINGLE
#define SLAB_MAX_NODES 1
#define SLAB_MAX_SLABS 1
#define SLAB_MAX_COVERS 1
#elif SLAB_TEMPLATE == SLAB_TEMPLATE_SINGLE_COVERAGE
#define SLAB_MAX_NODES 2
#define SLAB_MAX_SLABS 1
#define SLAB_MAX_COVERS 1
#elif SLAB_TEMPLATE == SLAB_TEMPLATE_MIX2
#define SLAB_MAX_NODES 6
#define SLAB_MAX_SLABS 2
#define SLAB_MAX_COVERS 1
#elif SLAB_TEMPLATE == SLAB_TEMPLATE_LAYER
#define SLAB_MAX_NODES 6
#define SLAB_MAX_SLABS 2
#define SLAB_MAX_COVERS 1
#elif SLAB_TEMPLATE == SLAB_TEMPLATE_LAYER_MIX2
#define SLAB_MAX_NODES 10
#define SLAB_MAX_SLABS 3
#define SLAB_MAX_COVERS 1
#elif SLAB_TEMPLATE == SLAB_TEMPLATE_LAYER2
#define SLAB_MAX_NODES 10
#define SLAB_MAX_SLABS 3
#define SLAB_MAX_COVERS 2
#else
#error "unknown SLAB_TEMPLATE"
#endif
#endif

#include "MaterialsShaders/include/slabCompose.hlsli"

#endif // SLAB_TEMPLATES_HLSLI
