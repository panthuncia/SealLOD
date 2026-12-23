// The thin scattering medium (docs/material/Materials_Cutover.md D139, pre-OP11): make_fixtures.py's thin_medium/ spheres, bound
// by material name to thin_medium/thin_medium.mtlx's programs: a THIN_MEDIUM film over a base, and the base alone:
//   tinted       an amber film, optically thin (tau 0.3), over a blue base
//   milky        a white film, half opaque (tau 2), over a dark red base
// Under the black environment and the sun from the front (direct light, which raster and a one-bounce path tracer both have),
// per mode, steps:
//   empty        no objects (the gate finds the objects as what the base step adds to it)
//   base         the bases alone
//   film         the films over their bases
//   alone_front  upright double-sided panels of the films with nothing under them, the sun in front
//   alone_back   the same panels, the sun behind: lit only by what crosses them
// SARP scripts/materials_gate.py (check_thin_medium) judges each object's light, the film's change over its base and the panels'
// light, raster against path traced.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ThinMedium.cs --script-exit
//
// Environment: THIN_MEDIUM_DIR (default captures/thin_medium), THIN_MEDIUM_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm; ray traced sun shadows are the host's SARP_RT_SHADOWS), THIN_MEDIUM_PT_SPP (default 64).
// Per mode and step: <dir>/<mode>/<step>/: raster surface and hdr at a deterministic frame, and the HDR before the upscaler;
// path traced accumulation.dds. The host must register THIN_MEDIUM (the demo does unless BR_DEMO_THIN_MEDIUM=0).
using System.IO;
using System.Linq;

[Scenario("thin-medium", TimeoutSeconds = 60, Description = "Materials D139: the thin scattering medium, a film over a base.")]
public sealed class ThinMedium : Scenario
{
    static readonly string[] Objects = { "tinted", "milky" };
    static readonly Vec3[] Places = { (-0.55, 0.4, 0.0), (0.55, 0.4, 0.0) };
    static readonly Vec3[] PanelPlaces = { (-0.55, 0.0, 0.0), (0.55, 0.0, 0.0) }; // a panel stands on its origin
    static readonly Vec3 SunInFront = (0.4, -0.7, -0.6), SunBehind = (0.4, -0.7, 0.6);

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "thin_medium");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("THIN_MEDIUM_DIR") ?? "captures/thin_medium");
        string[] modes = (Environment.GetEnvironmentVariable("THIN_MEDIUM_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown THIN_MEDIUM_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("THIN_MEDIUM_PT_SPP"), out var n) && n > 0 ? n : 64u;

        var scene = ctx.Scene;
        // From above, to the left and behind the camera: the spheres' camera sides are lit.
        var sun = scene.DirectionalLight(direction: SunInFront, intensity: 6f);
        var bases = new Dictionary<string, Model>();
        var films = new Dictionary<string, Model>();
        var panels = new Dictionary<string, Model>();
        for (int i = 0; i < Objects.Length; i++) {
            bases[Objects[i]] = scene.Instantiate(Path.Combine(here, $"thin_medium_{Objects[i]}_base.glb"), position: Parked(2 * i), name: Objects[i] + "_base");
            films[Objects[i]] = scene.Instantiate(Path.Combine(here, $"thin_medium_{Objects[i]}.glb"), position: Parked(2 * i + 1), name: Objects[i]);
            panels[Objects[i]] = scene.Instantiate(Path.Combine(here, $"thin_medium_{Objects[i]}_alone.glb"), position: Parked(2 * Objects.Length + i),
                name: Objects[i] + "_alone");
        }
        await Task.WhenAll(bases.Values.Concat(films.Values).Concat(panels.Values).Select(m => m.WhenReady()));
        await WaitForPrograms(ctx, "content programs", -1);
        // Each object's material bound to its program by name (a name binding replaces the row's content binding).
        int programsBefore = ctx.Commands.Invoke("material.programs").GetProperty("programs").GetInt32();
        string document = Path.Combine(here, "thin_medium.mtlx");
        foreach (string o in Objects) {
            ctx.Commands.Invoke("material.program", new { material = $"thin_medium_{o}", file = document, name = $"M_{o}" });
            ctx.Commands.Invoke("material.program", new { material = $"thin_medium_{o}_base", file = document, name = $"M_{o}_base" });
            ctx.Commands.Invoke("material.program", new { material = $"thin_medium_{o}_alone", file = document, name = $"M_{o}_alone" });
        }
        await WaitForPrograms(ctx, "thin-medium programs", programsBefore);
        ctx.Camera.Fov(40).LookAt(eye: (0, 0.7, 3.0), target: (0, 0.4, 0.0));
        Directory.CreateDirectory(root);
        await ctx.WaitUntilStable();
        string target = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", "black.hdr");
        File.Copy(Path.Combine(ctx.ScenarioDirectory, "black.hdr"), target, overwrite: true);
        scene.Environment("black");
        await ctx.Frames(30);
        await ctx.WaitUntilStable();

        void Show(string step)
        {
            sun.Direction = step == "alone_back" ? SunBehind : SunInFront;
            for (int i = 0; i < Objects.Length; i++) {
                bases[Objects[i]].Position = step == "base" ? Places[i] : Parked(2 * i);
                films[Objects[i]].Position = step == "film" ? Places[i] : Parked(2 * i + 1);
                panels[Objects[i]].Position = step.StartsWith("alone_") ? PanelPlaces[i] : Parked(2 * Objects.Length + i);
            }
        }

        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            foreach (string step in new[] { "empty", "base", "film", "alone_front", "alone_back" }) {
                Show(step);
                await Capture(ctx, Path.Combine(root, mode, step), $"{mode}: {step}");
            }
        }
        ctx.Log($"thin-medium: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    // Far below and apart (no floor here: out of the light's reach and the camera's view).
    static Vec3 Parked(int index) => (0.0, -40.0 - 4.0 * index, 0.0);

    static uint s_pathTracedSpp;

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        // Direct light only, as raster has it.
        if (mode == "pathtraced") ctx.Settings.Set("pathTracingMaxBounces", 1u);
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    // No pending rows, and (programsBefore >= 0) more programs than before the bindings.
    static async Task WaitForPrograms(ScenarioContext ctx, string what, int programsBefore)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            int programs = stats.GetProperty("programs").GetInt32();
            if (pending == 0 && frame > 2 && (programsBefore < 0 || programs > programsBefore)) {
                ctx.Log($"thin-medium: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows, {programs} programs)");
                return;
            }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"thin-medium: {what} did not go live: {pending} pending, {programs} programs");
            await ctx.NextFrame();
        }
    }

    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    // As Translucency.cs captures.
    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.Frames(10);
        // A mode's first step waits for the films' pipelines, which take the driver many seconds to build after a shader change
        // (D177); the status is logged if they are still pending.
        try { await ctx.WaitUntilStable(timeout: TimeSpan.FromSeconds(45)); }
        catch (TimeoutException) { ctx.Log($"thin-medium: not stable after 45 s: {ctx.Scene.Status}"); throw; }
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
        ctx.Log($"thin-medium: {what} captured to {directory}");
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
