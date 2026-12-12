// The materials module's surfaces and classification buffers across render resolution changes
// (docs/material/Materials_Overhaul_Plan.md OP6b.3). Upscaling DLAA, Performance, DLAA again with ray-traced reflections on, so the
// primary and the hit classification both rebuild at each extent; surface targets and HDR are captured at each step. With
// BR_MODULE_PUBLICATION_VALIDATE=1 and BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=1 the bins and program tables grow through
// published versions while it runs; the run fails on a mixed group or a resolver mismatch.
//
//   set BR_MODULE_PUBLICATION_VALIDATE=1
//   set BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ResizeSurface.cs --script-exit
//
// RESIZE_DIR=<dir> sets where the captures go (default captures/resize).
using System.IO;
using System.Linq;
using System.Text.Json;

[Scenario("resize-surface", TimeoutSeconds = 60, Description = "Materials OP6b.3: surfaces and classification buffers across render resolution changes.")]
public sealed class ResizeSurface : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string root = Environment.GetEnvironmentVariable("RESIZE_DIR") ?? "captures/resize";
        ctx.Settings.Set("enablePathTracing", false);
        ctx.Settings.Set("enableRayTracedReflections", true);
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        string[] spheres = { "metal_r20", "dielectric_r40", "clay_sphere" };
        for (int i = 0; i < spheres.Length; ++i) models.Add(scene.Instantiate(Path.Combine(here, spheres[i] + ".glb"), position: (-1.4 + 1.4 * i, 0.5, 0.0)));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.6, 4.6), target: (0, 0.5, 0.0));
        string[] steps = { "DLAA", "Performance", "DLAA" };
        int[] codes = { 0, 3, 0 };
        for (int s = 0; s < steps.Length; ++s) {
            ctx.Commands.Invoke("settings.set", new { name = "upscalingQualityMode", value = codes[s] });
            await ctx.WaitUntilStable();
            await ctx.Frames(60);
            ctx.Log($"step {s} {steps[s]}: renderResolution {ctx.Commands.Invoke("settings.get", new { name = "renderResolution" })}");
            await ctx.Commands.RunJob("capture.hdr", new
            {
                path = Path.GetFullPath(Path.Combine(root, s.ToString(), "{target}.bin")), targets = new[] { "surface", "hdr" },
                meta = new { scenario = "resize-surface", step = steps[s] },
            });
        }
        if (Environment.GetEnvironmentVariable("BR_MODULE_PUBLICATION_VALIDATE") == "1") {
            JsonElement stats = ctx.Commands.Invoke("module.publications");
            ctx.Log($"module.publications {stats.GetRawText()}");
            long Count(string name) => stats.GetProperty(name).GetInt64();
            if (Count("mixed") != 0 || Count("resolver_mismatches") != 0)
                throw new InvalidOperationException($"publication validation failed: mixed {Count("mixed")}, resolver mismatches {Count("resolver_mismatches")}");
        }
    }
}
