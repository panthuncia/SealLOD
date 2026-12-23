// USD materials through the library (docs/material/Materials_Overhaul_Plan.md §11.5 OP9.6b): the rows of usd_materials/
// (make_fixtures.py), one USD file per row, each four spheres with a material apiece. Every row is loaded at the start, parked
// under the floor, and moved into place for its step:
//   empty         no row: the floor alone (the gate finds the spheres as what the base row adds to it)
//   base, same    grey UsdPreviewSurface spheres; same is a second file of the same (the noise between two loads)
//   preview       UsdPreviewSurface with USD's own nodes (UsdUVTexture, UsdPrimvarReader, clearcoat, the specular workflow)
//   openpbr       ND_open_pbr_surface constants (red, gold metal, coat, fuzz)
//   network       MaterialX nodes in the mtlx context: a texcoord checker at three tilings and a coat weighted by a float primvar
//   network-mtlx  the same materials through each shader's sourceAsset into usd_materials.mtlx
//   optical       (OP10.1, OP10.2) anisotropic OpenPBR and standard_surface metals, an OpenPBR metal's F82 edge tint, a dielectric
//                 under a rough OpenPBR coat
// SARP scripts/materials_gate.py (check_usd_materials) judges the steps: raster against path traced per row, base equal to same,
// and network-mtlx equal to network.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/UsdMaterials.cs --script-exit
//
// Environment: USD_MATERIALS_DIR (default captures/usd_materials), USD_MATERIALS_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm), USD_MATERIALS_PT_SPP (default 64), USD_MATERIALS_LIGHTING (sky_sun, the default; sun_only; sky). Per mode and step: <dir>/<mode>/<step>/: raster surface
// and hdr at a deterministic frame (renderer.deterministic, aligned to 64); path traced accumulation.dds. <dir>/usd_materials.json
// lists the rows in step order.
using System.IO;
using System.Linq;

[Scenario("usd-materials", TimeoutSeconds = 60, Description = "Materials OP9.6b: USD materials through the library, one row per material form.")]
public sealed class UsdMaterials : Scenario
{
    static readonly string[] Rows = { "base", "same", "preview", "openpbr", "network", "network-mtlx", "library", "library-mtlx", "optical" };
    const int Spheres = 4;
    static readonly Vec3 Stage = (0.0, 0.5, 0.0);

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "usd_materials");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("USD_MATERIALS_DIR") ?? "captures/usd_materials");
        string[] modes = (Environment.GetEnvironmentVariable("USD_MATERIALS_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown USD_MATERIALS_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("USD_MATERIALS_PT_SPP"), out var n) && n > 0 ? n : 64u;
        // One light alone (to split a difference by light), as GltfExtensions.cs: sky_sun (the default), sun_only (a black environment) or sky.
        string lighting = Environment.GetEnvironmentVariable("USD_MATERIALS_LIGHTING") is { Length: > 0 } l ? l : "sky_sun";
        if (lighting is not ("sky_sun" or "sun_only" or "sky")) throw new ArgumentException($"unknown USD_MATERIALS_LIGHTING '{lighting}'");

        var scene = ctx.Scene;
        if (lighting != "sky") scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var floor = scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "floor.glb"));
        var rows = new Dictionary<string, Model>();
        for (int i = 0; i < Rows.Length; i++) rows[Rows[i]] = scene.Instantiate(Path.Combine(here, Rows[i] + ".usda"), position: Parked(i), name: Rows[i]);
        await Task.WhenAll(rows.Values.Append(floor).Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.5, 5.4), target: (0, 0.45, 0.0));
        Directory.CreateDirectory(root);
        File.WriteAllText(Path.Combine(root, "usd_materials.json"),
            "{\"spheres\": " + Spheres + ", \"rows\": [" + string.Join(", ", Rows.Select(r => $"\"{r}\"")) + "]}");
        await WaitForPrograms(ctx, "content programs");
        if (lighting == "sun_only") {
            await ctx.WaitUntilStable();
            string target = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", "black.hdr");
            File.Copy(Path.Combine(ctx.ScenarioDirectory, "black.hdr"), target, overwrite: true);
            scene.Environment("black");
            await ctx.Frames(30);
            await ctx.WaitUntilStable();
        }

        string? shown = null;
        void Show(string? row)
        {
            if (shown != null) rows[shown].Position = Parked(Array.IndexOf(Rows, shown));
            shown = row;
            if (shown != null) rows[shown].Position = Stage;
        }

        foreach (string mode in modes) {
            SetMode(ctx, mode, spp);
            string dir = Path.Combine(root, mode);
            Show(null);
            await Capture(ctx, Path.Combine(dir, "empty"), $"{mode}: empty");
            foreach (string row in Rows) {
                Show(row);
                await Capture(ctx, Path.Combine(dir, row), $"{mode}: {row}");
            }
        }
        ctx.Log($"usd-materials: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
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
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
    }

    static async Task WaitForPrograms(ScenarioContext ctx, string what)
    {
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0 && frame > 2) { ctx.Log($"usd-materials: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); return; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"usd-materials: {what} did not go live: {pending} pending");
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
        ctx.Log($"usd-materials: {what} captured to {directory}");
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
