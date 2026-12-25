#ifndef FORM_PERMUTATION_HLSLI
#define FORM_PERMUTATION_HLSLI

// What a lighting permutation's surfaces leave out. Include it once FORM_SURFACE_CLASS, FORM_SURFACE_EXTENSIONS and
// MATERIALS_STORED_LAYER_SCALES are settled and before anything that includes slabSurface.hlsli. Both follow from the pixels having no
// closure extensions, in a build whose registered closure kinds do not need them:
//   SLAB_SURFACE_TRANSMISSION 0            a Slab closure transmits by an Interior extension alone (OP10.5, OP10.9). The lobe was code
//                                          no pixel could reach, twice per closure, and the registers it held.
//   MATERIALS_LIGHTING_PACKED_CLOSURES 1   a stored closure is its record's four words, so lighting keeps those (surfaceLighting.hlsli).
//                                          Not in a permutation that takes simple pixels too, whose closure is not a record's.
#if defined(FORM_SURFACE_EXTENSIONS) && !FORM_SURFACE_EXTENSIONS
#define SLAB_REGISTERED_KIND_LIMITS_ONLY
#include "MaterialsKinds/slabRegisteredKinds.hlsli"
#undef SLAB_REGISTERED_KIND_LIMITS_ONLY
#if !defined(SLAB_SURFACE_TRANSMISSION) && SLAB_REGISTERED_TRANSMITTING_CLOSURE_KIND_COUNT == 0u
#define SLAB_SURFACE_TRANSMISSION 0
#endif
#if !defined(MATERIALS_LIGHTING_PACKED_CLOSURES) && SLAB_REGISTERED_CLOSURE_KIND_COUNT == 0u && defined(MATERIALS_STORED_LAYER_SCALES)
#define MATERIALS_LIGHTING_PACKED_CLOSURES 1
#endif
#endif

#endif // FORM_PERMUTATION_HLSLI
