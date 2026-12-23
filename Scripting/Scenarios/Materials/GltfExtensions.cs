// glTF extensions through the library (docs/material/Materials_Overhaul_Plan.md §11.5 OP9.5c): the rows of
// gltf_extensions/ (make_fixtures.py), one file per extension, each four spheres sweeping one parameter over the base material.
// Every row is loaded at the start, parked under the floor, and moved into place for its step:
//   empty              no row: the floor alone (the gate finds the spheres as what the base row adds to it)
//   base               the base material, four times
//   <row>              each extension's row (clearcoat, sheen, ..., procedurals, dispersion, diffuse_transmission)
//   procedurals-mtlx   the procedurals row with each sphere's material bound by material.program to its twin in
//                      gltf_extensions/procedurals.mtlx: the same graph through the MaterialX loader. procedural_images has
//                      none: material.program binds procedural textures, not files.
//   haze-mtlx          (OP10.3) haze.glb's spheres (the base material; its haze step renders the base) bound to haze.mtlx's
//                      orgm_haze sweep, specular_haze 0, 1/3, 2/3, 1: no glTF extension carries haze.
// SARP scripts/materials_gate.py (check_gltf_extensions) judges the steps: raster against path traced per row, an extension
// at weight 0 equal to the base, the refused and recorded-only rows equal to the base, and each twin step equal to its row.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/GltfExtensions.cs --script-exit
//
// Environment: GLTF_EXTENSIONS_DIR (default captures/gltf_extensions), GLTF_EXTENSIONS_MODES (comma list of deferred_vsm,
// stochastic, pathtraced; default deferred_vsm), GLTF_EXTENSIONS_PT_SPP (default 64), GLTF_EXTENSIONS_PT_BOUNCES (default the
// setting; 1 with sun_only leaves the light the spheres get from the floor out, which raster does not have), GLTF_EXTENSIONS_LIGHTING (sky_sun, the
// default: the sun and the default environment; sun_only: the sun under MaterialBaselines' black environment; sky: the
// environment alone, no sun: the image-based terms alone in raster), GLTF_EXTENSIONS_ROWS (comma list of the rows to load and
// step through, base among them; default every row). Per mode and step: <dir>/<mode>/<step>/:
// raster surface and hdr at a deterministic frame (renderer.deterministic, aligned to 64); path traced accumulation.dds.
// <dir>/gltf_extensions.json lists the rows in step order.
using System.IO;
using System.Linq;

[Scenario("gltf-extensions", TimeoutSeconds = 60, Description = "Materials OP9.5c: glTF extensions through the library, one row per extension.")]
public sealed class GltfExtensions : Scenario
{
    // Step order; "empty" and the twins' steps ("<row>-mtlx") are not files.
    static readonly string[] Rows =
    {
        "base", "clearcoat", "sheen", "specular", "ior", "emissive_strength", "unlit", "transmission", "volume", "texture_transform",
        "iridescence", "anisotropy", "procedurals", "procedural_images", "dispersion", "diffuse_transmission", "haze",
    };
    // The rows with MaterialX twins: gltf_extensions/<row>.mtlx holds M_<row>_<sphere>. procedurals' twins are the same graphs;
    // haze's (OP10.3) are its row: haze.glb is the base four times, and haze.mtlx's orgm_haze sweep is what the haze-mtlx step shows.
    static readonly string[] TwinRows = { "procedurals", "haze" };
    const int Spheres = 4;
    static readonly Vec3 Stage = (0.0, 0.5, 0.0);

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "gltf_extensions");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("GLTF_EXTENSIONS_DIR") ?? "captures/gltf_extensions");
        string[] modes = (Environment.GetEnvironmentVariable("GLTF_EXTENSIONS_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown GLTF_EXTENSIONS_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("GLTF_EXTENSIONS_PT_SPP"), out var n) && n > 0 ? n : 64u;
        string lighting = Environment.GetEnvironmentVariable("GLTF_EXTENSIONS_LIGHTING") is { Length: > 0 } l ? l : "sky_sun";
        if (lighting is not ("sky_sun" or "sun_only" or "sky")) throw new ArgumentException($"unknown GLTF_EXTENSIONS_LIGHTING '{lighting}'");

        string[] used = Rows;
        if (Environment.GetEnvironmentVariable("GLTF_EXTENSIONS_ROWS") is { Length: > 0 } chosen) {
            string[] names = chosen.Split(',', StringSplitOptions.RemoveEmptyEntries);
            foreach (var r in names) {
                if (!Rows.Contains(r)) throw new ArgumentException($"unknown GLTF_EXTENSIONS_ROWS entry '{r}'");
            }
            used = Rows.Where(r => r == "base" || names.Contains(r)).ToArray();
        }
        string[] twinRows = TwinRows.Where(r => used.Contains(r)).ToArray();

        var scene = ctx.Scene;
        if (lighting != "sky") scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var floor = scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "floor.glb"));
        var rows = new Dictionary<string, Model>();
        for (int i = 0; i < used.Length; i++) rows[used[i]] = scene.Instantiate(Path.Combine(here, used[i] + ".glb"), position: Parked(i), name: used[i]);
        await Task.WhenAll(rows.Values.Append(floor).Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.5, 5.4), target: (0, 0.45, 0.0));
        Directory.CreateDirectory(root);
        File.WriteAllText(Path.Combine(root, "gltf_extensions.json"),
            "{\"spheres\": " + Spheres + ", \"rows\": [" + string.Join(", ", used.Select(r => $"\"{r}\"")) + "]}");
        // Every row's content programs go live before the first capture.
        await WaitForPrograms(ctx, "content programs");
        if (lighting == "sun_only") {
            // After the start-up builds have settled, as MaterialBaselines switches it.
            await ctx.WaitUntilStable();
            string target = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", "black.hdr");
            File.Copy(Path.Combine(ctx.ScenarioDirectory, "black.hdr"), target, overwrite: true);
            scene.Environment("black");
            await ctx.Frames(30);
            await ctx.WaitUntilStable();
        }

        string? shown = null;
        Task Show(string? row)
        {
            if (shown != null) rows[shown].Position = Parked(Array.IndexOf(used, shown));
            shown = row;
            if (shown != null) rows[shown].Position = Stage;
            return Task.CompletedTask;
        }

        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            string dir = Path.Combine(root, mode);
            await Show(null);
            await Capture(ctx, Path.Combine(dir, "empty"), $"{mode}: empty");
            foreach (string row in used) {
                await Show(row);
                await Capture(ctx, Path.Combine(dir, row), $"{mode}: {row}");
            }
        }
        // The twins: each procedural sphere's material bound to the same graph loaded from the .mtlx.
        foreach (string row in twinRows) {
            for (int k = 0; k < Spheres; k++) {
                ctx.Commands.Invoke("material.program", new { material = $"{row}_{k}", file = Path.Combine(here, row + ".mtlx"), name = $"M_{row}_{k}" });
            }
        }
        await ctx.Frames(10);
        await WaitForPrograms(ctx, "twins");
        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            foreach (string row in twinRows) {
                await Show(row);
                await Capture(ctx, Path.Combine(root, mode, row + "-mtlx"), $"{mode}: {row} bound to {row}.mtlx");
            }
        }
        ctx.Log($"gltf-extensions: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    // Under the floor (it hides them from the camera and the sun), apart from each other.
    static Vec3 Parked(int index) => (0.0, -30.0 - 3.0 * index, 0.0);

    static uint s_pathTracedSpp;

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        if (mode == "pathtraced" && uint.TryParse(Environment.GetEnvironmentVariable("GLTF_EXTENSIONS_PT_BOUNCES"), out var bounces) && bounces > 0)
            ctx.Settings.Set("pathTracingMaxBounces", bounces);
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static async Task WaitForPrograms(ScenarioContext ctx, string what)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0 && frame > 2) { ctx.Log($"gltf-extensions: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); return; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"gltf-extensions: {what} did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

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
            // A fresh accumulation of the step's scene (see KindMix.cs).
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
        ctx.Log($"gltf-extensions: {what} captured to {directory}");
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
