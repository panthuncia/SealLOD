// Run-time composition with an overlay source (docs/material/Materials_Overhaul_Plan.md §7, OP7.1). The demo registers the
// Field source "demo.ground" (a horizontal plane holding one slab; ORGMaterials/OverlaySources.h); the sphere (dielectric_r40.glb,
// bound to blend_programs.mtlx's M_blend_rock) opts in with material.overlay. Steps (BLEND_STEPS=main, the default):
//   none     no overlay
//   w0       constant policy, w = 0                                -> surfaces equal to none (the endpoint is the program)
//   w05      constant, w = 0.5, the source's normal the sample's   -> half way: hdr mean change half of ground's
//   w1       constant, w = 1, the source's normal the sample's     -> the source alone: matches ground
//   height   height policy: the plane at the sphere's centre, offset 0, band 0.3 (the program's blend.height is not read:
//            OP7.6, owner answer 4)
//   ground   the sphere bound to M_blend_ground (the source's slab as a program), no overlay
// BLEND_STEPS=sweep (blend-animated): constant w = k / 8, k = 0..8, then ground: the change grows linearly in w.
// BLEND_LAYOUT=cs (blend-cs): Community Shaders' terrain blend (Materials_Overhaul_Plan.md §11.2, OD31): the floor lowered by the
// band, the plane (the terrain's height) at y = 0, the sphere sunk through the plane into the floor; height policy, offset 0,
// band 0.2: the sphere's part below the plane fades into the ground towards the floor, as CS's depth-offset blend
// fades a mesh into the terrain over 10 units. Steps none and cs.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramBlend.cs --script-exit
//
// Environment: BLEND_DIR (default captures/program_blend), BLEND_MODE (deferred_vsm, the default, stochastic, or pathtraced:
// each step's accumulation.dds at BLEND_PT_SPP samples, default 64). Raster steps capture surface and hdr at a deterministic
// frame (renderer.deterministic, aligned to 64), so steps of one launch compare exactly. The gate (SARP
// scripts/materials_gate.py, check_blend) judges the steps against each other.
using System.IO;
using System.Linq;

[Scenario("program-blend", TimeoutSeconds = 60, Description = "Materials OP7.1: run-time composition with an overlay source.")]
public sealed class ProgramBlend : Scenario
{
    const string Sphere = "dielectric_r40";
    static readonly double[] GroundColour = { 0.35, 0.25, 0.15 };
    const double GroundRoughness = 0.8;

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "blend_programs.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("BLEND_DIR") ?? "captures/program_blend");
        string mode = Environment.GetEnvironmentVariable("BLEND_MODE") ?? "deferred_vsm";
        if (mode is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown BLEND_MODE '{mode}'");
        string steps = Environment.GetEnvironmentVariable("BLEND_STEPS") ?? "main";
        if (steps is not ("main" or "sweep")) throw new ArgumentException($"unknown BLEND_STEPS '{steps}'");
        bool cs = Environment.GetEnvironmentVariable("BLEND_LAYOUT") == "cs";
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("BLEND_PT_SPP"), out var n) && n > 0 ? n : 64u;
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
        root = Path.Combine(root, mode);

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        const double band = 0.2;
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb"), position: (0.0, cs ? -band : 0.0, 0.0)) };
        models.Add(scene.Instantiate(Path.Combine(here, Sphere + ".glb"), position: (0.0, cs ? 0.3 - band : 0.5, 0.0), name: "rock"));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.0, 2.4), target: (0, cs ? 0.2 : 0.45, 0.0));

        // The content path binds the loaded materials to programs of their own: let those land first, or they replace the
        // binding below.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 2) break;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }
        await Bind(ctx, file, "M_blend_rock");
        await Capture(ctx, Path.Combine(root, "none"), "no overlay");

        if (cs) {
            Overlay(ctx, new { @object = "rock", source = "demo.ground", policy = "height", offset = 0.0, band,
                source_a = new[] { 0.0, GroundRoughness, 1.0 }, source_b = GroundColour });
            await Capture(ctx, Path.Combine(root, "cs"), "Community Shaders' blend");
        } else if (steps == "sweep") {
            for (int k = 0; k <= 8; k++) {
                Overlay(ctx, Constant(k / 8.0));
                await Capture(ctx, Path.Combine(root, $"w{k}"), $"w = {k}/8");
            }
        } else {
            Overlay(ctx, Constant(0.0));
            await Capture(ctx, Path.Combine(root, "w0"), "w = 0");
            Overlay(ctx, Constant(0.5));
            await Capture(ctx, Path.Combine(root, "w05"), "w = 0.5");
            Overlay(ctx, Constant(1.0));
            await Capture(ctx, Path.Combine(root, "w1"), "w = 1");
            Overlay(ctx, new { @object = "rock", source = "demo.ground", policy = "height", offset = 0.0, band = 0.3,
                source_a = new[] { 0.5, GroundRoughness, 1.0 }, source_b = GroundColour });
            await Capture(ctx, Path.Combine(root, "height"), "height policy");
        }
        if (!cs) {
            Overlay(ctx, new { @object = "rock", clear = true });
            await Bind(ctx, file, "M_blend_ground");
            await Capture(ctx, Path.Combine(root, "ground"), "ground program");
        }
        ctx.Log($"program-blend: captured ({mode}, {(cs ? "cs" : steps)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static object Constant(double w) => new
    {
        @object = "rock", source = "demo.ground", policy = "constant", weight = w,
        source_a = new[] { 0.0, GroundRoughness, 1.0 }, source_b = GroundColour,
    };

    static void Overlay(ScenarioContext ctx, object args) => ctx.Log($"program-blend: {ctx.Commands.Invoke("material.overlay", args)}");

    static async Task Bind(ScenarioContext ctx, string file, string program)
    {
        ctx.Commands.Invoke("material.program", new { material = Sphere, file, name = program });
        // The binding goes live when its bin does (material.programs counts the pending rows).
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0) { ctx.Log($"program-blend: {program} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); break; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"the program did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

    static uint s_pathTracedSpp;

    // The frames the averaged hdr_pre_upscale capture takes (CS3d; MATERIALS_PRE_UPSCALE_FRAMES overrides it), at most the 30 the
    // deterministic mode runs before the capture frame.
    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        // The record goes up with the next commit: a few frames, then the usual settling.
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        if (s_pathTracedSpp != 0u) {
            // A fresh accumulation of the step's scene (see ProgramInstance.cs).
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = s_pathTracedSpp }, TimeSpan.FromSeconds(30));
        } else {
            var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
            ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 63) / 64 * 64;
            // The HDR before the upscaler, which the gate judges against path tracing, is the mean of PreUpscaleFrames()
            // consecutive frames ending at the same one, all in deterministic mode: the per-frame noise the upscaler's history would
            // hide averages out (CS3d). Ending there keeps the mode's window as it was (a longer one delays the next step's shadows).
            var main = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                at_frame = atFrame, timeout_seconds = 20.0 });
            var preUpscale = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "hdr_pre_upscale.bin"), target = "hdr_pre_upscale",
                frames = PreUpscaleFrames(), average = true, at_frame = atFrame + 1 - PreUpscaleFrames(), timeout_seconds = 20.0 });
            await Task.WhenAll(main, preUpscale);
            ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        }
        ctx.Log($"program-blend: {what} captured to {directory}");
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
