// Switches the settings that are techniques of the pipeline recipe, alone and across path tracing: every one must hold its value,
// and the renderer must keep drawing. The log must stay free of errors; run it with BASICRENDERER_VULKAN_VALIDATION=1 (the
// debug layer of both backends) after changes to techniques, epochs or passes.
//
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/SettingToggles.cs --script-exit
using System.IO;
using System.Linq;

[Scenario("setting-toggles", TimeoutSeconds = 100, Description = "Recipe settings switched alone and while path tracing.")]
public sealed class SettingToggles : Scenario
{
    static readonly string[] Names = { "enableGTAO", "enableClusteredLighting", "enableTerrainRvt", "enableBloom", "enableShadows", "enableStochasticLighting",
        "clodDisableReyesRasterization" };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        ctx.Scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new[] { ctx.Scene.Instantiate(Path.Combine(here, "floor.glb")),
            ctx.Scene.Instantiate(Path.Combine(here, "dielectric_r40.glb"), position: (0.0, 0.5, 0.0)) };
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.7, 5.2), target: (0, 0.45, 0.0));
        ctx.Settings.Set("enablePathTracing", false);
        await ctx.Frames(30);
        var start = Names.ToDictionary(n => n, ctx.Settings.GetBool);

        async Task Set(string name, bool value)
        {
            ctx.Settings.Set(name, value);
            await ctx.Frames(45); // a refused or failed change puts the setting back once its build is through
            if (ctx.Settings.GetBool(name) != value) throw new Exception($"{name} did not hold {value}");
        }

        foreach (string name in Names) {
            // Stochastic lighting needs the light grid.
            if (name == "enableClusteredLighting" && start["enableStochasticLighting"]) await Set("enableStochasticLighting", false);
            await Set(name, !start[name]);
            await Set(name, start[name]);
            if (name == "enableClusteredLighting" && start["enableStochasticLighting"]) await Set("enableStochasticLighting", true);
            ctx.Log($"toggles: {name}: raster ok (starts {start[name]})");
        }
        // What is set while path tracing is what raster has when it is back.
        foreach (string name in Names) {
            if (name == "enableClusteredLighting" && start["enableStochasticLighting"]) continue;
            await Set("enablePathTracing", true);
            await Set(name, !start[name]);
            await Set("enablePathTracing", false);
            if (ctx.Settings.GetBool(name) == start[name]) throw new Exception($"{name} was lost when raster came back");
            await Set(name, start[name]);
            ctx.Log($"toggles: {name}: across path tracing ok");
        }
    }
}
