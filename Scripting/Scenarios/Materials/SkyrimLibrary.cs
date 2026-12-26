// The Skyrim material library's functions (docs/material/Materials_Overhaul_Plan.md §11.8, OP11.4a): the rows of skyrim_library/
// (make_fixtures.py skyrim_library), one USD file per row, each four spheres written as BRNifly writes a converted NIF's shapes, so
// each imports as a Skyrim library source with its shader part (synthetic textures, no game assets). Every row is loaded at the
// start, parked under the floor, and moved into place for its step:
//   empty         no row: the floor alone (the gate finds the spheres as what the base row adds to it)
//   base, same    skyrim_default without the specular flag; same is a second file of the same (the noise between two loads)
//   default       skyrim_base's values: no specular, glossiness 80, glossy tinted strong specular, own emit
//   glow          skyrim_glow: the GLOWMAP type, the glow-map flag, slot 2 without a glow map (none drawn), a black emissive colour
//   parallax      skyrim_parallax: the parallax flag (the diffuse's alpha), PARALLAX and PARALLAXOCC on slot 3's height, none
//   alpha         sides (W267): alpha test one-sided, two-sided by the flag, with vertex alpha; constant alpha 0.5 (blended)
//   masks         OP11.4b: the normal map's alpha as specular mask; skyrim_envmap with the environment mask and scale; ENVMAP
//                 without a mask (the normal's alpha masks); the unmasked specular
//   soft          OP11.4b, Q8: soft lighting as diffuse transmission without and with the slot-2 soft-light map, back lighting,
//                 none (the scenario turns the skyrimSoftLightTransmission setting on before the rows load)
//   multilayer    OP11.5a, skyrim_multilayer_parallax: the inner layer deep and at depth 0, the cover alone, the default
//   snow          skyrim_snow: SNOW and MULTIINDEXSNOW with specular (the glint), SNOW without, the default with specular
//   skin          skyrim_skin: SKINTINT with tint, subsurface and specular maps; FACE with the subsurface map; SKINTINT bare; default
//   hair          skyrim_hair: HAIRTINT tinted and glossy (anisotropic), without specular, very glossy; the default
//   eye           skyrim_eye: EYE with the cornea mask, without, at cubemap scale 0.3; the default
//   pbr           OP11.5b, skyrim_pbr (a Community Shaders PBR record): a rough dielectric with roughness bands, a metal, a glossy
//                 clear coat (feature map 0), a pink fuzz in bands (feature map 1's alpha)
//   pbr2          skyrim_pbr: a glint on the metal, red subsurface, the emissive slot, a NIF texture record
// SARP scripts/materials_gate.py (check_skyrim_library) judges the steps: raster against path traced per row, base equal to same.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/SkyrimLibrary.cs --script-exit
//
// Environment: SKYRIM_LIBRARY_DIR (default captures/skyrim_library), SKYRIM_LIBRARY_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm), SKYRIM_LIBRARY_PT_SPP (default 64); to split a difference, all off by default:
// SKYRIM_LIBRARY_LIGHTING (sky_sun, sun_only, sky), SKYRIM_LIBRARY_FLOOR=0, SKYRIM_LIBRARY_FLAT_NORMAL=1, SKYRIM_LIBRARY_ROWS,
// SKYRIM_LIBRARY_ENVIRONMENT (a textures/environment name, e.g. furnace).
// SKYRIM_LIBRARY_MIRROR=1 lays subsurface/mirror.glb on the floor in every step and turns ray traced reflections on: the mirror
// shows the spheres from below, where a program's view direction must be the ray's (rows parallax and multilayer) and a transmitting
// surface is lit from behind (row soft); compare raster's mirror with path traced.
// Per mode and step: <dir>/<mode>/<step>/: raster surface and
// hdr at a deterministic frame (renderer.deterministic, aligned to 64); path traced accumulation.dds. <dir>/skyrim_library.json
// lists the rows in step order.
using System.IO;
using System.Linq;

[Scenario("skyrim-library", TimeoutSeconds = 60, Description = "Materials OP11.4-OP11.5b: the Skyrim library's functions, one row per function or rule.")]
public sealed class SkyrimLibrary : Scenario
{
    static readonly string[] AllRows = { "base", "same", "default", "glow", "parallax", "alpha", "masks", "soft", "multilayer", "snow", "skin", "hair", "eye", "pbr", "pbr2" };
    // SKYRIM_LIBRARY_FLOOR=0 leaves the floor out: then nothing but the sky and the other spheres lights a sphere, as raster assumes.
    // SKYRIM_LIBRARY_FLAT_NORMAL=1 loads the pbr row with a flat normal map on its metal (sphere 1; D194), to split what the bumps do
    // to a raster against path traced difference from the rest.
    static readonly bool FlatNormal = Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_FLAT_NORMAL") == "1";
    // SKYRIM_LIBRARY_ROWS (a comma list) loads and captures only those, for a quick look at one of them.
    static readonly string[] Rows = Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_ROWS") is { Length: > 0 } list
        ? AllRows.Where(list.Split(',').Contains).ToArray() : AllRows;
    const int Spheres = 4;
    static readonly Vec3 Stage = (0.0, 0.5, 0.0);

    public override async Task Run(ScenarioContext ctx)
    {
        string here = Path.Combine(ctx.ScenarioDirectory, "skyrim_library");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_DIR") ?? "captures/skyrim_library");
        string[] modes = (Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown SKYRIM_LIBRARY_MODES entry '{m}'");
        }
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_PT_SPP"), out var n) && n > 0 ? n : 64u;
        // One light alone (to split a difference by light), as GltfExtensions.cs: sky_sun (the default), sun_only (a black environment) or sky.
        string lighting = Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_LIGHTING") is { Length: > 0 } l ? l : "sky_sun";
        if (lighting is not ("sky_sun" or "sun_only" or "sky")) throw new ArgumentException($"unknown SKYRIM_LIBRARY_LIGHTING '{lighting}'");

        var scene = ctx.Scene;
        // Q8's transmission is off by default (SARP's setting); materials read it as they are made, so before the rows load.
        ctx.Settings.Set("skyrimSoftLightTransmission", true);
        if (Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_ENVIRONMENT") is { Length: > 0 } environment) scene.Environment(environment);
        if (lighting != "sky") scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var floor = scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "floor.glb"),
            position: Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_FLOOR") == "0" ? (0.0, -200.0, 0.0) : (0.0, 0.0, 0.0));
        if (Environment.GetEnvironmentVariable("SKYRIM_LIBRARY_MIRROR") == "1") {
            await scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "subsurface", "mirror.glb"), position: (0.0, 0.01, 0.0), name: "mirror").WhenReady();
            ctx.Settings.Set("enableRayTracedReflections", true);
        }
        var rows = new Dictionary<string, Model>();
        for (int i = 0; i < Rows.Length; i++) rows[Rows[i]] = scene.Instantiate(Path.Combine(here, FileOf(Rows[i])), position: Parked(i), name: Rows[i]);
        await Task.WhenAll(rows.Values.Append(floor).Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.5, 5.4), target: (0, 0.45, 0.0));
        Directory.CreateDirectory(root);
        File.WriteAllText(Path.Combine(root, "skyrim_library.json"),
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
        ctx.Log($"skyrim-library: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static string FileOf(string row) => (FlatNormal && row == "pbr" ? "pbr_flat" : row) + ".usda";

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
            if (pending == 0 && frame > 2) { ctx.Log($"skyrim-library: {what} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); return; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"skyrim-library: {what} did not go live: {pending} pending");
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
        ctx.Log($"skyrim-library: {what} captured to {directory}");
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
