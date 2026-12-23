// A custom surface node in a Mix with a graph surface (docs/material/Materials_Overhaul_Plan.md OP7.2; Materials_Layered_Study.md
// §6 item 1). custom_surface.mtlx's demo_stripes is a node definition with a surface output and a declared shape (one slab), its
// closure written by HLSL (MaterialsHost/demo_surface_nodes.hlsli). The sphere (dielectric_r40.glb) is bound in turn to:
//   none     M_cs_graph: the graph surface alone (a clay slab)
//   w0       M_cs_mix at material.surfaceMix = 0     -> surfaces equal to none (the endpoint is the graph surface)
//   w05      M_cs_mix at 0.5                         -> half way: hdr change half of ground's
//   w1       M_cs_mix at 1                           -> the node alone: matches ground
//   ground   M_cs_node: the custom node alone
// (step names as ProgramBlend.cs's, so the gate judges both with one check: SARP scripts/materials_gate.py check_blend.)
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/CustomSurface.cs --script-exit
//
// Environment: CUSTOM_SURFACE_DIR (default captures/custom_surface), CUSTOM_SURFACE_MODE (deferred_vsm, the default, stochastic, or
// pathtraced: each step's accumulation.dds at CUSTOM_SURFACE_PT_SPP samples, default 64). Raster steps capture surface and hdr at
// a deterministic frame (renderer.deterministic, aligned to 64), so steps of one launch compare exactly.
using System.IO;
using System.Linq;

[Scenario("custom-surface", TimeoutSeconds = 60, Description = "Materials OP7.2: a custom surface node in a Mix with a graph surface.")]
public sealed class CustomSurface : Scenario
{
    const string Sphere = "dielectric_r40";

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "custom_surface.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("CUSTOM_SURFACE_DIR") ?? "captures/custom_surface");
        string mode = Environment.GetEnvironmentVariable("CUSTOM_SURFACE_MODE") ?? "deferred_vsm";
        if (mode is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown CUSTOM_SURFACE_MODE '{mode}'");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("CUSTOM_SURFACE_PT_SPP"), out var n) && n > 0 ? n : 64u;
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
        root = Path.Combine(root, mode);

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        models.Add(scene.Instantiate(Path.Combine(here, Sphere + ".glb"), position: (0.0, 0.5, 0.0), name: "sphere"));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.0, 2.4), target: (0, 0.45, 0.0));

        // The content path binds the loaded materials to programs of their own: let those land first, or they replace the
        // binding below.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 2) break;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }
        await Bind(ctx, file, "M_cs_graph");
        await Capture(ctx, Path.Combine(root, "none"), "the graph surface");
        await Bind(ctx, file, "M_cs_mix");
        foreach (var (step, w) in new[] { ("w0", 0.0), ("w05", 0.5), ("w1", 1.0) }) {
            ctx.Commands.Invoke("material.dynamic", new { name = Sphere, slot = "surfaceMix", value = w });
            await Capture(ctx, Path.Combine(root, step), $"mix {w}");
        }
        await Bind(ctx, file, "M_cs_node");
        await Capture(ctx, Path.Combine(root, "ground"), "the custom node");
        ctx.Log($"custom-surface: captured ({mode}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static async Task Bind(ScenarioContext ctx, string file, string program)
    {
        ctx.Commands.Invoke("material.program", new { material = Sphere, file, name = program });
        // The binding goes live when its bin does (material.programs counts the pending rows).
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0) { ctx.Log($"custom-surface: {program} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); break; }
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
        ctx.Log($"custom-surface: {what} captured to {directory}");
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
