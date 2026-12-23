// Registered kinds per pixel (docs/material/Materials_Overhaul_Plan.md §11.4, OP8.1's exit gate T3): the example module's
// closure kinds EXTERNAL_DIFFUSE and EXTERNAL_TWO_TONE (a 32-byte record) mixed with a Slab, under a coat, and its extension
// EXAMPLE_BRUSH, which the demo registers at startup (Plugins/ExampleMaterialKinds). Five spheres in a row on the floor, each
// bound in turn to kind_mix.mtlx's programs (see its header):
//   0 dielectric_r05   M_km_diffuse       | M_km_mix_tex       | M_km_slab        Mix, w per pixel from a texture's channel
//   1 dielectric_r20   M_km_diffuse       | M_km_mix_ramp      | M_km_slab        Mix, w per pixel from a procedural ramp
//   2 dielectric_r40   M_km_coat_diffuse  | M_km_coat_mix      | M_km_coat_slab   Layer(coat, Mix(...)), the ramp
//   3 dielectric_r60   M_km_two_tone      | M_km_mix_two_tone  | M_km_slab        the 32-byte kind alone and in a Mix
//   4 dielectric_r80   M_km_brush_plain   | M_km_brush         | M_km_brush_plain the brush extension, per-pixel amplitude
// Steps (step names as ProgramBlend.cs's where they mean the same):
//   none     the first column: the w = 0 endpoints, single-kind programs
//   w0       the second column at kindMix 0, kindPixel 0   -> equal to none (the endpoint is the single-kind program)
//   w05      kindMix 0.5                                   -> half way: the change half of ground's (spheres 0-3)
//   w1       kindMix 1                                     -> equal to ground
//   pixel    kindMix 0, kindPixel 1: w per pixel (spheres 0-3, between the endpoints); sphere 4 brushed, its amplitude per pixel
//   ground   the third column: the w = 1 endpoints
// SARP scripts/materials_gate.py (check_kind_mix) judges the steps, per sphere, and raster against path traced.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/KindMix.cs --script-exit
//
// Environment: KIND_MIX_DIR (default captures/kind_mix), KIND_MIX_MODES (comma list of deferred_vsm, stochastic, pathtraced;
// default deferred_vsm,stochastic), KIND_MIX_PT_SPP (default 64). Per mode and step: <dir>/<mode>/<step>/: raster surface and hdr
// at a deterministic frame (renderer.deterministic, aligned to 64), so the steps of one launch compare exactly; path traced
// accumulation.dds. <dir>/kind_mix.json lists the spheres in screen order, left to right.
using System.IO;
using System.Linq;

[Scenario("kind-mix", TimeoutSeconds = 60, Description = "Materials OP8.1: registered closure kinds and a registered extension per pixel.")]
public sealed class KindMix : Scenario
{
    static readonly (string Sphere, string None, string Mixed, string Ground, string What)[] Spheres =
    {
        ("dielectric_r05", "M_km_diffuse", "M_km_mix_tex", "M_km_slab", "mix-texture"),
        ("dielectric_r20", "M_km_diffuse", "M_km_mix_ramp", "M_km_slab", "mix-ramp"),
        ("dielectric_r40", "M_km_coat_diffuse", "M_km_coat_mix", "M_km_coat_slab", "coat-mix"),
        ("dielectric_r60", "M_km_two_tone", "M_km_mix_two_tone", "M_km_slab", "two-tone"),
        ("dielectric_r80", "M_km_brush_plain", "M_km_brush", "M_km_brush_plain", "brush"),
    };
    const double Spacing = 1.15;

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "kind_mix.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("KIND_MIX_DIR") ?? "captures/kind_mix");
        string[] modes = (Environment.GetEnvironmentVariable("KIND_MIX_MODES") ?? "deferred_vsm,stochastic").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown KIND_MIX_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("KIND_MIX_PT_SPP"), out var n) && n > 0 ? n : 64u;

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        for (int i = 0; i < Spheres.Length; i++) {
            models.Add(scene.Instantiate(Path.Combine(here, Spheres[i].Sphere + ".glb"), position: ((i - 2.0) * Spacing, 0.5, 0.0), name: $"sphere{i}"));
        }
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.7, 5.2), target: (0, 0.45, 0.0));
        Directory.CreateDirectory(root);
        File.WriteAllText(Path.Combine(root, "kind_mix.json"), "{\"spheres\": [" + string.Join(", ", Spheres.Select(s => $"\"{s.What}\"")) + "]}");

        // The content path binds the loaded materials to programs of their own: let those land first, or they replace the
        // bindings below.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= Spheres.Length + 1) break;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }

        foreach (string mode in modes) {
            ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
            ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
            ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
            ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
            s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
            string dir = Path.Combine(root, mode);

            SetWeights(ctx, 0.0, 0.0);
            await Bind(ctx, file, s => s.None);
            await Capture(ctx, Path.Combine(dir, "none"), $"{mode}: the w = 0 endpoints");
            await Bind(ctx, file, s => s.Mixed);
            foreach (var (step, mix, pixel) in new[] { ("w0", 0.0, 0.0), ("w05", 0.5, 0.0), ("w1", 1.0, 0.0), ("pixel", 0.0, 1.0) }) {
                SetWeights(ctx, mix, pixel);
                await Capture(ctx, Path.Combine(dir, step), $"{mode}: kindMix {mix}, kindPixel {pixel}");
            }
            SetWeights(ctx, 0.0, 0.0);
            await Bind(ctx, file, s => s.Ground);
            await Capture(ctx, Path.Combine(dir, "ground"), $"{mode}: the w = 1 endpoints");
        }
        ctx.Log($"kind-mix: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static void SetWeights(ScenarioContext ctx, double mix, double pixel)
    {
        foreach (var s in Spheres) {
            ctx.Commands.Invoke("material.dynamic", new { name = s.Sphere, slot = "material.kindMix", value = mix });
            ctx.Commands.Invoke("material.dynamic", new { name = s.Sphere, slot = "material.kindPixel", value = pixel });
        }
    }

    static async Task Bind(ScenarioContext ctx, string file, Func<(string Sphere, string None, string Mixed, string Ground, string What), string> program)
    {
        foreach (var s in Spheres) ctx.Commands.Invoke("material.program", new { material = s.Sphere, file, name = program(s) });
        // The bindings go live when their bins do (material.programs counts the pending rows).
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0) { ctx.Log($"kind-mix: {string.Join(", ", Spheres.Select(program))} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); break; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"the programs did not go live: {pending} pending");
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
        ctx.Log($"kind-mix: {what} captured to {directory}");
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
