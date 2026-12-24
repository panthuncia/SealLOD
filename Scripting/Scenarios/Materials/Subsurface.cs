// Volumetric subsurface (docs/material/Materials_Overhaul_Plan.md §11.7 OP10.6): make_fixtures.py's subsurface/ objects, each
// with ORG_materials_subsurface and as its local fallback (the same object with a plain material of base colour A, the
// subsurface's albedo):
//   slab      a thick box (mean free path a few millimetres): the path tracer's random walk carries the fallback's energy
//   sphere    a sphere whose mean free path is a fifth of its radius: light spreads through it, and a point light behind it
//             shows through (recorded)
//   slab_blend  the slab blended at opacity 0.5 (the forward bucket), in the slab's place
//   sphere_skinned  the sphere as a skinned mesh, which the ray tracing scene leaves out: its light leaves where it entered
// Under the black environment (the sun and the point light alone), per mode, steps:
//   empty       no objects (the gate finds the objects as what the fallback step adds to it)
//   fallback    the fallback twins
//   subsurface  the subsurface objects (raster shades the local fallback; path traced, the random walk)
// SARP scripts/materials_gate.py (check_subsurface) judges each object's light.
// OP10.7 (the hybrid estimator; BR_PT_SUBSURFACE_WALK=1 runs the walk instead, the reference): SUBSURFACE_SWEEP (a comma list of
// scales) captures only steps sweep_<scale>, the subsurface sphere alone at that scale (the scale sweep: object size over mean free
// path); SUBSURFACE_NOISE_SPP (samples n) captures only steps noise_a, the subsurface objects at n samples, and noise_b at 16 n (an
// accumulation restarts the same sample sequence, so the noise is noise_a's error against the converged noise_b).
// check_subsurface_hybrid judges them.
// OP10.7 (raster's ray traced subsurface pass, RayTracedSubsurfacePass.h, on by default where ray tracing is): raster's subsurface
// step is the pass's; step local is the same with enableRayTracedSubsurface off (the local fallback, OP10.6's check).
// OP10.8: step local also turns enableScreenSpaceSubsurface off (the screen-space pass runs where the ray traced one is not built);
// with BR_RT_SUBSURFACE=0 the subsurface step is the screen-space pass's. The script restores both settings as it found them.
// SUBSURFACE_MOTION=1 captures only steps motion_fallback and motion_subsurface: the twins, then the subsurface objects, turning
// SUBSURFACE_MOTION_DEGREES (default 2) about the vertical every frame, the HDR before the upscaler at two consecutive frames (a_ and
// b_ prefixes): their change on the subsurface objects beyond the twins' is the pass's temporal instability.
// check_subsurface_raster judges raster against the walk, the sweep and the motion.
// SUBSURFACE_MIRROR=1 lays a metal mirror (mirror.glb) under the objects in every step and turns ray traced reflections on: a
// reflected subsurface surface shades its local fallback, so the mirror shows the subsurface step's objects as the fallback step's.
// check_subsurface_forward judges that and the blended slab.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Subsurface.cs --script-exit
//
// Environment: SUBSURFACE_DIR (default captures/subsurface), SUBSURFACE_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm), SUBSURFACE_PT_SPP (default 64), SUBSURFACE_STEPS (comma list of the plain steps to take; default
// empty,fallback,subsurface,local), SUBSURFACE_OBJECTS (comma list, left to right; default slab,sphere). Per mode and step: <dir>/<mode>/<step>/: raster surface and
// hdr at a deterministic frame, and the HDR before the upscaler; path traced accumulation.dds.
using System.IO;
using System.Linq;

[Scenario("subsurface", TimeoutSeconds = 60, Description = "Materials OP10.6: volumetric subsurface, a thick slab and a sphere, with their local fallbacks.")]
public sealed class Subsurface : Scenario
{
    static readonly Dictionary<string, Vec3> Places = new() {
        ["slab"] = (-0.75, 0.0, 0.0), ["sphere"] = (0.75, 0.3, 0.0), ["slab_blend"] = (-0.75, 0.0, 0.0),
        ["sphere_skinned"] = (0.0, 0.3, 0.0),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "subsurface");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("SUBSURFACE_DIR") ?? "captures/subsurface");
        string[] modes = (Environment.GetEnvironmentVariable("SUBSURFACE_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown SUBSURFACE_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("SUBSURFACE_PT_SPP"), out var n) && n > 0 ? n : 64u;
        string[] sweep = (Environment.GetEnvironmentVariable("SUBSURFACE_SWEEP") ?? "").Split(',', StringSplitOptions.RemoveEmptyEntries);
        uint noiseSpp = uint.TryParse(Environment.GetEnvironmentVariable("SUBSURFACE_NOISE_SPP"), out var ns) && ns > 0 ? ns : 0u;
        bool motion = Environment.GetEnvironmentVariable("SUBSURFACE_MOTION") == "1";
        double motionDegrees = double.TryParse(Environment.GetEnvironmentVariable("SUBSURFACE_MOTION_DEGREES"), System.Globalization.NumberStyles.Float,
            System.Globalization.CultureInfo.InvariantCulture, out var md) ? md : 2.0;
        string[] steps = sweep.Length > 0 ? sweep.Select(x => "sweep_" + x.Trim()).ToArray()
            : noiseSpp > 0 ? new[] { "noise_a", "noise_b" }
            : motion ? new[] { "motion_fallback", "motion_subsurface" }
            : Environment.GetEnvironmentVariable("SUBSURFACE_STEPS") is { Length: > 0 } only ? only.Split(',', StringSplitOptions.RemoveEmptyEntries)
            : new[] { "empty", "fallback", "subsurface", "local" };

        string[] objects = (Environment.GetEnvironmentVariable("SUBSURFACE_OBJECTS") ?? "slab,sphere").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var o in objects) {
            if (!Places.ContainsKey(o)) throw new ArgumentException($"unknown SUBSURFACE_OBJECTS entry '{o}'");
        }
        bool mirror = Environment.GetEnvironmentVariable("SUBSURFACE_MIRROR") == "1";

        var scene = ctx.Scene;
        // From above, to the side and in front of the objects (their lit faces toward the camera); a point light behind the sphere.
        scene.DirectionalLight(direction: (0.35, -0.75, -0.55), intensity: 4f);
        scene.PointLight(position: (0.75, 0.3, -0.55), intensity: 1.5f, range: 3f, sourceRadius: 0.02f);
        var fallback = new Dictionary<string, Model>();
        var subsurface = new Dictionary<string, Model>();
        for (int i = 0; i < objects.Length; i++) {
            fallback[objects[i]] = scene.Instantiate(Path.Combine(here, objects[i] + "_fallback.glb"), position: Parked(2 * i), name: objects[i] + "_fallback");
            subsurface[objects[i]] = scene.Instantiate(Path.Combine(here, objects[i] + ".glb"), position: Parked(2 * i + 1), name: objects[i]);
        }
        await Task.WhenAll(fallback.Values.Concat(subsurface.Values).Select(m => m.WhenReady()));
        if (mirror) {
            await scene.Instantiate(Path.Combine(here, "mirror.glb"), position: (0.0, -0.02, 0.0), name: "mirror").WhenReady();
            ctx.Settings.Set("enableRayTracedReflections", true);
        }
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
            bool swept = step.StartsWith("sweep_");
            bool shown = step is "subsurface" or "local" or "motion_subsurface" || step.StartsWith("noise_");
            float scale = swept ? float.Parse(step.Substring(6), System.Globalization.CultureInfo.InvariantCulture) : 1f;
            for (int i = 0; i < objects.Length; i++) {
                fallback[objects[i]].Position = step is "fallback" or "motion_fallback" ? Places[objects[i]] : Parked(2 * i);
                subsurface[objects[i]].Position = shown || (swept && objects[i] == "sphere") ? Places[objects[i]] : Parked(2 * i + 1);
                subsurface[objects[i]].Scaled(objects[i] == "sphere" ? scale : 1f);
            }
        }

        // The settings as the launch set them (BR_RT_SUBSURFACE, BR_SS_SUBSURFACE): steps other than local keep them.
        bool rayTracedSetting = ctx.Settings.GetBool("enableRayTracedSubsurface");
        bool screenSpaceSetting = ctx.Settings.GetBool("enableScreenSpaceSubsurface");
        bool rayTraced = true;
        foreach (string mode in modes) {
            SetMode(ctx, mode, noiseSpp > 0 ? noiseSpp : spp);
            foreach (string step in steps) {
                Show(step);
                if (step == "noise_b") SetMode(ctx, mode, 16u * noiseSpp);
                // Raster's local fallback: the ray traced subsurface pass off for this step (a graph rebuild).
                if (mode != "pathtraced" && rayTraced != (step != "local")) {
                    rayTraced = step != "local";
                    // Screen space first going to local and last coming back, so no graph between the two has the screen-space pass
                    // where the ray traced one was.
                    if (!rayTraced) ctx.Settings.Set("enableScreenSpaceSubsurface", false);
                    ctx.Settings.Set("enableRayTracedSubsurface", rayTraced && rayTracedSetting);
                    if (rayTraced) ctx.Settings.Set("enableScreenSpaceSubsurface", screenSpaceSetting);
                }
                if (step.StartsWith("motion_")) {
                    await CaptureMotion(ctx, Path.Combine(root, mode, step), step == "motion_fallback" ? fallback.Values : subsurface.Values, motionDegrees);
                    continue;
                }
                await Capture(ctx, Path.Combine(root, mode, step), $"{mode}: {step}");
            }
            if (!rayTraced) {
                rayTraced = true;
                ctx.Settings.Set("enableRayTracedSubsurface", rayTracedSetting);
                ctx.Settings.Set("enableScreenSpaceSubsurface", screenSpaceSetting);
            }
        }
        ctx.Log($"subsurface: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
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
        // Direct light only, as raster has it: the walk's entry, scatterings and exit take one bounce (pathTrace.lib.hlsl).
        if (mode == "pathtraced") ctx.Settings.Set("pathTracingMaxBounces", 1u);
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static async Task WaitForPrograms(ScenarioContext ctx, string what)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0 && frame > 2) { ctx.Log($"subsurface: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); return; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"subsurface: {what} did not go live: {pending} pending");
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
        ctx.Log($"subsurface: {what} captured to {directory}");
    }

    // Two consecutive frames of the HDR before the upscaler while the shown objects turn every frame.
    static async Task CaptureMotion(ScenarioContext ctx, string directory, IEnumerable<Model> turning, double degreesPerFrame)
    {
        var models = turning.ToArray();
        double angle = 0.0;
        async Task Turn(int frames)
        {
            for (int k = 0; k < frames; k++) {
                angle += degreesPerFrame;
                foreach (var m in models) m.Rotation = Quat.AxisAngle((0, 1, 0), angle);
                await ctx.NextFrame();
            }
        }
        await Turn(10);
        await ctx.WaitUntilStable();
        await Turn(40);
        // Not in deterministic mode, which holds the scripted transforms still: the twins' change (motion and jitter) is the baseline.
        var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        ulong atFrame = det.GetProperty("frame").GetUInt64() + 30;
        // One job over eight consecutive frames (f1..f8): the judge compares neighbours. The renderer takes scripted transforms
        // every two to four frames, not every frame, so a pair alone may hold still; the judge averages the seven pairs.
        var job = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "f{frame}_hdr_pre_upscale.bin"), target = "hdr_pre_upscale",
            frames = 8, at_frame = atFrame, timeout_seconds = 20.0 });
        // Turn on every frame through the captured ones (the job can finish before its last frame is drawn).
        while (ctx.Commands.Invoke("renderer.deterministic").GetProperty("frame").GetUInt64() <= atFrame + 9) await Turn(1);
        await job;
        foreach (var m in models) m.Rotation = Quat.AxisAngle((0, 1, 0), 0.0);
        ctx.Log($"subsurface: motion captured to {directory}");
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
