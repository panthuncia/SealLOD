# CLod video memory

What CLod's buffers take, what of it was used, and what decides their sizes. Measured 2026-12-29 in Skyrim (SaveLab, radius 100, 2560x1600,
merged) with one launch a view: the saved view after loading, then four jumps and a 20 s flight (`scripts/clod_parts_moves.py run --quick`). MiB everywhere.

To measure again: `SARP_MEMORY_INTROSPECTION_LOG=700` logs every resource, `CLod page pool use` (with `ORGCLOD_PAGE_POOL_USE=1`) the pool by page size, `CLod RT: instances`
the ray tracing caches, and `live memory` what the device holds.

## In all

| | Raster, saved view | Raster, after the moves | Path traced, saved view | Path traced, after the moves |
|---|---|---|---|---|
| Device-local memory | 7697 | 8721 | 7192 | 8256 |
| CLod page pool | 1792 | 2816 | 1792 | 2816 |
| CLod ray tracing (CLAS, BLAS, TLAS, micromaps, tables) | 2542 | 2542 | 2795 | 2795 |
| Shared memory of the frame's working buffers | 871 | 871 | 505 | 505 |
| CLod geometry tables (**gone since stage 7b**) | about 95 to 170 | about 95 to 170 | about 130 | about 130 |
| Terrain | 332 | 332 | 332 | 332 |
| The rest: surfaces, histories, scene tables, textures, environment | about 1300 | about 1300 | about 800 | about 800 |

The rows are records of single resources. The device holds 100 to 700 more: shared heaps with room in them, and resources without a record.

**Working buffers share memory.** Buffers that live only within a frame are placed over each other. In raster they are 3058 MiB by name and take 871, so
making one smaller only helps if it is part of the peak. The table below marks them "shared".

**Changed since.** Material textures have a block pool of their own, shared blocks are 16 MiB and empty ones go after 10 s. The device then held 7272, 8287, 6673 and 8033 in the four columns' order, 400 to 710 less than runs of the Without the geometry tables (stage 7b): 6,618 and 6,251.
build before on the same day. After that the CLAS cache, the BLAS cache and the micromaps took memory by slab: 7,561 raster and 6,943 path traced after the moves (section 12). Then the page pool did: 6,828 and 6,643 (section 13). With streaming by page: 7,025 and 6,608; raster holds more because idle pages stay longer. Since part D idle pages go after 60 s: 5,066 raster and 4,834 path traced after 75 s of rest (section 14). Details and what forms the peak of the working buffers: section 11 of [gpu-memory-on-demand.md](gpu-memory-on-demand.md).

## By resource

Peaks are the largest value logged over the run, about every 5 s. "None" means that no counter in the log tells.

| Resource | Raster | Path traced | Peak in use | Decided by | Can it change? |
|---|---|---|---|---|---|
| Page pool | 1792, then 2816 | same | see below | limit of 2304 for streaming, `ORGCLOD_PAGE_POOL_MIB` | **now by slab**: 1,404 at the saved raster view, about 2,500 after the moves; empty slabs go, and since part D pages idle for 60 s |
| Late list: clusters that write no depth, with its side band (step 9R), only when such materials are drawn | not measured | not made | not measured | a quarter of `clodVisibleClusterCapacity` (24 MB at 4 million) | fixed per graph |
| Visible clusters and their sorted copies, opaque | 550, shared | not made | 67 thousand of 4 million clusters (99,791 by software raster) | setting `clodVisibleClusterCapacity` | fixed per graph |
| Visible clusters, ray tracing | 96, shared | 96, shared | 527 thousand (raster) of 4.2 million listed | `CLodRayTracingLimits::maxClustersInBvh` | fixed |
| Traversal and cluster queues | 791, shared | 272, shared | raster: 375 thousand clusters and 142 thousand leaves of 4 million | the visible list's capacity at least, once per phase and view; nodes, leaves and runs grow apart (`CLodListDemand.h`) | grows and shrinks by graph build |
| Occlusion replay | 120, shared | 60, shared | 33 thousand of 0.5 million nodes, 104 thousand of 1.3 million clusters (`CLodCommon.h`) | constants | fixed |
| Reyes, opaque | 611, shared | not made | replay queues 0. For the rest none in the log; the debug panel has a capture | setting `clodReyesResourceBudgetBytes`, 512 a variant; asks for 2636 | fixed per graph |
| Reyes, alpha | logs 512, had no memory in this run | not made | none | the same setting; asks for 1379 | fixed per graph |
| Voxel raster work, opaque | 64, shared (224 until 2026-12-31) | not made | 107 of 4 million records of 4 bytes | setting `clodVisibleClusterCapacity`: an entry names a visible cluster | fixed per graph |
| Virtual shadow maps | not made | not made | not measured: this scene's shadows are traced | | |
| CLAS pages and transient arenas | 1913 | 1935 | cache: 675 at the saved view, 998 raster and 1182 path traced, of 1867 | limit: a sixth of the memory budget, 768 to 2048; `ORGCLOD_RT_CLAS_POOL_MB` | **now grows and shrinks**, 224 to 1360 in the moves; idle for 60 s goes |
| CLAS build arena and scratch | 92, shared | 146, shared | none in this table's runs: builds were 0 at rest | 16,384 clusters a frame | fixed |
| CLAS and cache tables | 110 | 110 | 28 thousand of 131 thousand entries | constants in `CLodRayTracingLimits` | fixed |
| BLAS cache | 256 | 251 | 20 raster, 49 path traced | limit: `ORGCLOD_RT_BLAS_CACHE_MB` | **now grows and shrinks**, 14 to 91 |
| BLAS data and scratch | 97, and 82 shared | 140, and 160 shared | 164 thousand raster and 240 thousand path traced, of 1 million clusters | `maxClusterReferences` | fixed |
| TLAS and scratch | 87, and 72 shared | 87, and 72 shared | 134 thousand and 217 thousand of 524 thousand instances | `maxInstances` | fixed |
| Micromaps | 5 | 197, and 64 shared | 12 of the array pool, from an earlier run | limit: 128 of arrays, 131 thousand index units | **now grows and shrinks**, 36 path traced |
| Draw table and other ray tracing | 76 | 76 | none | constants | fixed |
| Geometry tables (groups, nodes, segments) | **gone** | **gone** | none | nothing: since stage 7b of the parts plan all of it is in the pages. Persistent buffers fell by 220 MiB in raster and 116 path traced, one launch each | |
| Templates, and a row of 64 bytes for each part | not measured | not measured | none | content | grow with the scene. Rows and part numbers of released meshes are **used again** since stage 8b, with the option below |
| Root page addresses (`CLod::RootPages`) | 0.5 | 0.5 | a word for each part | constant, `kMaxCLodParts` | fixed: written in place, so it never grows |
| Readback and staging (host memory) | 200 to 265 | 220 to 320 | none | frames in flight times fixed sizes; staging by need | staging grows and shrinks |

## The page pool by page size

"Used" pages were touched in the last 60 streaming ticks, "idle" ones not. Since stage 6 of the parts plan the limit is 0.5 s, and a page stays 60 s while the pool can grow. Since part D it goes then, or sooner when the process is short of memory; before, an idle page was only evicted when its class
needs room; since part C a slab goes back once it is empty (these tables are older). After the moves the camera is back where it started, so the used pages are nearly the same.

Raster, saved view:

| Page size | Streaming slabs | Used | Idle | Free | Pinned slabs | Used of them |
|---|---|---|---|---|---|---|
| 4 KiB | 16 | 2 | 2 | 12 | 4 | 3 |
| 8 KiB | 16 | 5 | 1 | 10 | 4 | 2 |
| 16 KiB | 16 | 8 | 2 | 6 | 8 | 6 |
| 32 KiB | 32 | 20 | 6 | 6 | 36 | 36 |
| 64 KiB | 64 | 43 | 10 | 11 | 132 | 131 |
| 128 KiB | 128 | 108 | 19 | 1 | 308 | 305 |
| 256 KiB | 384 | 292 | 86 | 7 | 232 | 229 |
| All | 656 | 479 | 125 | 52 | 724 | 711 |

Raster, after the moves:

| Page size | Streaming slabs | Used | Idle | Free | Pinned slabs | Used of them |
|---|---|---|---|---|---|---|
| 4 KiB | 16 | 2 | 5 | 9 | 4 | 3 |
| 8 KiB | 16 | 5 | 9 | 2 | 4 | 2 |
| 16 KiB | 32 | 8 | 15 | 9 | 8 | 6 |
| 32 KiB | 64 | 20 | 42 | 2 | 36 | 36 |
| 64 KiB | 192 | 43 | 123 | 26 | 132 | 131 |
| 128 KiB | 432 | 108 | 305 | 19 | 308 | 305 |
| 256 KiB | 1120 | 292 | 758 | 70 | 232 | 229 |
| All | 1872 | 479 | 1256 | 137 | 724 | 711 |

Path traced, saved view, while the last pages arrived:

| Page size | Streaming slabs | Used | Idle | Free | Pinned slabs | Used of them |
|---|---|---|---|---|---|---|
| 4 KiB | 16 | 4 | 1 | 11 | 4 | 3 |
| 8 KiB | 16 | 8 | 1 | 7 | 4 | 3 |
| 16 KiB | 16 | 14 | 1 | 1 | 8 | 6 |
| 32 KiB | 48 | 39 | 4 | 4 | 40 | 36 |
| 64 KiB | 112 | 96 | 11 | 5 | 136 | 133 |
| 128 KiB | 288 | 255 | 27 | 6 | 308 | 307 |
| 256 KiB | 672 | 570 | 102 | 0 | 232 | 230 |
| All | 1168 | 987 | 147 | 34 | 732 | 718 |

Path traced, after the moves:

| Page size | Streaming slabs | Used | Idle | Free | Pinned slabs | Used of them |
|---|---|---|---|---|---|---|
| 4 KiB | 16 | 4 | 2 | 10 | 4 | 3 |
| 8 KiB | 16 | 9 | 5 | 3 | 4 | 3 |
| 16 KiB | 32 | 14 | 9 | 9 | 8 | 6 |
| 32 KiB | 112 | 41 | 23 | 48 | 40 | 36 |
| 64 KiB | 224 | 99 | 72 | 53 | 136 | 133 |
| 128 KiB | 448 | 270 | 165 | 13 | 308 | 307 |
| 256 KiB | 1184 | 706 | 425 | 53 | 232 | 230 |
| All | 2032 | 1143 | 701 | 188 | 732 | 718 |

- **After the moves two thirds of the streaming slabs hold idle pages in raster,** a third when path tracing.
- **Rounding inside pages:** 1023 MiB of content were read into 1379 MiB of pages, so 26% of a page is empty on average.
- **The buffers' own rest** (2816 less the slabs) was 220 in raster and 52 when path tracing; at the saved view about 410 in raster.

### Page classes since 2026-12-30

The tables above are from before. A page takes the smallest class that holds it, and the classes are now half steps: 4, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192 and 256 KiB, once in
`CLodPageClasses.h`. The files don't change, since a stored page has its own size. **Streaming slabs of classes up to 48 KiB are 4 MiB**, the others 16.

The pinned pages of the whole Skyrim cache, put through the real pool in a test (`pclod_streaming_random pack`), MiB:

| | Pages | Slabs of 4 |
|---|---|---|
| Powers of two (no longer in the test) | 1,536.1 | 1,560 |
| Half steps | 1,322.1 | 1,372 |

A sixteenth of the streaming pages takes 565.8 MiB in slabs of 608 with the old classes, 522.1 in 640 with half steps and large slabs only, and 522.1 in **584** with small slabs too.

**Measured in Skyrim** (2026-12-30, saved view, radius 100, one launch each, MiB). "After the moves" is after four jumps and a 20 s orbit:

| | Raster: powers of two | half steps, bases only | **half steps and small slabs** | Path traced: powers of two | bases only | **both** |
|---|---|---|---|---|---|---|
| Base pages | 721 | 611 | **612** | 722 | 610 | **611** |
| Base slabs | 736 | 644 | **644** | 736 | 644 | **644** |
| All pages in, saved view | 1,336 | 1,221 | **1,161** | 1,441 | 1,332 | **1,254** |
| Streaming slabs, saved view | 704 | 720 | **624** | 816 | 848 | **720** |
| Streaming slabs, after the moves | 1,856 | 1,856 | **1,688** | 1,920 | 1,920 | **1,708** |

- Half steps for the bases save 92 of slabs. Small slabs and half steps for streaming pages save 96 more in raster and 128 path traced, and 168 and 212 after the moves.
- Settling after a jump, what the flight reads and reads again, and the longest wait for a slab (120 to 180 ms) are the same with all three. Raster pass times are the same too: culling 0.92 ms and 0.93, software raster 0.69 and 0.67, all passes 3.72 and 3.69 (powers of two, then both with pages kept as below; one launch each).
  The path traced pass took 13.3 and 11.9; nothing here explains such a gain, and other programs may have run beside the first, so do not count on it.
- **Compare slabs, not the device's memory,** between launches. The device held 220 to 380 more in the two runs with small slabs, for other reasons: part-filled allocator blocks after loading in
  raster (718 instead of 430 with the same 330 in use; the build before had 734), and path traced a frame graph pool of 380 that stayed (`open-defects.md`).

- **One buffer for both kinds of slab.** The unit of the streaming buffers is 4 MiB, and a large slab is a run of four with one heap. A second buffer for small slabs has no place: the limit of
  2,304 MiB takes three of the four buffers that an address can name. So addresses, views, declared resources and shaders are the same as before, and a page read does the same work.
- **At the limit** small slabs that stand in the place of a large one can go together, one after the other. With room for as many large slabs as there are classes (192 MiB; the least the
  setting allows is 256) every class gets a slab, and then nothing moves (`pclod_streaming_random fullpool`).
- **Cost.** A class is found in a table by the page's size, and a page is taken from its class's first open slab, however many classes there are. A service pass at rest takes 1.0 us
  instead of 0.8 with 2,600 pages, and 2.3 instead of 1.9 with 24,400. A tick of the full pool, with the search for a slab to move, takes 5 us instead of 2 in a test with 704 units instead of 272 (the defaults have 832 and 400).
  The search runs at most once a tick for a class that found none.

### Pages that were asked for and not kept

Until 2026-12-30 the walk asked for some pages without marking them as used once they were in: the finer pages that hide a cluster, the page with the clusters that a portal stands for, and pages of
nodes that it goes through. Mostly something else kept them. Where culling drew nothing behind such a page, nothing did: it went when idle, was missed, asked for and read again. At the saved
raster view that were 106 pages, most of them terrain. With the default pool they came back once a minute, 12 MiB. A pool that is too small evicts what is idle after 130 to 500 ms, and read them for ever.

Now whatever a view asks for while it is missing counts as used while it is in. MiB read per second with the camera still, raster:

| Pool limit | 512 | 448 |
|---|---|---|
| Powers of two | not measured | 29 |
| Half steps and small slabs | 46 | 18 |
| and pages kept | **0** | **0** |

`Regression_clodwalk_settles` checks the rule on random hierarchies, with every page in and each one taken away in turn. The report that a page is used comes 4 to 5 frames (about 60 ms) after the GPU is told
of it, in the median, so the 130 ms are long enough for most.

## What meshes that nobody uses take

In SARP (`SARP_STATIC_STREAM_LET_GO_OF_UNUSED_MESHES`, on by default since 2026-12-30) a mesh gives everything back once its last template went: its pages, base included, its rows and its
part number (stage 8b of `clod-unified-parts-plan.md`). Without it the bases of every mesh that was ever loaded stay in the pool. The log line "MeshManager: released"
tells how many parts are registered and named, and how many numbers are in use. After three laps of 40 cells in Skyrim (radius 5) the option saves about 180 MiB of pages
(852 mapped instead of 1,032, bases 180 instead of 232). After a short flight it saves next to nothing. Host memory stays flat over the laps with and without it. The numbers are in "Stage 8b results" there.

Kept pages, the bases, have slabs of 4 MiB in a buffer of their own, without a limit. A slab goes when its last page does.

## What the numbers of single runs hide

- **Shared heaps stayed** until step 3 of the memory plan. Small resources sat in 64 MiB heaps, 25 to 36 of them in runs of one build. The block report shows why: single textures of 64 KiB and small published buffers each kept a whole block
  after loading. 750 to 900 MiB were room; now it is 210 to 270.
- **Telemetry copies.** When a script asks for telemetry, up to 9 copies of the 61 MiB visible cluster buffer exist for a moment. They are left out above.
- **Texture windows** need little here: 22 to 90 MiB after loading.
