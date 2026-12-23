// Folds over the demo's record list (docs/material/Materials_Overhaul_Plan.md §11.5, OP9.3; language reference §3.8): the demo's
// record list provider demo.splats (BR_DEMO_SPLATS=1; BasicRenderer/src/Integrations/DemoSplats/BrDemoSplats.h) on the floor, as
// RecordList.cs has it, through fold_layers.mtlx (M_fold_layers: the height blend as two folds, C4; M_fold_layers_stochastic:
// one record per point, C5; M_fold_exact_budget: an exact fold of max 2 over the fit budget) and fold_argmax.mtlx
// (M_fold_argmax: the dominant record's glint, C7). Steps, per mode:
//   <material>   the list available, every texture loaded: one capture per material
//   unavailable  the state's availability word 0 under M_fold_layers: every fold has no element, so the floor is the fold's
//                default (the base grey) everywhere
// Per step <dir>/<mode>/<step>/: raster surface.bin and hdr.bin at a deterministic frame; path traced accumulation.dds.
// <dir>/fold.json holds the demo.splats and material.programs replies after each step.
//
//   set BR_DEMO_SPLATS=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Fold.cs --script-exit
//
// Environment: FOLD_DIR (default captures/fold), FOLD_MODES (comma list of deferred_vsm, stochastic, pathtraced; default
// deferred_vsm), FOLD_PT_SPP (default 64), FOLD_PROFILE=1 (the gate's cost case, Layered Study LS6: per mode, fold_cost.mtlx's
// M_fold_sum and then M_fold_sum_unrolled, the same material unrolled by hand, each profiled as one sampling experiment labelled
// <mode>/fold and <mode>/unrolled instead of captured).
using System.IO;
using System.Linq;
using System.Text.Json;

[Scenario("fold", TimeoutSeconds = 60, Description = "Materials OP9.3: folds over the demo's record list demo.splats.")]
public sealed class Fold : Scenario
{
    static readonly (string File, string Material)[] Materials = {
        ("fold_layers.mtlx", "M_fold_layers"),
        ("fold_layers.mtlx", "M_fold_layers_stochastic"),
        ("fold_layers.mtlx", "M_fold_exact_budget"),
        ("fold_argmax.mtlx", "M_fold_argmax"),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("FOLD_DIR") ?? "captures/fold");
        string[] modes = (Environment.GetEnvironmentVariable("FOLD_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown FOLD_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("FOLD_PT_SPP"), out var n) && n > 0 ? n : 64u;
        // RecordList.cs' textures: a colour texture (sRGB) and two linear ones; record k names texture k % 4 (3: none).
        string[] textures = {
            Path.Combine(here, "coat_checker.png"),
            Path.Combine(here, "bumps_height.png"),
            Path.GetFullPath(Path.Combine(here, "..", "..", "..", "BasicRenderer", "BuiltinTextures", "BlueNoise470.png")),
        };
        ctx.Commands.Invoke("demo.splats", new { available = true, textures });

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var floor = scene.Instantiate(Path.Combine(here, "floor.glb"), name: "fold_floor");
        await floor.WhenReady();
        ctx.Camera.Fov(50).LookAt(eye: (0, 15, 11), target: (0, 0, 0.5));
        Directory.CreateDirectory(root);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 1) break;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }

        if (Environment.GetEnvironmentVariable("FOLD_PROFILE") == "1") {
            string cost = Path.Combine(here, "fold_cost.mtlx");
            foreach (string mode in modes) {
                SetMode(ctx, mode, spp);
                foreach (var (step, material) in new[] { ("fold", "M_fold_sum"), ("unrolled", "M_fold_sum_unrolled") }) {
                    ctx.Commands.Invoke("material.program", new { material = "floor", file = cost, name = material });
                    await WaitUploaded(ctx, true, textures.Length);
                    await ctx.WaitUntilStable();
                    await ctx.Frames(120);
                    await Profile(ctx, $"{mode}/{step}");
                }
            }
            return;
        }

        var report = new Dictionary<string, object>();
        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            string dir = Path.Combine(root, mode);
            ctx.Commands.Invoke("demo.splats", new { available = true });
            foreach (var (file, material) in Materials) {
                ctx.Commands.Invoke("material.program", new { material = "floor", file = Path.Combine(here, file), name = material });
                await WaitUploaded(ctx, true, textures.Length);
                await Capture(ctx, Path.Combine(dir, material), $"{mode}: {material}");
                report[$"{mode}/{material}"] = Snapshot(ctx);
            }
            // Count 0: every fold's default.
            ctx.Commands.Invoke("material.program", new { material = "floor", file = Path.Combine(here, "fold_layers.mtlx"), name = "M_fold_layers" });
            ctx.Commands.Invoke("demo.splats", new { available = false });
            await WaitUploaded(ctx, false, textures.Length);
            await Capture(ctx, Path.Combine(dir, "unavailable"), $"{mode}: the list unavailable");
            report[$"{mode}/unavailable"] = Snapshot(ctx);
            ctx.Commands.Invoke("demo.splats", new { available = true });
        }
        File.WriteAllText(Path.Combine(root, "fold.json"), JsonSerializer.Serialize(report));
        ctx.Log($"fold: captured ({string.Join(",", modes)})");
    }

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static async Task Profile(ScenarioContext ctx, string label)
    {
        ctx.Commands.Invoke("profile.run", new { label });
        double started = ctx.Time;
        while (true) {
            await ctx.NextFrame();
            var status = ctx.Commands.Invoke("profile.status");
            if (!status.GetProperty("active").GetBoolean()) {
                ctx.Log($"fold: {label} profiled, {status.GetProperty("accepted_samples").GetInt64()} samples accepted, "
                    + $"{status.GetProperty("stopping_reason").GetString()}");
                return;
            }
            if (ctx.Time - started > 25.0) throw new TimeoutException($"profiling {label} did not finish in 25 s");
        }
    }

    static Dictionary<string, object> Snapshot(ScenarioContext ctx) => new()
    {
        ["splats"] = JsonSerializer.Deserialize<JsonElement>(ctx.Commands.Invoke("demo.splats").GetRawText()),
        ["programs"] = JsonSerializer.Deserialize<JsonElement>(ctx.Commands.Invoke("material.programs").GetRawText()),
    };

    // The program live (no pending rows) and the upload pass's last upload holding `available` and every texture's handle.
    static async Task WaitUploaded(ScenarioContext ctx, bool available, int textures)
    {
        await ctx.Frames(5);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            var splats = ctx.Commands.Invoke("demo.splats");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            bool uploadedAvailable = splats.GetProperty("uploaded_available").GetBoolean();
            int ready = splats.GetProperty("uploaded_textures_ready").GetInt32();
            if (pending == 0 && uploadedAvailable == available && ready == textures) {
                break;
            }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"demo.splats did not settle: {pending} pending; {splats.GetRawText()}");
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
        ctx.Log($"fold: {what} captured to {directory}");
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
