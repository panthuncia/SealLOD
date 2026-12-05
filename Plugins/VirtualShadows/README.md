# ORG-VirtualShadowMaps

Virtual shadow maps for [OpenRenderGraph](https://github.com/panthuncia/OpenRenderGraph) hosts.

The library owns the page tables, the physical page atlases, page management and invalidation, and the receiver lookup. It
knows nothing of the geometry that draws into it: geometry systems are *writers* (`vsm::IWriter`, `include/VSM/VsmWriter.h`)
that add their cull and raster passes at the VSM's anchors and write depth through the `vsm.writer.v1` shader contract.
ClusterLOD (ORG-ClusterLOD) is one writer; others are hosts' own (grass, strand hair).

## Status

The writer contract is here: `vsm::IWriter`, `vsm::WriterContext`, `vsm::WriterRegistry`, `vsm::InvalidationQueue`,
`vsm::State` (resolution configuration and the sun's clipmap classification) and the anchors `vsm.prepare`,
`vsm.raster.begin`, `vsm.raster.end` and `vsm.finalize`. The page management passes and their shaders still live in
BasicRenderer and move here next.

## Building

As a subdirectory of a host that already has `OpenRenderGraph::OpenRenderGraph`, or on its own with
`ORGVSM_OPENRENDERGRAPH_DIR` naming an OpenRenderGraph source tree. Targets: `VsmCore` (`ORGVirtualShadows::Core`). Test:
`VsmModuleBoundaryAudit`.
