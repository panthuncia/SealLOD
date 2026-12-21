// A surface contributor's full surface (docs/material/Materials_Overhaul_Plan.md §11.4, OP8.4; Plugins/ExampleContributor):
// two analytic spheres the example contributor's pass ray casts after material evaluation and writes into the canonical surface
// with its material program, over the floor. Steps, per mode:
//   off     the contributor off (the floor alone)
//   plain   its one-slab program (orgm_openpbr_surface over the sphere's tint, roughness 0.5): simple pixels, no record
//   coat    its coated program (a clear coat of roughness 0.1, IOR 1.6, over a base of roughness 0.6): complex pixels, two closures
//           under a dielectric cover, each with a record from the pool's tail (MaterialsWriteSurfaceForm)
// Per step <dir>/<mode>/<step>/: the surface and hdr at a deterministic frame; <dir>/contributor.json the example.contributor
// replies. Raster modes only: the spheres have no ray hit, so the path tracer does not see them. SARP scripts/materials_gate.py
// (check_contributor) judges them.
//
//   set BR_DEMO_EXAMPLE_CONTRIBUTOR=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ContributorCoat.cs --script-exit
//
// Environment: CONTRIBUTOR_DIR (default captures/contributor_coat), CONTRIBUTOR_MODES (comma list of deferred_vsm, stochastic;
// default deferred_vsm,stochastic).
using System.IO;
using System.Linq;
using System.Text.Json;

[Scenario("contributor-coat", TimeoutSeconds = 60, Description = "Materials OP8.4: a contributor module's coated surface, stored with records.")]
public sealed class ContributorCoat : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("CONTRIBUTOR_DIR") ?? "captures/contributor_coat");
        string[] modes = (Environment.GetEnvironmentVariable("CONTRIBUTOR_MODES") ?? "deferred_vsm,stochastic").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic")) throw new ArgumentException($"unknown CONTRIBUTOR_MODES entry '{m}' (raster modes only)");
        }
        var initial = ctx.Commands.Invoke("example.contributor");
        if (!initial.GetProperty("added").GetBoolean()) throw new InvalidOperationException("the example contributor is not added: run with BR_DEMO_EXAMPLE_CONTRIBUTOR=1");

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var floor = scene.Instantiate(Path.Combine(here, "floor.glb"));
        await floor.WhenReady();
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.3, 3.4), target: (0, 0.45, 0.0));
        ctx.Commands.Invoke("example.contributor", new {
            variant = "off",
            spheres = new object[] {
                new { center = new[] { -0.6, 0.5, 0.0 }, radius = 0.45, tint = new[] { 0.8, 0.25, 0.2 } },
                new { center = new[] { 0.6, 0.5, 0.0 }, radius = 0.45, tint = new[] { 0.2, 0.4, 0.8 } },
            },
        });
        Directory.CreateDirectory(root);
        var report = new Dictionary<string, object>();
        foreach (string mode in modes) {
            ctx.Settings.Set("enablePathTracing", false);
            ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
            foreach (string step in new[] { "off", "plain", "coat" }) {
                ctx.Commands.Invoke("example.contributor", new { variant = step });
                await Capture(ctx, Path.Combine(root, mode, step), $"{mode}: {step}");
                report[$"{mode}/{step}"] = JsonSerializer.Deserialize<JsonElement>(ctx.Commands.Invoke("example.contributor").GetRawText());
            }
        }
        ctx.Commands.Invoke("example.contributor", new { variant = "off" });
        File.WriteAllText(Path.Combine(root, "contributor.json"), JsonSerializer.Serialize(report));
        ctx.Log($"contributor-coat: captured; {JsonSerializer.Serialize(report)}");
    }

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
        ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 63) / 64 * 64;
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
            at_frame = atFrame, timeout_seconds = 20.0 });
        ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
        ctx.Log($"contributor-coat: {what} captured to {directory}");
    }
}
