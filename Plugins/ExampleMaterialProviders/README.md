# ExampleMaterialProviders

An in-tree example of a module that **supplies values to material programs** without linking the materials module: one
provider of each shape a module can own (plan §3.3). It is the proof of the materials overhaul's OP8.3
([plan §11.4](../../docs/material/Materials_Overhaul_Plan.md)).

Target `ORGExampleMaterialProviders` (links ORG and ORGModuleServices only). `ExampleProvidersModuleBoundaryAudit` keeps
every Materials, SlabCore and BasicRenderer include out of it; `ExampleProvidersTests` checks the library against the
materials module's reader and the CPU twins.

## The providers

| Name | Shape | What |
|---|---|---|
| `example.ripple` | Function | Concentric rings about the world origin from the world position (`ExampleRipple`, `shaders/exampleProviders.hlsli`; CPU twin `RippleTwin` in `ExampleProviderTwins.h`). Returns false past `kRippleRadius` (3 m), so the read takes its declaration's default. |
| `example.wetness` | Resource view, world-planar | A 128 x 128 texture the module's own compute pass (`shaders/exampleWetness.hlsl`) writes each frame, with a 1 x 1 fallback (0.5) and a state buffer (availability this frame, and the planar rows U and V). Read through the materials module's generated accessor (`materialProviderView.hlsli`, `MaterialsViewRead`). Resource set `example.wetness`. |
| `example.mask` | Geometry stream | A mesh's one-component attribute set named `example.mask`, answered by the host per mesh. A mesh without it takes the default, and the host reports the (material, mesh) pair once. |

They are declared in a **provider library**, `shaders/example_providers.mtlx`: MaterialX `br_external` declarations whose
`br*` attributes carry the provider contract (shape, file and function, requirements, export names, fallback, state,
addressing, resource set, version). The module ships it as data; the host registers it with
`materials::RegisterProviderLibrary(path, shaderRoot)` (OP8.2, plan decision Q4 (a)). No module links another.
Beside it is its checked-in serialized form, `example_providers.mtlx.bin`, which a host without MaterialX reads (OP9.7b):
after editing the document, rerun `MaterialsProviderLibraries shaders/example_providers.mtlx`
(`MaterialsProviderLibrariesCheck` fails until then).

## Exports

The wetness view's resources are the module's exports (`MakeExtension`'s manifest), persistent and owned by the module:

| Export | Resource |
|---|---|
| `ExampleProviders::Wetness` | `Texture2D<float4>`, 128 square, the wetness in `.x`. Written only while `Runtime::wetness` is on. |
| `ExampleProviders::WetnessFallback` | `Texture2D<float4>`, 1 x 1, 0.5 in `.x`. |
| `ExampleProviders::WetnessState` | `StructuredBuffer<uint4>`, 3 rows: `[0].x` is 1 when `Wetness` is valid this frame; `[1]`, `[2]` the planar rows. |

`Options::pass` and `Options::exports` split the pass from the exports for a host whose frame is several graphs: the pass
goes in the graph that runs first, the exports in every graph whose passes read the view. A host maps the resource set to
the exports with `WetnessInterfaceResources()` on the passes that run programs.

## BasicRenderer's binding

`BasicRenderer/src/Integrations/ExampleProviders/` (`BrExampleProviders.h`) registers the shader root
(`ExampleProvidersShaders/`), the library with the ripple's CPU twin attached, and the resource set, and adds two
extensions: the pass (visibility epoch, before CLod streaming's frame head) and the exports (every frame graph, so the path
tracer reads the view too). Both stay in path-traced recipes.

A registration after programs exist recompiles exactly the programs whose link left one of its names unbound
(`ProviderDependents`), and the preprocess registers the same libraries first, so a warm run compiles nothing.

## Running it

Only the demo registers it, opt-in:

- `BR_DEMO_EXAMPLE_PROVIDERS=startup`: the library at startup.
- `BR_DEMO_EXAMPLE_PROVIDERS=late`: the shader root and pass at startup, the library only when `example.providers
  {register: true}` asks (mid-run registration).

The `example.providers` command (`register`, `wetness`, `phase`) is in [scripting.md](../../docs/scripting.md#the-materials-scenarios).
Scenarios `providers` and `providers-pt` (`Scripting/Scenarios/Materials/Providers.cs`, fixture `providers.mtlx`) step
through the missing cases: unregistered (defaults), registered with the producer off (the fallback), on (the texture), and
a sphere outside the view's region and the ripple's radius (defaults per sample). The provider defaults debug view (output
type 80) shows where reads took their defaults.

## Limits

- Only world-planar and UV-set addressing exist; screen and instance-index addressing are not built (Materials_Cutover.md W94).
- No coverage program reads a view yet (W91).
