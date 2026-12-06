# ORG-VirtualShadowMaps

Virtual shadow maps for [OpenRenderGraph](https://github.com/panthuncia/OpenRenderGraph) hosts.

The library owns the page tables, the physical page atlases, page management and invalidation, and the receiver lookup. It
knows nothing of the geometry that draws into it: geometry systems are *writers* (`vsm::IWriter`, `include/VSM/VsmWriter.h`)
that add their cull and raster passes at the VSM's anchors and write depth through the `vsm.writer.v1` shader contract.
ClusterLOD (ORG-ClusterLOD) is one writer; others are hosts' own (grass, strand hair).

## Status

The writer contract is here: `vsm::IWriter`, `vsm::WriterContext`, `vsm::WriterRegistry`, `vsm::InvalidationQueue`,
`vsm::State` (resolution configuration and the sun's clipmap classification) and the anchors `vsm.prepare`,
`vsm.raster.begin`, `vsm.raster.end` and `vsm.finalize`. So are the VSM's shaders (`shaders/`: page management and the
`vsm.writer.v1` contract, `vsmWriter.v1.hlsli`) and the pass constant headers they share with the passes
(`include/VSM/RootConstants/`), the page management passes (`src/PageManagement/`) and the graph extension that runs
them (`vsm::Extension` over a per-build `vsm::Build`, `include/VSM/VsmExtension.h`). The extension gathers every
writer's passes, CLod's shadow variant included: it is a plain `vsm::IWriter` whose raster is CLod's culling and raster
chain.

## Shaders

A host compiles the shaders at run time. `vsm_stage_module_shaders(<target> <dir>)` copies them into `<dir>` (the shaders,
`VSM/RootConstants/` and the OMS module ABI headers under `ORGModuleServices/Modules/`); the host registers `<dir>` as the
`VsmShaders/` include prefix, and every include among them is spelled through it. The page management includes one host
file, `host/vsm_view.hlsli`, from the host's shader root: the host view interface (cameras, frame constants, primary linear
depth), whose resources are the logical inputs `VsmIn::View::*` (`VSM/VsmNames.h`).

## Building

As a subdirectory of a host that already has `OpenRenderGraph::OpenRenderGraph`, or on its own with
`ORGVSM_OPENRENDERGRAPH_DIR` naming an OpenRenderGraph source tree. Targets: `VsmCore` (`ORGVirtualShadows::Core`). Test:
`VsmModuleBoundaryAudit`.
