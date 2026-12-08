// Slab plan P2.7: slab.report over the Phase 0 material fixtures (glTF dielectrics and metals, emissive, glass, masked card,
// and the USD coat, textured coat and fuzz spheres). The report goes to SLAB_REPORT_PATH (default
// captures/slab_report.txt); the scenario waits for it and logs its summary line, after material.backend's counts.
//
//   python Scripting/Scenarios/Materials/make_fixtures.py        (once)
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/SlabReport.cs --script-exit

using System.IO;

[Scenario("slab-report", TimeoutSeconds = 60, Description = "Slab plan P2.7: the slab compiler's report for the material fixtures.")]
public sealed class SlabReport : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string path = Path.GetFullPath(Environment.GetEnvironmentVariable("SLAB_REPORT_PATH") ?? "captures/slab_report.txt");
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        if (File.Exists(path)) File.Delete(path);

        var scene = ctx.Scene;
        string[] files = {
            "floor.glb", "dielectric_r40.glb", "metal_r05.glb", "metal_r60.glb", "red_dielectric.glb", "emissive_panel.glb",
            "glass_red.glb", "masked_card.glb", "coat_sphere.usda", "coat_textured_sphere.usda", "fuzz_sphere.usda", "stress_panel.usda",
        };
        var models = files.Select((f, i) => scene.Instantiate(f, position: ((i - files.Length / 2) * 1.2, 0.5, -2.0))).ToList();
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(60).LookAt(eye: (0, 2.0, 6.0), target: (0, 0.4, -2.0));
        await ctx.Frames(30);

        // The session backend and, per content family, what renders on it (plan P5; logged by the renderer).
        ctx.Log($"material.backend: {ctx.Commands.Invoke("material.backend", new { })}");
        var reply = ctx.Commands.Invoke("slab.report", new { path, max_closures = 4 });
        ctx.Log($"slab.report: {reply}");
        for (int i = 0; i < 600 && !File.Exists(path); i++) await ctx.Frames(1);
        ctx.Check(File.Exists(path), $"report written to {path}");
        await ctx.Frames(10); // the worker writes the file in one go; let it close
        string summary = File.ReadLines(path).First();
        ctx.Log(summary);
        ctx.Check(summary.StartsWith("slab.report:"), "report starts with its summary");
    }
}
