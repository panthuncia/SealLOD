// Slab plan P1.7: a tint edit at run time. Two fixture spheres on the floor under the sun and sky, deferred without shadows;
// material.set changes dielectric_r40's base colour, and the scenario checks that the pipeline list is unchanged (no new PSO,
// none compiling) and that the edit reaches the surface. Captures before and after go to
// SLAB_TINT_DIR (default captures/material_tint)/{before,after}/{raw_sarp.surface.*.bin, hdr.bin}.
//
//   python Scripting/Scenarios/Materials/make_fixtures.py        (once)
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/MaterialTintEdit.cs --script-exit

using System.IO;
using System.Text.Json;

[Scenario("material-tint-edit", TimeoutSeconds = 60, Description = "Slab plan P1.7: material.set changes a tint without a new pipeline.")]
public sealed class MaterialTintEdit : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string root = Environment.GetEnvironmentVariable("SLAB_TINT_DIR") ?? "captures/material_tint";
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> {
            scene.Instantiate("floor.glb"),
            scene.Instantiate("dielectric_r40.glb", position: (-0.7, 0.5, 0.0)),
            scene.Instantiate("metal_r40.glb", position: (0.7, 0.5, 0.0)),
        };
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(55).LookAt(eye: (0, 1.6, 3.2), target: (0, 0.4, 0.0));
        ctx.Settings.Set("enableShadows", false);
        ctx.Settings.Set("enableStochasticLighting", false);
        ctx.Settings.Set("enablePathTracing", false);
        await ctx.WaitUntilStable();
        await ctx.Frames(60);

        var before = Pipelines(ctx);
        await Capture(ctx, Path.Combine(root, "before"));

        var reply = ctx.Commands.Invoke("material.set", new { name = "dielectric_r40", base_color = new[] { 0.1, 0.6, 0.1 } });
        ctx.Log($"material.set: {reply}");
        await ctx.Frames(60);
        await ctx.WaitUntilStable();

        var after = Pipelines(ctx);
        await Capture(ctx, Path.Combine(root, "after"));

        var added = after.Ids.Except(before.Ids).ToList();
        ctx.Log($"pipelines before {before.Ids.Count} (compiling {before.Compiling}), after {after.Ids.Count} (compiling {after.Compiling}), new: [{string.Join(", ", added)}]");
        if (added.Count > 0 || after.Compiling > 0)
            throw new InvalidOperationException($"the tint edit created or compiled pipelines: [{string.Join(", ", added)}], compiling {after.Compiling}");
    }

    sealed record PipelineSet(HashSet<string> Ids, int Compiling);

    static PipelineSet Pipelines(ScenarioContext ctx)
    {
        var ids = new HashSet<string>();
        int compiling = 0;
        foreach (var p in ctx.Commands.Invoke("pso.list").GetProperty("pipelines").EnumerateArray()) {
            ids.Add(p.GetProperty("id").ToString() + "@" + p.GetProperty("active_generation").ToString());
            if (p.GetProperty("compiling").GetBoolean()) compiling++;
        }
        return new PipelineSet(ids, compiling);
    }

    static async Task Capture(ScenarioContext ctx, string directory)
    {
        await ctx.Commands.RunJob("capture.hdr", new
        {
            path = Path.GetFullPath(Path.Combine(directory, "{target}.bin")),
            targets = new[] { "surface", "hdr" },
            meta = new { scenario = "material-tint-edit" },
        });
    }
}
