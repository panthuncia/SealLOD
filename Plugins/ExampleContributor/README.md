# ExampleContributor

An in-tree example of a **surface contributor**: a module outside the materials module that writes the canonical surface of
its own geometry with a material program, as grass and hair do, and can store a full surface (several closures under a coat,
with a record) when its program has one. It is the proof of the materials overhaul's OP8.4
([plan §11.4](../../docs/material/Materials_Overhaul_Plan.md)): contributors as a Materials module API with full surfaces.

Target `ORGExampleContributor` (links ORG and ORGModuleServices only). `ExampleContributorModuleBoundaryAudit` keeps every
Materials, SlabCore and BasicRenderer include out of it.

## What it does

Up to four analytic spheres (`Sphere`: centre, radius, tint), ray cast per pixel against the host's scene depth by one
compute pass (`shaders/exampleContributor.hlsl`) placed after the frame's material evaluation. Where a sphere is nearer than
the scene, the pass evaluates the variant's material program for the hit and writes the surface, depth and motion there.
It casts no shadows and has no ray hit, so the path tracer does not see it (Materials_Cutover.md W99).

A variant is chosen at run time (`Runtime::variant`, -1 for off). Every variant's pipeline is declared with the pass, so
switching compiles nothing.

## Module and host

| Side | What |
|---|---|
| Module | The pass and its program host, `shaders/exampleContributorProgramHost.hlsli` (`MATERIALS_PROGRAM_HOST_FILE`): it answers every input the program reads from the module's own data (position, normal, tangent frame and UV of the hit, the view vector, and the `COLOR0` stream from the sphere's tint). |
| Module | The view interface `example.contributor.view` (`shaders/exampleContributorView.hlsli` lists its functions): the camera ray of a pixel, the scene depth, the depth and motion writes, the slab tables. The host implements it. |
| Module | It declares and includes the materials module's contributor interfaces by id: `materials.surface.write` (guide targets and identity), plus `materials.surface.write.records` for a variant whose program stores records (`MaterialsWriteSurfaceForm`, `materialSurfaceWriteForm.hlsli`: the record comes from the pool's tail). |
| Host | Compiles the programs: it owns the materials registry, so it calls `org::materials::RegisterContributorProgram(graph, providers, options)` with its providers injected and passes each variant's defines and instance block in `Options::variants`. The module links no materials library. |

BasicRenderer's binding is `BasicRenderer/src/Integrations/ExampleContributor/` (`BrExampleContributor.h`) and
`BasicRenderer/shaders/host/example_contributor/` (the view interface, as `ExampleContributorHost/`). It compiles two
variants through `GetContributorProgramHost()`:

- `plain`: `orgm_openpbr_surface` over the tint, roughness 0.5. One slab, no record.
- `coat`: the same base at roughness 0.6 under a clear coat (weight 1, roughness 0.1, IOR 1.6). Two closures under a
  dielectric cover, 10 record words.

The pass's provenance on its pixels uses semantic family `kSemanticFamily` (0xEC), a value no host family uses.

## Running it

Only the demo registers it, opt-in, because its shader prefixes must be registered before anything compiles:

```powershell
$env:BR_DEMO_EXAMPLE_CONTRIBUTOR = "1"
BasicRenderer.exe --script Scripting/Scenarios/Materials/ContributorCoat.cs --script-exit
```

The `example.contributor` command (`variant`, `spheres`) switches it ([scripting.md](../../docs/scripting.md#the-materials-scenarios)).
Scenario `contributor-coat` runs off, plain and coat in deferred and stochastic lighting; SARP's `scripts/materials_gate.py`
(`check_contributor`) checks that coated pixels decode to two closures with the coat's values and are lit.

## Limits

- Raster only (W99): a contributor with ray hits would need a hit-side surface write the module API does not have yet.
- Spheres rather than a card field drawn by its own raster: the record write is what the example proves, and the geometry
  is the contributor's own either way.
