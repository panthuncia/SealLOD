// Meshes blended into the terrain through the terrain overlay source (docs/material/Materials_Overhaul_Plan.md §7, OP7.4). The
// renderer's terrain integration registers the Field source "terrain" (MaterialsHost/terrain_overlay_source.hlsli: the terrain's
// surface and its depth below the terrain's base heights). The demo's heightfield (demo.terrain, the four layers) holds two
// spheres sunk into it:
//   rock      dielectric_r40.glb bound to blend_programs.mtlx's M_blend_rock (one slab)
//   layered   metal_r20.glb bound to M_blend_layered (four closures, the high budget: composed with the terrain's slab, five,
//             which the compose pass's plan for the terrain source fits back to four)
// Only these two objects opt in: their rows' pixels list for the compose pass (OP7.6), every other row (the terrain's) does not.
// Steps (TB_STEPS=main, the default):
//   none      no overlay
//   blend     height ramp over the band above the terrain: offset -0.25, band 0.25, and the terrain's own blend height (its
//             layers' height, source_a.y 0.1): the spheres take the terrain's surface where they meet it, fading out 0.25
//             above it, the edge waving with the terrain's height (the programs' blend.height is not read: OP7.6, owner answer 4)
// TB_STEPS=sweep (terrain-blend-animated): the blend with band 0.05, 0.15, 0.25, 0.35, 0.45 (offset -band; raster).
// TB_STEPS=cs (terrain-blend-cs): Community Shaders' terrain blend (OP7.6b, R5) beside the band above, over a tinted terrain
//   (demo.terrain tint: the base surface carries the heightfield's vertex colours, which the source's surface takes, R4). The
//   terrain's rows draw with the depth push (clodRasterDepthOffset set as the terrain is made; MaterialRasterFlagsDepthOffset).
//   Steps:
//     none    push off (offset 0), no overlay
//     above   push off: the band above the terrain, no terrain height (offset -0.25, band 0.25: w = 1 at the terrain's surface, 0
//             a band above it)
//     cs      Community Shaders' look: push on (CsBand), the view-depth ramp (offset 0, band CsBand) lit at the source: the
//             sphere's surface above the terrain is untouched, the terrain fades in over its buried skirt along the view, and
//             the composed pixels light at the terrain's surface
//
// TB_STEPS=look (terrain-blend-look): the band's edge as Community Shaders shapes it (overlayWeights.hlsli MaterialsOverlayEdge), one
//   feature a step: the rock is M_blend_stone (light ridges, dark cracks), the other sphere is flattened to a slab half sunk in the ground.
//   Steps: none, plain (a smooth band of LookBand above the terrain), noise, flat (the narrower band on faces parallel to the ground),
//   unfold (the ground climbing steep faces), relief (the cracks fill first), all.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/TerrainBlend.cs --script-exit
//
// Environment: TB_DIR (default captures/terrain_blend), TB_MODES (comma list of deferred_vsm, stochastic, pathtraced; default
// deferred_vsm), TB_PT_SPP (default 64), TB_SUN (the sun's direction, "x,y,z"), TB_PROFILE=1 (the gate's cost case: each step and mode profiled, labelled <mode>/<step>,
// instead of captured; the launch's sampling config names the passes). Raster steps capture surface and hdr at a deterministic frame aligned to 256. The gate
// (SARP scripts/materials_gate.py check_terrain_blend) judges the steps against each other and raster against path traced.
using System.IO;
using System.Linq;

[Scenario("terrain-blend", TimeoutSeconds = 60, Description = "Materials OP7.4: meshes blended into the terrain by the terrain overlay source.")]
public sealed class TerrainBlend : Scenario
{
    const string Rock = "dielectric_r40";
    const string Layered = "metal_r20";
    const double HeightScale = 0.35; // demo.terrain's default height
    // The terrain's blend height scale (source_a.y): its layers' geometric height is in [0, 1], so 0.1 keeps it a wave of the
    // band's edge (at 1 the whole sphere sat inside the band).
    const double TerrainHeightScale = 0.1;
    // The cs step's depth push and view-depth band (world units).
    const float CsBand = 0.25f;
    const double LookBand = 0.35;
    // TB_PICK=1: the band picks one of the two surfaces per pixel (kOverlayFlagPick) instead of blending their parameters.
    static readonly bool Pick = Environment.GetEnvironmentVariable("TB_PICK") == "1";

    // demo.terrain's heightfield (BasicRenderer.cpp).
    static double Height(double x, double z) => HeightScale * (Math.Sin(0.9 * x) * Math.Cos(0.7 * z) + 0.4 * Math.Sin(2.3 * x + 1.1 * z));

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "blend_programs.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("TB_DIR") ?? "captures/terrain_blend");
        string[] modes = (Environment.GetEnvironmentVariable("TB_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (string mode in modes)
            if (mode is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown mode '{mode}' in TB_MODES");
        string steps = Environment.GetEnvironmentVariable("TB_STEPS") ?? "main";
        if (steps is not ("main" or "sweep" or "cs" or "look")) throw new ArgumentException($"unknown TB_STEPS '{steps}'");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("TB_PT_SPP"), out var n) && n > 0 ? n : 64u;
        SetMode(ctx, modes[0], spp);

        var scene = ctx.Scene;
        double[] sun = (Environment.GetEnvironmentVariable("TB_SUN") ?? (steps == "look" ? "0.6,-1,-0.2" : "-0.4,-1,0.6")).Split(',')
            .Select(v => double.Parse(v, System.Globalization.CultureInfo.InvariantCulture)).ToArray();
        scene.DirectionalLight(direction: (sun[0], sun[1], sun[2]), intensity: 6f);
        (double x, double z) rockAt = (-0.9, 0.3), layeredAt = (0.9, 0.3);
        var models = new List<Model> {
            scene.Instantiate(Path.Combine(here, Rock + ".glb"), position: (rockAt.x, Height(rockAt.x, rockAt.z) + 0.2, rockAt.z), name: "rock"),
            scene.Instantiate(Path.Combine(here, Layered + ".glb"), position: (layeredAt.x, Height(layeredAt.x, layeredAt.z) + (steps == "look" ? -0.05 : 0.2), layeredAt.z), name: "layered"),
        };
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        if (steps == "look") models[1].Scaled(new Vec3(1.3f, 0.35f, 1.3f));
        // The cs steps: the terrain's rows take the depth push as they are made, which is then off until the cs step.
        if (steps == "cs") ctx.Settings.Set("clodRasterDepthOffset", CsBand);
        ctx.Commands.Invoke("demo.terrain", new { name = "terrain", textures = here, flat = false, tint = steps == "cs" });
        ctx.Camera.Fov(45).LookAt(eye: (0, 1.7, 3.4), target: (0, 0.15, 0.2));

        // The spheres' content programs and the terrain program: three rows live, none pending; then the scenario's programs.
        await WaitForPrograms(ctx, 3);
        await Bind(ctx, file, Rock, steps == "look" ? "M_blend_stone" : "M_blend_rock");
        await Bind(ctx, file, Layered, "M_blend_layered");
        // The sun alone: a black environment, switched after the start-up builds have settled (as Terrain.cs does).
        await ctx.WaitUntilStable();
        File.Copy(Path.Combine(here, "black.hdr"), Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", "black.hdr"), overwrite: true);
        scene.Environment("black");
        await ctx.Frames(30);

        if (steps == "cs") ctx.Settings.Set("clodRasterDepthOffset", 0.0f);
        await CaptureModes(ctx, root, "none", modes, spp);
        if (steps == "cs") {
            Overlay(ctx, Blend(offset: -0.25, band: 0.25, terrainHeight: 0.0));
            await CaptureModes(ctx, root, "above", modes, spp);
            ctx.Settings.Set("clodRasterDepthOffset", CsBand);
            Overlay(ctx, ViewDepth(band: CsBand));
            await CaptureModes(ctx, root, "cs", modes, spp);
        } else if (steps == "sweep") {
            for (int k = 0; k < 5; k++) {
                Overlay(ctx, Blend(offset: -(0.05 + 0.1 * k), band: 0.05 + 0.1 * k, terrainHeight: TerrainHeightScale));
                await CaptureModes(ctx, root, $"band{k}", modes, spp);
            }
        } else if (steps == "look") {
            foreach (var (step, noise, flatten, unfold, relief) in new[] {
                ("plain", 0.0, 0.0, 0.0, 0.0), ("noise", 1.0, 0.0, 0.0, 0.0), ("flat", 0.0, 0.75, 0.0, 0.0), ("unfold", 0.0, 0.0, 1.0, 0.0),
                ("relief", 0.0, 0.0, 0.0, 1.0), ("all", 1.0, 0.75, 1.0, 1.0) }) {
                Overlay(ctx, Look(noise, flatten, unfold, relief));
                await CaptureModes(ctx, root, step, modes, spp);
            }
        } else {
            Overlay(ctx, Blend(offset: -0.25, band: 0.25, terrainHeight: TerrainHeightScale));
            await CaptureModes(ctx, root, "blend", modes, spp);
        }
        ctx.Log($"terrain-blend: captured ({string.Join(",", modes)}, {steps}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    // Both spheres: the terrain source of set 0, the terrain's own blend height scaled by terrainHeight (a.y).
    static IEnumerable<object> Blend(double offset, double band, double terrainHeight) =>
        new[] { "rock", "layered" }.Select(name => (object)new
        {
            @object = name, source = "terrain", ramp = "height", offset, band,
            source_a = new[] { 0.0, terrainHeight }, pick = Pick,
        });

    // Both spheres: a smooth band of LookBand above the terrain, with an edge (terrain_overlay_source.hlsli's parameters).
    static IEnumerable<object> Look(double noise, double flatten, double unfold, double relief) =>
        new[] { "rock", "layered" }.Select(name => (object)new
        {
            @object = name, source = "terrain", ramp = "height", smooth = true, offset = -LookBand, band = LookBand, relief = relief > 0.0,
            source_a = new[] { 0.0, 0.0, unfold, relief }, source_b = new[] { noise, 0.0, flatten }, pick = Pick,
        });

    // Both spheres: the view-depth ramp over the band below the terrain along the view, lit at the terrain's surface.
    static IEnumerable<object> ViewDepth(double band) =>
        new[] { "rock", "layered" }.Select(name => (object)new
        {
            @object = name, source = "terrain", ramp = "view_depth", offset = 0.0, band, light_at_source = true,
            source_a = new[] { 0.0, 0.0 }, pick = Pick,
        });

    static void Overlay(ScenarioContext ctx, IEnumerable<object> requests)
    {
        foreach (var args in requests) ctx.Log($"terrain-blend: {ctx.Commands.Invoke("material.overlay", args)}");
    }

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        bool traced = mode == "pathtraced";
        ctx.Settings.Set("enableShadows", true);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        ctx.Settings.Set("enablePathTracing", traced);
        ctx.Settings.Set("pathTracingAccumulate", traced);
        ctx.Settings.Set("pathTracingSampleLimit", traced ? spp : 0u);
    }

    static async Task WaitForPrograms(ScenarioContext ctx, int rows)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= rows) {
                ctx.Log($"terrain-blend: {stats.GetProperty("live_rows").GetInt32()} program rows live after {frame} frames");
                return;
            }
            if (ctx.TimeoutTime - waitStart > 40.0) throw new TimeoutException("the terrain and sphere programs did not go live");
            await ctx.NextFrame();
        }
    }

    static async Task Bind(ScenarioContext ctx, string file, string material, string program)
    {
        ctx.Commands.Invoke("material.program", new { material, file, name = program });
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0) { ctx.Log($"terrain-blend: {program} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); break; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"the program did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

    static async Task CaptureModes(ScenarioContext ctx, string root, string step, string[] modes, uint spp)
    {
        // The overlay's rows move to their compose variants with the next commits: wait for them to go live.
        await ctx.Frames(10);
        for (double waitStart = ctx.TimeoutTime; ctx.TimeoutTime - waitStart < 20.0;) {
            if (ctx.Commands.Invoke("material.programs").GetProperty("pending_rows").GetInt32() == 0) break;
            await ctx.NextFrame();
        }
        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            if (Environment.GetEnvironmentVariable("TB_PROFILE") == "1") {
                // The gate's cost case: one sampling experiment per step and mode instead of a capture, labelled <mode>/<step>.
                await ctx.WaitUntilStable();
                await ctx.Frames(120);
                await Profile(ctx, $"{mode}/{step}");
                continue;
            }
            await Capture(ctx, Path.Combine(root, mode, step), mode == "pathtraced" ? spp : 0u, $"{step} ({mode})");
        }
    }

    static async Task Profile(ScenarioContext ctx, string label)
    {
        ctx.Commands.Invoke("profile.run", new { label });
        double started = ctx.Time;
        while (true) {
            await ctx.NextFrame();
            var status = ctx.Commands.Invoke("profile.status");
            if (!status.GetProperty("active").GetBoolean()) {
                ctx.Log($"terrain-blend: {label} profiled, {status.GetProperty("accepted_samples").GetInt64()} samples accepted, "
                    + $"{status.GetProperty("stopping_reason").GetString()}");
                return;
            }
            if (ctx.Time - started > 25.0) throw new TimeoutException($"profiling {label} did not finish in 25 s");
        }
    }

    static async Task Capture(ScenarioContext ctx, string directory, uint pathTracedSpp, string what)
    {
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(60);
        if (pathTracedSpp != 0u) {
            // A fresh accumulation of the step's scene (see ProgramInstance.cs).
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = pathTracedSpp }, TimeSpan.FromSeconds(30));
        } else {
            var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
            ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 255) / 256 * 256;
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                at_frame = atFrame, timeout_seconds = 20.0 });
            ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        }
        ctx.Log($"terrain-blend: {what} captured to {directory}");
    }

    static async Task WaitForAccumulating(ScenarioContext ctx, bool accumulating)
    {
        for (int frame = 0; frame < 600; frame++) {
            await ctx.NextFrame();
            var state = ctx.Commands.Invoke("pathtracing.get");
            if (state.GetProperty("accumulating").GetBoolean() == accumulating
                && (!accumulating || state.GetProperty("accumulated_frames").GetUInt64() < 16)) return;
        }
        throw new TimeoutException($"path tracing accumulation did not become {(accumulating ? "active" : "inactive")}");
    }
}
