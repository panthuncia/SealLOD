# BasicRenderer's implementations of the materials module's HLSL host interfaces

Registered as the `MaterialsHost/` include prefix (`materials::kHostShaderPrefix`, `src/Integrations/BrModuleShaderRoots.cpp`).
The module's shaders (`Plugins/Materials/shaders/`, staged as `MaterialsShaders/`) include these files under that prefix
([the module plan](../../../../docs/material/Materials_Module_Plan.md), stages 6 to 8):

| File | Interface (module header) | What BasicRenderer provides |
|---|---|---|
| `materials_classify.hlsli` | classification (`materialClassification.hlsli`, `materialClassify.hlsl`) | `MaterialsHostClassifyExtent` and `MaterialsHostClassifyPixel`: a visibility pixel's bin (its cluster's compile-flag slot), skipping empty and external (grass) pixels; a material table row bound to a compiled program goes to the program's bin (its row record's binding, `include/materials/materialRowRecord.hlsli`) |
| `materials_program_host.hlsli`, `materials_program_pixel.hlsli` | compiled programs (`materialProgram.hlsli`, `materialProgramEvaluation.hlsli`; [Materials_Program_Bins.md](../../../../docs/material/Materials_Program_Bins.md)) | The program host (CLod's visibility sample with world derivatives, the sample's instance row and stable scene id over the module's program tables (`MATERIALS_PROGRAM_STORAGE_MODULE`), UV set 0 for glints without a coordinate, procedural fixture textures, texture descriptors through texture streaming, the input ids from the module's generated `materialInputIds.hlsli`, the two-sided flip `MaterialsHostTwoSidedFlip`) and the program bin's pixel resolve (the binding, the instance, the identity) |
| `materials_program_binding.hlsli` | (host only) | A material table row's program binding and instance (its row record's `binding` and `proxyRow`, `include/materials/materialRowRecord.hlsli`), shared by classification, the program bins, the blended forward bucket and the path tracer's program hits |
| `materials_evaluation.hlsli` | host-written evaluation (`materialEvaluation.hlsli`, `materialEvaluate.hlsl`): terrain only (`PSO_TERRAIN`) | `MaterialsHostResolvePixel` (CLod's visibility fetch and the terrain's surface over it), the surface write (`MATERIALS_HOST_SURFACE_WRITE`: `include/materials/terrainSurfaceWrite.hlsli`, with the module's `materialHostSurfaceWrite.hlsli`) and `MaterialsHostFinishPixel` (the debug views) |
| `materials_surface.hlsli` | the surface writes (`materialHostSurfaceWrite.hlsli`, `materialProgramEvaluation.hlsli`, `materialSurfaceWrite.hlsli`) | `MaterialsHostSurfaceWriteTargets`: the contributor write's targets alone (`materialSurfaceWrite.hlsli`, `materials.surface.write`); `MaterialsHostSurfaceView`: the view direction at a pixel |

The debug views (`include/materials/materialDebugViews.hlsli`) and texture streaming (`include/materialTextureStreaming.hlsli`)
are private host code: the module's `materialDebug.hlsli` only encodes values, and programs reach textures through the program
host.

The evaluation pass calls `MaterialsHostResolvePixel` rather than a separate geometry load, because the surface steers the fetch
(its displacement path and derivatives). The input evaluation from a material's OpenPBR rows (`materialInputs.hlsli`, with its
host file `materials_inputs.hlsli` and `materials.geometry.v1`) went in stage 14d
([Materials_Cutover.md](../../../../docs/material/Materials_Cutover.md)): content evaluates through its compiled program.
