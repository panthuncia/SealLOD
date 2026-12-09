# BasicRenderer's implementations of the materials module's HLSL host interfaces

Registered as the `MaterialsHost/` include prefix (`materials::kHostShaderPrefix`, `src/Integrations/BrModuleShaderRoots.cpp`).
The module's shaders (`Plugins/Materials/shaders/`, staged as `MaterialsShaders/`) include these files under that prefix
([the module plan](../../../../docs/material/Materials_Module_Plan.md), stages 6 to 8):

| File | Interface (module header) | What BasicRenderer provides |
|---|---|---|
| `materials_textures.hlsli` | `materials.textures.v1` (`materialTextures.hlsli`) | Texture samples through texture streaming (`include/materialTextureStreaming.hlsli`): feedback, footprints, resident descriptors |
| `materials_debug.hlsli` | `materials.debug.v1` (`materialDebug.hlsli`) | The active view from `PerFrameBuffer.outputType`, written to `Builtin::DebugVisualization` |
| `materials_inputs.hlsli` | rows and frame (`materialInputs.hlsli`) | The OpenPBR and slab rows, the frame's camera position and parallax settings, and the row types and helpers the material table publishes |
| `materials_classify.hlsli` | classification (`materialClassification.hlsli`, `materialClassify.hlsl`) | `MaterialsHostClassifyExtent` and `MaterialsHostClassifyPixel`: a visibility pixel's bin (its cluster's compile-flag slot), skipping empty and external (grass) pixels; a material table row bound to a compiled program goes to the program's bin (`Materials::Programs::Bindings`) |
| `materials_program_host.hlsli`, `materials_program_pixel.hlsli` | compiled programs (`materialProgram.hlsli`, `materialProgramEvaluation.hlsli`; [Materials_Program_Bins.md](../../../../docs/material/Materials_Program_Bins.md)) | The program host (CLod's visibility sample with world derivatives, the instance rows, constants and spans, procedural fixture textures) and the program bin's pixel resolve (the binding, the instance, the identity) |
| `materials_evaluation.hlsli` | evaluation (`materialEvaluation.hlsli`, `materialEvaluate.hlsl`) | `MaterialsHostResolvePixel` (CLod's visibility fetch and the material evaluation over it) and `MaterialsHostFinishPixel` (the debug views) |
| `materials_surface.hlsli` | the surface write (`materialSurfaceWrite.hlsli`), the counter reset (`materialClassify.hlsl`) | `MaterialsHostSurfaceTarget`: the `Builtin::Surface` target of each module target id; `MaterialsHostSurfaceRecordCursor`: the record pool cursor alone; `MaterialsHostSurfaceView`: the view direction at a pixel |

`materials.geometry.v1` (`materialGeometry.hlsli`) has no file here: CLod's resolve builds the `MaterialGeometrySample` and
calls `MaterialEvaluateAtGeometry` itself. The evaluation pass calls `MaterialsHostResolvePixel` rather than a separate geometry
load, because the material steers the fetch (its compile flags pick the UV sets and the displacement path).
