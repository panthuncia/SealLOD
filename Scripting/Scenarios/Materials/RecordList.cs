// Record lists and texture handles from data (docs/material/Materials_Overhaul_Plan.md §11.5, OP9.2): the demo's record list
// provider demo.splats (BR_DEMO_SPLATS=1; BasicRenderer/src/Integrations/DemoSplats/BrDemoSplats.h) on the floor, through
// record_list.mtlx's M_record_list. The list covers x, z in [-8, 8] m in a 4 x 4 grid of 4 m tiles, 0 to 3 records a tile (four
// tiles empty), each record a texture handle (record k: texture k % 4 of the three this script names, 3 no texture), a tint and a
// planar scale. Tiles with no record show the base grey, one record its tinted texture, two or more the average of records 0
// and 1; outside the region the floor is grey too. Steps:
//   splats       the list available, every texture loaded and its handle uploaded
//   unavailable  the state's availability word 0: every read is empty (count 0), the whole floor grey
// Per step <dir>/<mode>/<step>/: raster surface.bin and hdr.bin at a deterministic frame and raw_defaults.bin, the provider
// defaults debug view (output type 80: magenta where a read took its default); path traced accumulation.dds. <dir>/record_list.json
// holds the demo.splats and material.programs replies after each step.
//
//   set BR_DEMO_SPLATS=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/RecordList.cs --script-exit
//
// Environment: RECORD_LIST_DIR (default captures/record_list), RECORD_LIST_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm), RECORD_LIST_PT_SPP (default 64), RECORD_LIST_PROFILE=1 (the gate's cost case, Layered Study
// LS3: per mode, M_record_list and then M_record_list_const, the same graph with constant texture handles, each profiled as one
// sampling experiment labelled <mode>/list and <mode>/const instead of captured; the launch's sampling config names the passes).
using System.IO;
using System.Linq;
using System.Text.Json;

[Scenario("record-list", TimeoutSeconds = 60, Description = "Materials OP9.2: the demo's record list demo.splats, texture handles from data.")]
public sealed class RecordList : Scenario
{
    const uint ProviderDefaultsOutput = 80u; // OutputTypes.h MATERIAL_PROVIDER_DEFAULTS

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "record_list.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("RECORD_LIST_DIR") ?? "captures/record_list");
        string[] modes = (Environment.GetEnvironmentVariable("RECORD_LIST_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown RECORD_LIST_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("RECORD_LIST_PT_SPP"), out var n) && n > 0 ? n : 64u;
        // The textures records name: a colour texture (loaded as sRGB: its handle carries the sRGB-view bit) and two linear ones.
        string[] textures = {
            Path.Combine(here, "coat_checker.png"),
            Path.Combine(here, "bumps_height.png"),
            Path.GetFullPath(Path.Combine(here, "..", "..", "..", "BasicRenderer", "BuiltinTextures", "BlueNoise470.png")),
        };
        ctx.Commands.Invoke("demo.splats", new { available = true, textures });

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var floor = scene.Instantiate(Path.Combine(here, "floor.glb"), name: "splat_floor");
        await floor.WhenReady();
        ctx.Camera.Fov(50).LookAt(eye: (0, 15, 11), target: (0, 0, 0.5));
        Directory.CreateDirectory(root);
        // The content path binds the floor's material to a program of its own: let it land first.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 1) break;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }
        ctx.Commands.Invoke("material.program", new { material = "floor", file, name = "M_record_list" });

        var report = new Dictionary<string, object>();
        if (Environment.GetEnvironmentVariable("RECORD_LIST_PROFILE") == "1") {
            foreach (string mode in modes) {
                SetMode(ctx, mode, spp);
                foreach (var (step, material) in new[] { ("list", "M_record_list"), ("const", "M_record_list_const") }) {
                    ctx.Commands.Invoke("material.program", new { material = "floor", file, name = material });
                    await WaitUploaded(ctx, true, textures.Length);
                    await ctx.WaitUntilStable();
                    await ctx.Frames(120);
                    await Profile(ctx, $"{mode}/{step}");
                }
            }
            return;
        }
        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            string dir = Path.Combine(root, mode);

            ctx.Commands.Invoke("demo.splats", new { available = true });
            await WaitUploaded(ctx, true, textures.Length);
            await Capture(ctx, Path.Combine(dir, "splats"), $"{mode}: the list available");
            report[$"{mode}/splats"] = Snapshot(ctx);

            // The frame-missing case: the state says unavailable, so every read is empty (count 0: the base grey). Also the
            // gate's reference for the splats' change in each mode (raster against path traced).
            ctx.Commands.Invoke("demo.splats", new { available = false });
            await WaitUploaded(ctx, false, textures.Length);
            await Capture(ctx, Path.Combine(dir, "unavailable"), $"{mode}: the list unavailable");
            report[$"{mode}/unavailable"] = Snapshot(ctx);
            ctx.Commands.Invoke("demo.splats", new { available = true });
        }
        File.WriteAllText(Path.Combine(root, "record_list.json"), JsonSerializer.Serialize(report));
        ctx.Log($"record-list: captured ({string.Join(",", modes)}); {JsonSerializer.Serialize(report)}");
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
                ctx.Log($"record-list: {label} profiled, {status.GetProperty("accepted_samples").GetInt64()} samples accepted, "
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
                ctx.Log($"record-list: live ({stats.GetProperty("live_rows").GetInt32()} rows, available {available}, {ready} textures)");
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
            // The provider defaults view: the evaluation's debug variant writes it (raster only).
            ctx.Settings.Set("outputType", ProviderDefaultsOutput);
            await ctx.Frames(10);
            await ctx.WaitUntilStable();
            await ctx.Frames(10);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "raw_defaults.bin"), target = "raw:Builtin::DebugVisualization",
                timeout_seconds = 20.0 });
            ctx.Settings.Set("outputType", 0u);
            await ctx.Frames(5);
        }
        ctx.Log($"record-list: {what} captured to {directory}");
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
