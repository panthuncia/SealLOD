// The terrain's material as documents (docs/material/Materials_Overhaul_Plan.md §11.5 OP9.4; Plugins/Terrain/README.md, "Terrain as
// a graph"): the demo's four-layer terrain (Terrain.cs's fixture, its layers on) with its material rebound by material.program to
//   custom        the module's document, M_terrain (TerrainShaders/terrain_material.mtlx): the custom-node form
//   land          the same document's M_terrain_land: the layers folded over terrain.layers
//   land-rules    terrain_examples.mtlx's M_terrain_land_rules: the graph form, height blended, with a slope and altitude snow
//                 rule, a stochastic moss detail layer and vertex colour
//   custom-rules  terrain_examples.mtlx's M_terrain_custom_rules: the custom-node form with the same rules
// one step each, in the order of EXAMPLES_STEPS, captured per mode, or profiled (EXAMPLES_PROFILE=1: the gate's cost case, one
// sampling experiment per step and mode, labelled <mode>/<step>; LS6 times custom against land with them interleaved).
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/TerrainExamples.cs --script-exit
//
// Environment: EXAMPLES_DIR (default captures/terrain_examples), EXAMPLES_MODES (comma list of deferred_vsm, stochastic,
// pathtraced; default deferred_vsm), EXAMPLES_STEPS (default custom,land,land-rules,custom-rules; a step may repeat),
// EXAMPLES_PT_SPP (default 64), EXAMPLES_PROFILE=1.
using System.IO;
using System.Linq;

[Scenario("terrain-examples", TimeoutSeconds = 60, Description = "Materials OP9.4: the terrain's material as documents, both forms and the examples.")]
public sealed class TerrainExamples : Scenario
{
    static readonly Dictionary<string, (string File, string Name)> Steps = new() {
        ["custom"] = ("terrain_material.mtlx", "M_terrain"),
        ["land"] = ("terrain_material.mtlx", "M_terrain_land"),
        ["land-rules"] = ("terrain_examples.mtlx", "M_terrain_land_rules"),
        ["custom-rules"] = ("terrain_examples.mtlx", "M_terrain_custom_rules"),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string runtime = Path.GetDirectoryName(Environment.ProcessPath)!;
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("EXAMPLES_DIR") ?? "captures/terrain_examples");
        string[] modes = (Environment.GetEnvironmentVariable("EXAMPLES_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        string[] steps = (Environment.GetEnvironmentVariable("EXAMPLES_STEPS") ?? "custom,land,land-rules,custom-rules").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (string step in steps)
            if (!Steps.ContainsKey(step)) throw new ArgumentException($"unknown step '{step}' in EXAMPLES_STEPS");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("EXAMPLES_PT_SPP"), out var n) && n > 0 ? n : 64u;
        bool profile = Environment.GetEnvironmentVariable("EXAMPLES_PROFILE") == "1";

        SetMode(ctx, modes[0], spp);
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var sphere = scene.Instantiate(Path.Combine(here, "metal_r05.glb"), position: (0.0, 1.1, 0.0), name: "sphere");
        await sphere.WhenReady();
        ctx.Commands.Invoke("demo.terrain", new { name = "terrain", textures = here, flat = false });
        ctx.Camera.Fov(50).LookAt(eye: (0, 3.4, 4.6), target: (0, 0.1, 0.0));
        await WaitForPrograms(ctx);
        await ctx.WaitUntilStable();
        File.Copy(Path.Combine(here, "black.hdr"), Path.Combine(runtime, "textures", "environment", "black.hdr"), overwrite: true);
        scene.Environment("black");
        await ctx.Frames(30);

        for (int index = 0; index < steps.Length; index++) {
            string step = steps[index];
            var (file, name) = Steps[step];
            string path = file == "terrain_material.mtlx" ? Path.Combine(runtime, "TerrainShaders", file) : Path.Combine(here, file);
            ctx.Commands.Invoke("material.program", new { material = "Demo Terrain Material", file = path, name });
            await WaitForPrograms(ctx);
            foreach (string mode in modes) {
                SetMode(ctx, mode, spp);
                // A step that repeats is labelled by its occurrence (land, land.2, ...).
                int occurrence = steps.Take(index + 1).Count(s => s == step);
                string label = occurrence == 1 ? step : $"{step}.{occurrence}";
                if (profile) {
                    await ctx.WaitUntilStable();
                    await ctx.Frames(120);
                    await Profile(ctx, $"{mode}/{label}");
                } else {
                    await Capture(ctx, Path.Combine(root, mode, label), mode == "pathtraced" ? spp : 0u, $"{label} ({mode})");
                }
            }
        }
        ctx.Log($"terrain-examples: done ({string.Join(",", steps)}; {string.Join(",", modes)}); programs {ctx.Commands.Invoke("material.programs")}");
    }

    static void SetMode(ScenarioContext ctx, string mode, uint spp)
    {
        bool traced = mode == "pathtraced";
        ctx.Settings.Set("enableShadows", true);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        ctx.Settings.Set("enablePathTracing", traced);
        ctx.Settings.Set("pathTracingAccumulate", traced);
        ctx.Settings.Set("pathTracingSampleLimit", traced ? spp : 0u);
    }

    static async Task WaitForPrograms(ScenarioContext ctx)
    {
        // The sphere's program and the terrain's, none pending (a cold shader store compiles here: the demo is not preprocessed).
        await ctx.Frames(10);
        var clock = System.Diagnostics.Stopwatch.StartNew();
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 2) return;
            if (clock.Elapsed.TotalSeconds > 40) throw new TimeoutException($"the terrain's program did not go live: {stats}");
            await ctx.NextFrame();
        }
    }

    static async Task Profile(ScenarioContext ctx, string label)
    {
        ctx.Commands.Invoke("profile.run", new { label });
        double started = ctx.Time;
        while (true) {
            await ctx.NextFrame();
            var status = ctx.Commands.Invoke("profile.status");
            if (!status.GetProperty("active").GetBoolean()) {
                ctx.Log($"terrain-examples: {label} profiled, {status.GetProperty("accepted_samples").GetInt64()} samples accepted, "
                    + $"{status.GetProperty("stopping_reason").GetString()}");
                return;
            }
            if (ctx.Time - started > 25.0) throw new TimeoutException($"profiling {label} did not finish in 25 s");
        }
    }

    static async Task Capture(ScenarioContext ctx, string directory, uint pathTracedSpp, string what)
    {
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(60);
        if (pathTracedSpp != 0u) {
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = pathTracedSpp }, TimeSpan.FromSeconds(30));
        } else {
            var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
            ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 255) / 256 * 256;
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                at_frame = atFrame, timeout_seconds = 20.0 });
            ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        }
        ctx.Log($"terrain-examples: {what} captured to {directory}");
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
