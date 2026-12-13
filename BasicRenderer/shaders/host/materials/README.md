# BasicRenderer's implementations of the materials module's HLSL host interfaces

Registered as the `MaterialsHost/` include prefix (`materials::kHostShaderPrefix`, `src/Integrations/BrModuleShaderRoots.cpp`).
The module's shaders (`Plugins/Materials/shaders/`, staged as `MaterialsShaders/`) include these files under that prefix
([the module plan](../../../../docs/material/Materials_Module_Plan.md), stages 6 to 8):

| File | Interface (module header) | What BasicRenderer provides |
|---|---|---|
| `materials_classify.hlsli` | classification (`materialClassification.hlsli`, `materialClassify.hlsl`) | `MaterialsHostClassifyExtent` and `MaterialsHostClassifyPixel`: a visibility pixel's bin (its cluster's compile-flag slot), skipping empty and external (grass) pixels; a material table row bound to a compiled program goes to the program's bin (its row record's binding, `include/materials/materialRowRecord.hlsli`) |
| `materials_program_host.hlsli`, `materials_program_pixel.hlsli` | compiled programs (`materialProgram.hlsli`, `materialProgramEvaluation.hlsli`; [Materials_Program_Bins.md](../../../../docs/material/Materials_Program_Bins.md)) | The program host (CLod's visibility sample with world derivatives, the sample's instance row and stable scene id over the module's program tables (`MATERIALS_PROGRAM_STORAGE_MODULE`), UV set 0 for glints without a coordinate, procedural fixture textures, texture descriptors through texture streaming, the input ids from the module's generated `materialInputIds.hlsli`, the two-sided flip `MaterialsHostTwoSidedFlip`) and the program bin's pixel resolve (the binding, the instance, the identity's indices) and the identity hook `MaterialsHostWriteSurfaceIdentity`, which reads the pixel's record from those indices after the evaluation, so nothing of it is held across the program's sampling |
| `demo_surface_nodes.hlsli` | (demo content, not an interface) | The demo's custom surface node `DemoStripes` (OP7.2; `Scripting/Scenarios/Materials/custom_surface.mtlx`'s `demo_stripes`, scenario `CustomSurface.cs`): its node definition names this file under the `MaterialsHost/` prefix, so programs that use it include it |
| `materials_program_binding.hlsli` | (host only) | A material table row's program binding and instance (its row record's `binding` and `proxyRow`, `include/materials/materialRowRecord.hlsli`), shared by classification, the program bins, the blended forward bucket and the path tracer's program hits |
| `terrain_surface_node.hlsli` | (custom nodes, not an interface) | The terrain program's nodes (OP7.2): `ND_terrain_surface`, `ND_terrain_height` and `ND_terrain_occlusion`, the Function providers BasicRenderer registers (`BrMaterialPrograms.cpp` `ContentProgramProviders`) for the terrain graph (`MaterialDescriptionGraph.cpp` `BuildTerrainMaterialGraph`). The surface node evaluates the terrain module's `TerrainEvaluateSurface` once per sample, with the host's parts: the tangent-plane position gradients on a raster pixel, the Reyes patch's RVT normal blend, CLod's normal spread, the record's per-pixel flags (`g_brSurfaceIdentityFlags`) and, in the bin's debug variant (`BR_MATERIALS_HOST_DEBUG_VIEWS`), the terrain and RVT debug views (`include/canonicalSurfaceDebug.hlsli`) |
| `materials_surface.hlsli` | the surface writes (`materialProgramEvaluation.hlsli`, `materialSurfaceWrite.hlsli`) | `MaterialsHostSurfaceWriteTargets`: the contributor write's targets alone (`materialSurfaceWrite.hlsli`, `materials.surface.write`); `MaterialsHostSurfaceView`: the view direction at a pixel; `MaterialsHostSurfaceIdentity` (the two indices a record is read from) and `BrWriteSurfaceIdentityRecord`: the record's write, with the per-pixel flags a host node sets (`g_brSurfaceIdentityFlags`, the terrain's glint and metallic bits) |

The debug views (`include/materials/materialDebugViews.hlsli`) and texture streaming (`include/materialTextureStreaming.hlsli`)
are private host code: the module's `materialDebug.hlsli` only encodes values, and programs reach textures through the program
host.

Every evaluated bin is a compiled program's: the terrain's host-written evaluation (`materials_evaluation.hlsli`, with
`terrainSurfaceWrite.hlsli`) went in OP7.2, when terrain became a program. The input evaluation from a material's OpenPBR rows (`materialInputs.hlsli`, with its
host file `materials_inputs.hlsli` and `materials.geometry.v1`) went in stage 14d
([Materials_Cutover.md](../../../../docs/material/Materials_Cutover.md)): content evaluates through its compiled program.
