// The demo's terrain (docs/material/Materials_Overhaul_Plan.md OP7.3; Materials_Overhaul_Storage.md "Blended-terrain scene"): a
// heightfield with four blended layers, published through the renderer's terrain API by the demo's `demo.terrain` command and
// shaded by the terrain program, with a polished metal sphere above it (its reflections hit the terrain). Two steps per mode:
//   flat     every layer the same grey: the lighting alone (the image the layers divide by)
//   layers   the four layers (two flat colours, two sampling coat_checker.png), their weights bilinear over the field
// The gate (SARP scripts/materials_gate.py check_terrain) compares each step with its reference, and raster with path traced by
// the layers' share of each tile (layers / flat), which cancels the modes' lighting.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Terrain.cs --script-exit
//
// Environment: TERRAIN_DIR (default captures/terrain), TERRAIN_MODES (comma list of deferred_vsm, stochastic, pathtraced; default
// deferred_vsm), TERRAIN_PT_SPP (default 64), TERRAIN_REFLECTIONS=1 (ray traced reflections in the raster modes; with
// SARP_RT_SHADOWS=1 the sun's shadows are ray traced too), TERRAIN_DISPLACEMENT (a scale above 0: the terrain displaces
// geometrically, Reyes on; needs BR_DEMO_TERRAIN_RVT=1, and the layers' height is bumps_height.png). Raster steps capture
// surface and hdr at a deterministic frame aligned to 256, so launches of one build give equal images.
using System.Globalization;
using System.IO;
using System.Linq;

[Scenario("terrain", TimeoutSeconds = 60, Description = "Materials OP7.3: a four-layer terrain through the terrain program, raster and rays.")]
public sealed class Terrain : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("TERRAIN_DIR") ?? "captures/terrain");
        string[] modes = (Environment.GetEnvironmentVariable("TERRAIN_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (string mode in modes)
            if (mode is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown mode '{mode}' in TERRAIN_MODES");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("TERRAIN_PT_SPP"), out var n) && n > 0 ? n : 64u;
        bool reflections = Environment.GetEnvironmentVariable("TERRAIN_REFLECTIONS") == "1";
        float displacement = float.TryParse(Environment.GetEnvironmentVariable("TERRAIN_DISPLACEMENT"), NumberStyles.Float, CultureInfo.InvariantCulture, out var d) ? d : 0f;

        SetMode(ctx, modes[0], spp, reflections);
        if (displacement > 0f) {
            ctx.Settings.Set("clodDisableReyesRasterization", false);
            // clodVsmRasterMode takes an integer through settings.set (2: Reyes); ctx.Settings.Set rejects the enum.
            ctx.Commands.Invoke("settings.set", new { values = new Dictionary<string, object> { ["clodVsmRasterMode"] = 2 } });
            await ctx.Frames(10);
        }

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var sphere = scene.Instantiate(Path.Combine(here, "metal_r05.glb"), position: (0.0, 1.1, 0.0), name: "sphere");
        await sphere.WhenReady();
        ctx.Commands.Invoke("demo.terrain", new { name = "terrain", textures = here, flat = true, displacement });
        ctx.Camera.Fov(50).LookAt(eye: (0, 3.4, 4.6), target: (0, 0.1, 0.0));

        // The sphere's content program and the terrain program: two live rows, none pending.
        await WaitForPrograms(ctx, 2);
        // The sun alone: a black environment, switched after the start-up builds have settled (as MaterialBaselines.cs does).
        await ctx.WaitUntilStable();
        File.Copy(Path.Combine(here, "black.hdr"), Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", "black.hdr"), overwrite: true);
        scene.Environment("black");
        await ctx.Frames(30);
        if (displacement > 0f) await WaitForDisplacementLive(ctx);

        foreach (var (step, flat) in new[] { ("flat", true), ("layers", false) }) {
            if (!flat) ctx.Commands.Invoke("demo.terrain", new { textures = here, flat = false, update = true });
            foreach (string mode in modes) {
                SetMode(ctx, mode, spp, reflections);
                await Capture(ctx, Path.Combine(root, mode, step), mode == "pathtraced" ? spp : 0u, $"{step} ({mode})");
            }
        }
        ctx.Log($"terrain: captured ({string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static void SetMode(ScenarioContext ctx, string mode, uint spp, bool reflections)
    {
        bool traced = mode == "pathtraced";
        ctx.Settings.Set("enableShadows", true);
        ctx.Settings.Set("enableRayTracedReflections", reflections && !traced);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        ctx.Settings.Set("enablePathTracing", traced);
        ctx.Settings.Set("pathTracingAccumulate", traced);
        ctx.Settings.Set("pathTracingSampleLimit", traced ? spp : 0u);
    }

    static async Task WaitForPrograms(ScenarioContext ctx, int rows)
    {
        // A cold shader store compiles the terrain program here (the demo is not preprocessed): wait by the clock that pauses for compiles.
        double waitStart = ctx.TimeoutTime;
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= rows) {
                ctx.Log($"terrain: {stats.GetProperty("live_rows").GetInt32()} program rows live after {frame} frames");
                return;
            }
            if (ctx.TimeoutTime - waitStart > 40.0) throw new TimeoutException("the terrain and sphere programs did not go live");
            await ctx.NextFrame();
        }
    }

    static async Task WaitForDisplacementLive(ScenarioContext ctx)
    {
        System.Text.Json.JsonElement programs = default;
        for (int frame = 0; frame < 900; frame++) {
            programs = ctx.Commands.Invoke("material.programs");
            if (programs.GetProperty("displacement_live_rows").GetUInt32() >= 1u) {
                ctx.Log($"terrain: displacement live after {frame} frames");
                await ctx.Frames(30);
                return;
            }
            await ctx.NextFrame();
        }
        throw new TimeoutException($"the terrain row does not displace through its program after 900 frames: {programs}");
    }

    // The frames the averaged hdr_pre_upscale capture takes (CS3d; MATERIALS_PRE_UPSCALE_FRAMES overrides it), at most the 30 the
    // deterministic mode runs before the capture frame.
    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    static async Task Capture(ScenarioContext ctx, string directory, uint pathTracedSpp, string what)
    {
        // The terrain rows go up with the next commits: a few frames, then the usual settling.
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(60);
        if (pathTracedSpp != 0u) {
            // A fresh accumulation of the step's scene (see ProgramInstance.cs).
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = pathTracedSpp }, TimeSpan.FromSeconds(30));
        } else {
            var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
            ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 255) / 256 * 256;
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
        ctx.Log($"terrain: {what} captured to {directory}");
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
