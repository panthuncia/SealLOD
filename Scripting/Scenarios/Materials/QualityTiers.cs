// The quality tiers (docs/material/Materials_Fit.md section 8): quality_tiers.mtlx's coated paint and copper on the floor, at each
// tier through material.program's `quality`, and at low through the document's own (M_quality_low, orgmquality). Steps, per mode:
// high, medium, low, document_low. Per step <dir>/<mode>/<step>/: raster surface.bin, hdr.bin and hdr_pre_upscale.bin at a
// deterministic frame; path traced accumulation.dds, which takes the high tier's plan at every step.
//
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/QualityTiers.cs --script-exit
//
// Environment: QUALITY_DIR (default captures/quality_tiers), QUALITY_MODES (comma list of deferred_vsm, stochastic, pathtraced;
// default deferred_vsm), QUALITY_PT_SPP (default 64), QUALITY_LIGHTS (default 0: instead of the sun, that many coloured point lights
// without shadows over the floor, which stochastic lighting has to choose between; deferred is then the noise-free image to compare with),
// QUALITY_PASSES (1: log every pass's GPU time at each step, passes.timing).
using System.IO;
using System.Linq;

[Scenario("quality-tiers", TimeoutSeconds = 60, Description = "One layered material at each quality tier.")]
public sealed class QualityTiers : Scenario
{
    static readonly (string Step, string Material, string Quality)[] Steps = {
        ("high", "M_quality", "high"),
        ("medium", "M_quality", "medium"),
        ("low", "M_quality", "low"),
        ("document_low", "M_quality_low", ""),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("QUALITY_DIR") ?? "captures/quality_tiers");
        string[] modes = (Environment.GetEnvironmentVariable("QUALITY_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown QUALITY_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("QUALITY_PT_SPP"), out var n) && n > 0 ? n : 64u;
        var scene = ctx.Scene;
        int lights = int.TryParse(Environment.GetEnvironmentVariable("QUALITY_LIGHTS"), out var count) ? count : 0;
        if (lights == 0) scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        for (int i = 0; i < lights; i++) {
            // A golden-angle spiral over the visible floor, at heights from 0.6 to 2.2.
            double radius = 7.0 * Math.Sqrt((i + 0.5) / lights), angle = i * 2.399963;
            double hue = i * 0.618034 % 1.0 * 2.0 * Math.PI;
            scene.PointLight((radius * Math.Cos(angle), 0.6 + 1.6 * (i * 0.7549 % 1.0), radius * Math.Sin(angle)), intensity: 60f,
                color: (0.6 + 0.4 * Math.Cos(hue), 0.6 + 0.4 * Math.Cos(hue - 2.0944), 0.6 + 0.4 * Math.Cos(hue + 2.0944)), shadows: false);
        }
        var floor = scene.Instantiate(Path.Combine(here, "floor.glb"), name: "quality_floor");
        await floor.WhenReady();
        ctx.Camera.Fov(50).LookAt(eye: (0, 15, 11), target: (0, 0, 0.5));
        Directory.CreateDirectory(root);
        await WaitLive(ctx);
        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            foreach (var (step, material, quality) in Steps) {
                ctx.Commands.Invoke("material.program", new { material = "floor", file = Path.Combine(here, "quality_tiers.mtlx"), name = material, quality });
                await ctx.Frames(5);
                await WaitLive(ctx);
                await Capture(ctx, Path.Combine(root, mode, step), $"{mode}: {step}");
                if (Environment.GetEnvironmentVariable("QUALITY_PASSES") == "1") {
                    await ctx.Frames(120);
                    ctx.Log($"quality tiers: passes {mode} {step} {ctx.Commands.Invoke("passes.timing").GetRawText()}");
                }
            }
        }
        ctx.Log($"quality tiers: captured ({string.Join(",", modes)})");
    }

    static async Task WaitLive(ScenarioContext ctx)
    {
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 1) return;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the programs did not go live");
            await ctx.NextFrame();
        }
    }

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static uint s_pathTracedSpp;

    // The frames the averaged hdr_pre_upscale capture takes (CS3d; MATERIALS_PRE_UPSCALE_FRAMES overrides it), at most the 30 the
    // deterministic mode runs before the capture frame.
    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(20);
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
        ctx.Log($"quality tiers: {what} captured to {directory}");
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
