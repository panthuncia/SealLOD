# BasicRenderer's implementations of the materials module's HLSL host interfaces

Registered as the `MaterialsHost/` include prefix (`materials::kHostShaderPrefix`, `src/Integrations/BrModuleShaderRoots.cpp`).
The module's shaders (`Plugins/Materials/shaders/`, staged as `MaterialsShaders/`) include these files under that prefix
([the module plan](../../../../docs/material/Materials_Module_Plan.md), stages 6 to 8):

| File | Interface (module header) | What BasicRenderer provides |
|---|---|---|
| `materials_textures.hlsli` | `materials.textures.v1` (`materialTextures.hlsli`) | Texture samples through texture streaming (`include/materialTextureStreaming.hlsli`): feedback, footprints, resident descriptors |
| `materials_debug.hlsli` | `materials.debug.v1` (`materialDebug.hlsli`) | The active view from `PerFrameBuffer.outputType`, written to `Builtin::DebugVisualization` |
| `materials_classify.hlsli` | classification (`materialClassification.hlsli`, `materialClassify.hlsl`) | `MaterialsHostClassifyExtent` and `MaterialsHostClassifyPixel`: a visibility pixel's bin (its cluster's compile-flag slot), skipping empty and external (grass) pixels; a material table row bound to a compiled program goes to the program's bin (`Materials::Programs::Bindings`) |
| `materials_program_host.hlsli`, `materials_program_pixel.hlsli` | compiled programs (`materialProgram.hlsli`, `materialProgramEvaluation.hlsli`; [Materials_Program_Bins.md](../../../../docs/material/Materials_Program_Bins.md)) | The program host (CLod's visibility sample with world derivatives, the instance rows, constants and spans, procedural fixture textures) and the program bin's pixel resolve (the binding, the instance, the identity) |
| `materials_evaluation.hlsli` | host-written evaluation (`materialEvaluation.hlsli`, `materialEvaluate.hlsl`): terrain only (`PSO_TERRAIN`) | `MaterialsHostResolvePixel` (CLod's visibility fetch and the terrain's surface over it), the surface write (`MATERIALS_HOST_SURFACE_WRITE`: `include/materials/terrainSurfaceWrite.hlsli`, with the module's `materialHostSurfaceWrite.hlsli`) and `MaterialsHostFinishPixel` (the debug views) |
| `materials_surface.hlsli` | the surface writes (`materialHostSurfaceWrite.hlsli`, `materialProgramEvaluation.hlsli`), the counter reset (`materialClassify.hlsl`) | `MaterialsHostSurfaceTarget`: the `Builtin::Surface` target of each module target id; `MaterialsHostSurfaceRecordCursor`: the record pool cursor alone; `MaterialsHostSurfaceView`: the view direction at a pixel |

The evaluation pass calls `MaterialsHostResolvePixel` rather than a separate geometry load, because the surface steers the fetch
(its displacement path and derivatives). The input evaluation from a material's OpenPBR rows (`materialInputs.hlsli`, with its
host file `materials_inputs.hlsli` and `materials.geometry.v1`) went in stage 14d
([Materials_Cutover.md](../../../../docs/material/Materials_Cutover.md)): content evaluates through its compiled program.
