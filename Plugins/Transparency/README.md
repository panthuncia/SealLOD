# ORGTransparency

Order-independent transparency for OpenRenderGraph hosts: adaptive volumetric order-independent transparency (AVBOIT), around
the transparent raster of any geometry provider.

- `ORGTransparency::Contract` (header-only, `include/OIT/`): what a geometry provider draws its transparent fragments through.
  - the phases its raster passes go between (`OitAnchors.h`);
  - the module's resources it declares by name, and the host resources the module imports (`OitResourceNames.h`);
  - the shader interface ids (`OitShaderInterfaces.h`);
  - the AVBOIT GPU layouts (`OitAvboitTypes.h`).
- `ORGTransparency::Avboit`: the AVBOIT graph extension (`OIT/OitAvboitExtension.h`). It owns the module's resources and
  provides them by name. It emits the screen-space passes around the provider's three phases: setup and adaptive fit,
  occupancy histogram and depth warp, transmittance integration and early depth, and the resolve into the host's colour.
- `ORGTransparency::Samples`: a provider that is not CLod (`OIT/Samples/OitSampleSpheres.h`), a ring of ray-traced glass
  spheres drawn only through the contract.

The host gives the extension, through `OitAvboitOptions`:

- a module host whose `IModulePipelineService` the passes declare their pipelines through;
- the render size;
- whether a build composites through AVBOIT;
- the primary view's depth range;
- the insert points of its tail and composite;
- optionally, a callback for its diagnostics.

The host binds the imported resources (`oit::in`) to its own with `org::ModuleBindings`.

## Shaders

The host compiles the shaders at run time. `oit_stage_module_shaders(<target> <dir>)` stages them into `<dir>`, which the host
registers as the `OitShaders/` include prefix:

| Staged at | Contents |
|---|---|
| `<dir>/` | the screen-space shaders, which pipelines name `OitShaders/<file>` |
| `<dir>/include/` | the provider-facing shaders: the AVBOIT types and helpers, and oit.fragment.v1 (`oitFragment.hlsli`) |
| `<dir>/OIT/RootConstants/` | the constant headers the passes share with the shaders |
| `<dir>/samples/` | the sample provider's shader |

The shaders read the host through two interfaces it implements:

- `host/oit_view.hlsli`: the frame and the cameras;
- `host/oit_shading.hlsli`: the shading of a transparent point and the debug output.

`OitModuleBoundaryAudit` (ctest) fails if any file here includes a host's or a provider's header, or names a host resource.

## Building

As a subdirectory of a host that already has `OpenRenderGraph::OpenRenderGraph` and `ORGModuleServices::ORGModuleServices`, or
on its own:

```powershell
cmake -S . -B build -DORGTRANSPARENCY_OPENRENDERGRAPH_DIR=<OpenRenderGraph> -DORGTRANSPARENCY_MODULE_SERVICES_DIR=<ORGModuleServices>
```

The defaults are `external/OpenRenderGraph` and `external/ORGModuleServices`.
