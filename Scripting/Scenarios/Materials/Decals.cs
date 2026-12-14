// Decals: screen overlay layers (docs/material/Materials_Overhaul_Plan.md §7, OP7.5). A decal is a program accumulated over a
// projected box into the per-pixel overlay (ctx.Materials.Decal, the material.decal command); the materials module's compose
// pass composes it over every primary pixel the box holds, after material evaluation (no opt-in). The floor (floor.glb, its
// content program) is the receiver; the sphere's (dielectric_r40.glb) foot lies in the box and receives it too. The box is 1 m
// square on the floor, projecting straight down. Steps (raster):
//   none       no decal
//   w0         decal 1 = M_blend_ground (a constant slab), MixOver, w = 0   -> equal to none (the endpoint is the program)
//   w05        the same at w = 0.5                                          -> half way inside the box, none outside
//   w1         the same at w = 1                                            -> inside the box: ground's; outside: none
//   layer      decal 1 = M_decal_mark (a checker across the box) LayerOver, 1 mm thick, and decal 2 = M_blend_ground MixOver
//              w = 0.5, offset half a box: where they overlap, the later one mixes over the first
//   ground     decals removed; the floor bound to M_blend_ground
//   layered    the floor bound to M_blend_layered (four closures at the high budget), no decal
//   layeredw05 decal 1 = M_blend_ground MixOver w = 0.5 over it: five closures composed, refitted to four by the program's
//              compose plan (Materials/ComposePlans.h)                  -> changed inside the box, equal to layered outside
// DECALS_MODE=pathtraced (decals-pt): steps none and w1 only, accumulated: the path tracer does not compose the screen overlay,
// so they match.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Decals.cs --script-exit
//
// Environment: DECALS_DIR (default captures/decals), DECALS_MODE (deferred_vsm, the default, stochastic, or pathtraced at
// DECALS_PT_SPP samples, default 64). Raster steps capture surface and hdr at a deterministic frame, so steps of one launch
// compare exactly. The gate (SARP scripts/materials_gate.py, check_decals) judges the steps against each other.
using System.IO;
using System.Linq;

[Scenario("decals", TimeoutSeconds = 60, Description = "Materials OP7.5: decals, screen overlay layers.")]
public sealed class Decals : Scenario
{
    const string Floor = "floor";
    static readonly Vec3 BoxCentre = new(0f, 0f, 0f);
    static readonly Vec3 BoxSize = new(1f, 1f, 0.6f);

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string blend = Path.Combine(here, "blend_programs.mtlx");
        string decals = Path.Combine(here, "decal_programs.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("DECALS_DIR") ?? "captures/decals");
        string mode = Environment.GetEnvironmentVariable("DECALS_MODE") ?? "deferred_vsm";
        if (mode is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown DECALS_MODE '{mode}'");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("DECALS_PT_SPP"), out var n) && n > 0 ? n : 64u;
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
        root = Path.Combine(root, mode);

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> {
            scene.Instantiate(Path.Combine(here, "floor.glb"), position: (0.0, 0.0, 0.0), name: Floor),
            scene.Instantiate(Path.Combine(here, "dielectric_r40.glb"), position: (0.9, 0.5, -0.3), name: "rock"),
        };
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.8, 2.0), target: (0, 0.0, 0.0));

        // The content programs land first (as ProgramBlend.cs).
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 2) break;
            if (frame > 1500) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }
        await Capture(ctx, Path.Combine(root, "none"), "no decal");
        if (mode == "pathtraced") {
            Log(ctx, ctx.Materials.Decal(1, blend, "M_blend_ground", BoxCentre, BoxSize, weight: 1.0));
            await Capture(ctx, Path.Combine(root, "w1"), "decal w = 1 (ignored by the path tracer)");
            ctx.Log($"decals: captured ({mode}); programs {ctx.Commands.Invoke("material.programs")}");
            return;
        }
        Log(ctx, ctx.Materials.Decal(1, blend, "M_blend_ground", BoxCentre, BoxSize, weight: 0.0));
        await Capture(ctx, Path.Combine(root, "w0"), "w = 0");
        Log(ctx, ctx.Materials.Decal(1, blend, "M_blend_ground", BoxCentre, BoxSize, weight: 0.5));
        await Capture(ctx, Path.Combine(root, "w05"), "w = 0.5");
        Log(ctx, ctx.Materials.Decal(1, blend, "M_blend_ground", BoxCentre, BoxSize, weight: 1.0));
        await Capture(ctx, Path.Combine(root, "w1"), "w = 1");
        Log(ctx, ctx.Materials.Decal(1, decals, "M_decal_mark", BoxCentre, BoxSize, op: DecalOperator.Layer, thickness: 0.001));
        Log(ctx, ctx.Materials.Decal(2, blend, "M_blend_ground", new Vec3(0.5f, 0f, 0.5f), BoxSize, weight: 0.5));
        await Capture(ctx, Path.Combine(root, "layer"), "LayerOver and MixOver decals");
        Log(ctx, ctx.Materials.ClearDecal(1));
        Log(ctx, ctx.Materials.ClearDecal(2));
        await Bind(ctx, blend, "M_blend_ground");
        await Capture(ctx, Path.Combine(root, "ground"), "ground program");
        await Bind(ctx, blend, "M_blend_layered");
        await Capture(ctx, Path.Combine(root, "layered"), "layered program");
        Log(ctx, ctx.Materials.Decal(1, blend, "M_blend_ground", BoxCentre, BoxSize, weight: 0.5));
        await Capture(ctx, Path.Combine(root, "layeredw05"), "w = 0.5 over the layered program");
        Log(ctx, ctx.Materials.ClearDecal(1));
        ctx.Log($"decals: captured ({mode}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static async Task Bind(ScenarioContext ctx, string file, string name)
    {
        ctx.Commands.Invoke("material.program", new { material = Floor, file, name });
        await ctx.Frames(10);
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0) break;
            if (frame > 1500) throw new TimeoutException($"{name} did not go live");
            await ctx.NextFrame();
        }
    }

    static void Log(ScenarioContext ctx, System.Text.Json.JsonElement reply) => ctx.Log($"decals: {reply}");

    static uint s_pathTracedSpp;

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        // A layer is published a few commits after it is set, its program built on first use, and the graph rebuilt when the
        // first layer appears: frames, then the usual settling.
        await ctx.Frames(20);
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        if (s_pathTracedSpp != 0u) {
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = s_pathTracedSpp }, TimeSpan.FromSeconds(30));
        } else {
            var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
            ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 63) / 64 * 64;
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                at_frame = atFrame, timeout_seconds = 20.0 });
            ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        }
        ctx.Log($"decals: {what} captured to {directory}");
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
