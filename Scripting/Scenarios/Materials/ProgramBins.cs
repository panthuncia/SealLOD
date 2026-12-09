// Compiled material programs in the renderer (docs/material/Materials_Program_Bins.md, "Validation"): four spheres bound to
// MaterialX fixture programs through material.program, lit in deferred_vsm and stochastic, with the surface and lit targets
// captured and the CPU reference's stored surface written beside them (material.program's `expect`).
//
//   python Scripting/Scenarios/Materials/make_fixtures.py        (once: the glTF fixtures are generated, not committed)
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramBins.cs --script-exit
//   python scripts/program_bins_check.py <PROGRAM_BINS_DIR>
//
// Environment: PROGRAM_BINS_FIXTURES (the glTF fixtures folder, default this script's), PROGRAM_BINS_MTLX (the MaterialX
// fixtures, default Plugins/Materials/fixtures/mtlx), PROGRAM_BINS_DIR (default captures/program_bins), PROGRAM_BINS_MODES
// (comma list of deferred_vsm, stochastic; default both), PROGRAM_BINS_UNBOUND=1 (the same scene without the bindings, the
// glTF materials as they are), PROGRAM_BINS_PROFILE=1 (one profile.run per mode after the captures; needs --sampling-config
// and --sampling-control-pipe as MaterialBaselines.cs), PROGRAM_BINS_PICK ("x,y;x,y": surface.pick after each capture),
// PROGRAM_BINS_SHADOWS=0 (shadows off, to tell a shadowing difference from a shading one), PROGRAM_BINS_SSR=1 (screen-space
// reflections on, so the specular IBL pass runs, with its 4-closure draw).
using System.IO;
using System.Linq;

[Scenario("program-bins", TimeoutSeconds = 60, Description = "Materials overhaul OP4 stage 3: fixture programs bound to spheres, captured.")]
public sealed class ProgramBins : Scenario
{
    // The sphere, the fixture document, its material (null: the first), where.
    static readonly (string Sphere, string Document, string? Material, double X)[] Bindings =
    {
        ("dielectric_r40", "std_standard_surface.mtlx", null, -2.1),
        ("metal_r40", "layer_over_mix.mtlx", null, -0.7),
        ("clay_sphere", "over_budget.mtlx", null, 0.7),
        ("dielectric_r60", "std_open_pbr_surface.mtlx", null, 2.1),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string fixtures = Environment.GetEnvironmentVariable("PROGRAM_BINS_FIXTURES") ?? here;
        string mtlx = Environment.GetEnvironmentVariable("PROGRAM_BINS_MTLX")
            ?? Path.GetFullPath(Path.Combine(here, "..", "..", "..", "Plugins", "Materials", "fixtures", "mtlx"));
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("PROGRAM_BINS_DIR") ?? "captures/program_bins");
        var modes = (Environment.GetEnvironmentVariable("PROGRAM_BINS_MODES") ?? "deferred_vsm,stochastic")
            .Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        bool unbound = Environment.GetEnvironmentVariable("PROGRAM_BINS_UNBOUND") == "1";
        bool profile = Environment.GetEnvironmentVariable("PROGRAM_BINS_PROFILE") == "1";
        Directory.CreateDirectory(root);
        ctx.Settings.Set("enablePathTracing", false);
        if (Environment.GetEnvironmentVariable("PROGRAM_BINS_SSR") == "1") ctx.Settings.Set("enableScreenSpaceReflections", true);
        if (profile) ctx.Settings.Set("enableSceneRenderOverlap", false);
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(fixtures, "floor.glb")) };
        foreach (var b in Bindings) models.Add(scene.Instantiate(Path.Combine(fixtures, b.Sphere + ".glb"), position: (b.X, 0.5, 0.0)));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.6, 4.6), target: (0, 0.5, 0.0));
        await ctx.Frames(10);
        if (!unbound) {
            foreach (var b in Bindings) {
                try {
                    ctx.Commands.Invoke("material.program", new
                    {
                        material = b.Sphere, file = Path.Combine(mtlx, b.Document), name = b.Material ?? "",
                        expect = Path.Combine(root, b.Sphere + ".expect.csv"), expect_grid = 96,
                    });
                } catch (Exception e) {
                    ctx.Log($"{b.Sphere}: {e.Message}");
                }
            }
        }
        foreach (var mode in modes) {
            ctx.Settings.Set("enableShadows", Environment.GetEnvironmentVariable("PROGRAM_BINS_SHADOWS") != "0");
            ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
            await ctx.WaitUntilStable();
            await ctx.Frames(60);
            string directory = Path.Combine(root, mode);
            await ctx.Commands.RunJob("capture.hdr", new
            {
                path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                meta = new { scenario = "program-bins", mode, unbound },
            });
            ctx.Log($"{mode}: captured to {directory}");
            // PROGRAM_BINS_PICK="x,y;x,y": log what drew those pixels (surface.pick).
            if (Environment.GetEnvironmentVariable("PROGRAM_BINS_PICK") is { Length: > 0 } picks) {
                foreach (var pick in picks.Split(';', StringSplitOptions.RemoveEmptyEntries)) {
                    var xy = pick.Split(',');
                    ctx.Commands.Invoke("surface.pick", new { x = uint.Parse(xy[0]), y = uint.Parse(xy[1]) });
                    await ctx.Frames(5);
                }
            }
            if (profile) await Profile(ctx, $"program-bins/{(unbound ? "unbound" : "bound")}/{mode}");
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
                ctx.Log($"{label}: profiled, {status.GetProperty("accepted_samples").GetInt64()} samples accepted, "
                    + $"{status.GetProperty("stopping_reason").GetString()}");
                return;
            }
            if (ctx.Time - started > 12.0) throw new TimeoutException($"profiling {label} did not finish in 12 s");
        }
    }
}
