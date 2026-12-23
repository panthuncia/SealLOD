// Thin-walled diffuse transmission (docs/material/Materials_Overhaul_Plan.md §11.7 OP10.5): make_fixtures.py's translucency/
// objects, each with KHR_materials_diffuse_transmission and as its opaque twin (the same object without it):
//   leaf         an upright double-sided card, backlit by the sun (the sun is behind it, the camera in front)
//   lampshade    an open double-sided tube with a point light inside: its outer wall lit through from within
//   leaf_blend   the leaf blended at opacity 0.5 (the forward bucket), in the leaf's place
// Under the black environment (the sun and the point light alone: direct light, which raster and a one-bounce path tracer both
// have), per mode, steps:
//   empty        no objects (the gate finds the objects as what the opaque step adds to it)
//   opaque       the opaque twins
//   translucent  the translucent objects
// SARP scripts/materials_gate.py (check_translucency) judges each object's light, raster against path traced.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Translucency.cs --script-exit
//
// Environment: TRANSLUCENCY_DIR (default captures/translucency), TRANSLUCENCY_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm; ray traced sun shadows are the host's SARP_RT_SHADOWS), TRANSLUCENCY_PT_SPP (default 64),
// TRANSLUCENCY_OBJECTS (comma list, left to right; default leaf,lampshade).
// Per mode and step: <dir>/<mode>/<step>/: raster surface and hdr at a deterministic frame, and the HDR before the upscaler;
// path traced accumulation.dds.
using System.IO;
using System.Linq;

[Scenario("translucency", TimeoutSeconds = 60, Description = "Materials OP10.5: thin-walled diffuse transmission, a leaf and a lampshade.")]
public sealed class Translucency : Scenario
{
    static readonly Dictionary<string, Vec3> Places = new() {
        ["leaf"] = (-1.15, 0.05, 0.0), ["lampshade"] = (1.15, 0.05, 0.0), ["leaf_blend"] = (-1.15, 0.05, 0.0),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "translucency");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("TRANSLUCENCY_DIR") ?? "captures/translucency");
        string[] modes = (Environment.GetEnvironmentVariable("TRANSLUCENCY_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown TRANSLUCENCY_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("TRANSLUCENCY_PT_SPP"), out var n) && n > 0 ? n : 64u;

        string[] objects = (Environment.GetEnvironmentVariable("TRANSLUCENCY_OBJECTS") ?? "leaf,lampshade").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var o in objects) {
            if (!Places.ContainsKey(o)) throw new ArgumentException($"unknown TRANSLUCENCY_OBJECTS entry '{o}'");
        }

        var scene = ctx.Scene;
        // From behind the objects towards the camera, and down: the leaves' backs face it.
        scene.DirectionalLight(direction: (0.25, -0.55, 1.0), intensity: 6f);
        scene.PointLight(position: (1.15, 0.33, 0.0), intensity: 2.5f, range: 4f, sourceRadius: 0.02f);
        var opaque = new Dictionary<string, Model>();
        var translucent = new Dictionary<string, Model>();
        for (int i = 0; i < objects.Length; i++) {
            opaque[objects[i]] = scene.Instantiate(Path.Combine(here, objects[i] + "_opaque.glb"), position: Parked(2 * i), name: objects[i] + "_opaque");
            translucent[objects[i]] = scene.Instantiate(Path.Combine(here, objects[i] + ".glb"), position: Parked(2 * i + 1), name: objects[i]);
        }
        await Task.WhenAll(opaque.Values.Concat(translucent.Values).Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.2, 3.8), target: (0, 0.4, 0.0));
        Directory.CreateDirectory(root);
        await WaitForPrograms(ctx, "content programs");
        await ctx.WaitUntilStable();
        string target = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", "black.hdr");
        File.Copy(Path.Combine(ctx.ScenarioDirectory, "black.hdr"), target, overwrite: true);
        scene.Environment("black");
        await ctx.Frames(30);
        await ctx.WaitUntilStable();

        void Show(string step)
        {
            for (int i = 0; i < objects.Length; i++) {
                opaque[objects[i]].Position = step == "opaque" ? Places[objects[i]] : Parked(2 * i);
                translucent[objects[i]].Position = step == "translucent" ? Places[objects[i]] : Parked(2 * i + 1);
            }
        }

        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            foreach (string step in new[] { "empty", "opaque", "translucent" }) {
                Show(step);
                await Capture(ctx, Path.Combine(root, mode, step), $"{mode}: {step}");
            }
        }
        ctx.Log($"translucency: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    // Far below and apart (no floor here: out of the lights' reach and the camera's view).
    static Vec3 Parked(int index) => (0.0, -40.0 - 4.0 * index, 0.0);

    static uint s_pathTracedSpp;

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        // Direct light only, as raster has it (the objects light each other in path tracing otherwise).
        if (mode == "pathtraced") ctx.Settings.Set("pathTracingMaxBounces", 1u);
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static async Task WaitForPrograms(ScenarioContext ctx, string what)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0 && frame > 2) { ctx.Log($"translucency: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); return; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"translucency: {what} did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    // As GltfExtensions.cs captures.
    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(20);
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
            var main = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                at_frame = atFrame, timeout_seconds = 20.0 });
            var preUpscale = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "hdr_pre_upscale.bin"), target = "hdr_pre_upscale",
                frames = PreUpscaleFrames(), average = true, at_frame = atFrame + 1 - PreUpscaleFrames(), timeout_seconds = 20.0 });
            await Task.WhenAll(main, preUpscale);
            ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        }
        ctx.Log($"translucency: {what} captured to {directory}");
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
