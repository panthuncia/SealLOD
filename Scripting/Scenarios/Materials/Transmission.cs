// Specular transmission (docs/material/Materials_Overhaul_Plan.md §11.7 OP10.9): make_fixtures.py's transmission/ objects, each
// with KHR_materials_transmission (and _volume, _dispersion) and as its opaque twin, in a row before a checker backdrop:
//   glass        a clear thick sphere (IOR 1.5)
//   frosted      a rough thick sphere (roughness 0.4): the rough dielectric and its energy compensation
//   absorber     a thick box with an absorbing volume (Beer-Lambert)
//   water_glass  a glass box around a water box (nested volumes)
//   pane         a thin-walled tinted card (straight through)
//   prism        a dispersive sphere (V_d 20): colour fringes in the path tracer
// Per mode, steps:
//   empty        the backdrop alone (the gate finds the objects as what the opaque step adds to it)
//   opaque       the opaque twins
//   transmissive the transmitting objects
//   furnace      the transmitting objects alone under the uniform white environment (furnace.hdr), no lights, no backdrop: a
//                lossless dielectric (glass, frosted, pane) vanishes into it
// SARP scripts/materials_gate.py (check_transmission) judges them.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Transmission.cs --script-exit
//
// Environment: TRANSMISSION_DIR (default captures/transmission), TRANSMISSION_MODES (comma list of deferred_vsm, deferred_rt (ray
// traced sun shadows, D168), stochastic, pathtraced; default deferred_vsm), TRANSMISSION_PT_SPP (default 64), TRANSMISSION_STEPS (a comma list of the steps above; default
// all), TRANSMISSION_SUN (the sun's direction x,y,z; default 0.3,-0.6,-1). Per mode and step: <dir>/<mode>/<step>/: raster
// surface and hdr at a deterministic frame, and the HDR before the upscaler;
// path traced accumulation.dds.
using System.IO;
using System.Linq;

[Scenario("transmission", TimeoutSeconds = 60, Description = "Materials OP10.9: specular transmission, volumes and dispersion.")]
public sealed class Transmission : Scenario
{
    static readonly string[] Objects = { "glass", "frosted", "absorber", "water_glass", "pane", "prism" };
    static readonly double[] Lift = { 0.3, 0.3, 0.0, 0.0, 0.0, 0.3 };
    static readonly string[] Steps = { "empty", "opaque", "transmissive", "furnace" };

    static Vec3 Place(int i) => (-1.625 + 0.65 * i, Lift[i], 0.0);

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "transmission");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("TRANSMISSION_DIR") ?? "captures/transmission");
        string[] modes = (Environment.GetEnvironmentVariable("TRANSMISSION_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "deferred_rt" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown TRANSMISSION_MODES entry '{m}'");
        }
        string[] steps = Environment.GetEnvironmentVariable("TRANSMISSION_STEPS") is { Length: > 0 } only
            ? only.Split(',', StringSplitOptions.RemoveEmptyEntries) : Steps;
        foreach (var s in steps) {
            if (!Steps.Contains(s)) throw new ArgumentException($"unknown TRANSMISSION_STEPS entry '{s}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("TRANSMISSION_PT_SPP"), out var n) && n > 0 ? n : 64u;

        var scene = ctx.Scene;
        // TRANSMISSION_SUN (x,y,z) moves the sun: the shadow case (D168) lights from below, so the objects' shadows fall on the
        // backdrop above them, apart from the objects.
        Vec3 sunDirection = (0.3, -0.6, -1.0);
        if (Environment.GetEnvironmentVariable("TRANSMISSION_SUN") is { Length: > 0 } sunText) {
            var c = sunText.Split(',').Select(t => double.Parse(t, System.Globalization.CultureInfo.InvariantCulture)).ToArray();
            sunDirection = (c[0], c[1], c[2]);
        }
        var sun = scene.DirectionalLight(direction: sunDirection, intensity: 4f);
        var backdrop = scene.Instantiate(Path.Combine(here, "backdrop.glb"), position: (0.0, 0.0, -0.9), name: "backdrop");
        var opaque = new Dictionary<string, Model>();
        var transmissive = new Dictionary<string, List<Model>>();
        for (int i = 0; i < Objects.Length; i++) {
            string o = Objects[i];
            opaque[o] = scene.Instantiate(Path.Combine(here, o + "_opaque.glb"), position: Parked(2 * i), name: o + "_opaque");
            transmissive[o] = o == "water_glass"
                ? new List<Model> { scene.Instantiate(Path.Combine(here, "water_glass_outer.glb"), position: Parked(2 * i + 1), name: "water_glass_outer"),
                    scene.Instantiate(Path.Combine(here, "water_glass_inner.glb"), position: Parked(2 * i + 1), name: "water_glass_inner") }
                : new List<Model> { scene.Instantiate(Path.Combine(here, o + ".glb"), position: Parked(2 * i + 1), name: o) };
        }
        await Task.WhenAll(opaque.Values.Concat(transmissive.Values.SelectMany(l => l)).Append(backdrop).Select(m => m.WhenReady()));
        ctx.Camera.Fov(50).LookAt(eye: (0, 1.0, 3.4), target: (0, 0.35, 0.0));
        Directory.CreateDirectory(root);
        await WaitForPrograms(ctx, "content programs");
        await ctx.WaitUntilStable();
        string environments = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment");
        File.Copy(Path.Combine(ctx.ScenarioDirectory, "black.hdr"), Path.Combine(environments, "black.hdr"), overwrite: true);
        File.Copy(Path.Combine(ctx.ScenarioDirectory, "furnace.hdr"), Path.Combine(environments, "furnace.hdr"), overwrite: true);
        scene.Environment("black");
        await ctx.Frames(30);
        await ctx.WaitUntilStable();

        void Show(string step)
        {
            for (int i = 0; i < Objects.Length; i++) {
                opaque[Objects[i]].Position = step == "opaque" ? Place(i) : Parked(2 * i);
                foreach (var m in transmissive[Objects[i]]) m.Position = step is "transmissive" or "furnace" ? Place(i) : Parked(2 * i + 1);
            }
            backdrop.Position = step == "furnace" ? Parked(2 * Objects.Length) : (0.0, 0.0, -0.9);
        }

        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            foreach (string step in steps) {
                bool furnace = step == "furnace";
                scene.Environment(furnace ? "furnace" : "black");
                sun.Intensity = furnace ? 0f : 4f;
                Show(step);
                await Capture(ctx, Path.Combine(root, mode, step), $"{mode}: {step}");
            }
        }
        ctx.Log($"transmission: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    // Far below and apart (no floor here: out of the lights' reach and the camera's view).
    static Vec3 Parked(int index) => (0.0, -40.0 - 4.0 * index, 0.0);

    static uint s_pathTracedSpp;
    static bool s_rayTracedShadows;

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        // Set only around the mode that uses it: the other modes' launches keep their graph as before (D168's gate case).
        if (mode == "deferred_rt" || s_rayTracedShadows) {
            ctx.Settings.Set("enableRayTracedShadows", mode == "deferred_rt");
            s_rayTracedShadows = mode == "deferred_rt";
        }
        // A path through glass takes a bounce per interface: enough for the spheres' internal reflections.
        if (mode == "pathtraced") ctx.Settings.Set("pathTracingMaxBounces", 24u);
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static async Task WaitForPrograms(ScenarioContext ctx, string what)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0 && frame > 2) { ctx.Log($"transmission: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); return; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"transmission: {what} did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    // As Translucency.cs captures.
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
        ctx.Log($"transmission: {what} captured to {directory}");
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
