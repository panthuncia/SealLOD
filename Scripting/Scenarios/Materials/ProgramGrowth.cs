// Program storage growth under load (docs/material/Materials_Overhaul_Plan.md OP6b.2b). The program table's storage (binding
// table, instance rows, constant blocks, spans, value records and row records) is one group of the renderer's module publication
// service. With every table starting at one element, spheres placed in batches while frames run grow it again and again: each
// sphere's material binds a content program of its own (rows, constants, spans), and tinted spheres bound mid-run to
// instance_programs.mtlx's M_inst_tint each take an instance value (value records). The service validates every frame
// (BR_MODULE_PUBLICATION_VALIDATE): its group holds the versions of one post, and each family's resolver binds the version the
// frame's publication names. The run fails on a mixed set, a resolver mismatch, or no growth bound.
//
//   set BR_MODULE_PUBLICATION_VALIDATE=1
//   set BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=1
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramGrowth.cs --script-exit
//
// PROGRAM_GROWTH_MODE=pathtraced runs it with the path tracer on (each program's closest hit joins the state object as the
// table grows; the tinted spheres' instance values reach the path tracer through them).
// PROGRAM_GROWTH_CAPTURE=<dir> captures the settled scene: hdr.bin, or accumulation.dds at 64 samples when path traced.
using System.IO;
using System.Linq;
using System.Text.Json;

[Scenario("program-growth", TimeoutSeconds = 60, Description = "Materials overhaul OP6b.2b: program storage grows while frames run; no frame binds a mixed set.")]
public sealed class ProgramGrowth : Scenario
{
    static readonly string[] Spheres = {
        "dielectric_r05", "dielectric_r20", "dielectric_r60", "dielectric_r80", "dielectric_r100", "metal_r05", "metal_r20",
        "metal_r40", "metal_r60", "metal_r80", "metal_r100", "sheen_sphere", "coat_sphere_gltf", "glint_sphere", "red_dielectric",
        "specular_tint_sphere" };
    const string Tinted = "dielectric_r40";

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "instance_programs.mtlx");
        string mode = Environment.GetEnvironmentVariable("PROGRAM_GROWTH_MODE") ?? "deferred_vsm";
        if (mode is not ("deferred_vsm" or "pathtraced")) throw new ArgumentException($"unknown PROGRAM_GROWTH_MODE '{mode}'");
        bool pathTraced = mode == "pathtraced";
        ctx.Settings.Set("enablePathTracing", pathTraced);
        ctx.Settings.Set("pathTracingAccumulate", pathTraced);
        ctx.Settings.Set("pathTracingSampleLimit", pathTraced ? 64u : 0u);
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        ctx.Camera.Fov(60).LookAt(eye: (0, 4.0, 8.0), target: (0, 0.5, 0.0));
        var floor = scene.Instantiate(Path.Combine(here, "floor.glb"));
        await floor.WhenReady();
        var start = Publications(ctx, "start");
        if (!start.GetProperty("validating").GetBoolean())
            throw new InvalidOperationException("set BR_MODULE_PUBLICATION_VALIDATE=1: the run checks what frames bind");

        var placed = new List<Model> { floor };
        for (int batch = 0; batch < Spheres.Length; batch++) {
            double x = (batch % 8) * 0.9 - 3.15, z = (batch / 8) * 1.2 - 1.2;
            placed.Add(scene.Instantiate(Path.Combine(here, Spheres[batch] + ".glb"), position: (x, 0.5, z), name: $"s{batch}"));
            var tinted = scene.Instantiate(Path.Combine(here, Tinted + ".glb"), position: (x, 0.5, z + 2.4), name: $"t{batch}");
            placed.Add(tinted);
            await tinted.WhenReady();
            ctx.Commands.Invoke("material.instance", new { @object = $"t{batch}", slot = "instance.tint",
                value = new[] { 0.2 + 0.05 * batch, 0.9 - 0.05 * batch, 0.4 } });
            // Programs bind mid-run: the tinted spheres' material to M_inst_tint, then away and back.
            if (batch == 2 || batch == 12) ctx.Commands.Invoke("material.program", new { material = Tinted, file, name = "M_inst_tint" });
            if (batch == 8) ctx.Commands.Invoke("material.program", new { material = Tinted, file, name = "M_inst_a" });
            await ctx.Frames(3);
        }
        await Task.WhenAll(placed.Select(m => m.WhenReady()));
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0) {
                ctx.Log($"program-growth: settled ({stats.GetProperty("live_rows").GetInt32()} live rows, {stats.GetProperty("instance_rows").GetInt32()} instance rows)");
                break;
            }
            if (ctx.TimeoutTime - waitStart > 10.0) throw new TimeoutException("the bindings did not go live");
            await ctx.NextFrame();
        }
        await ctx.Frames(30);
        if (Environment.GetEnvironmentVariable("PROGRAM_GROWTH_CAPTURE") is { Length: > 0 } captureDir) {
            await ctx.WaitUntilStable();
            if (pathTraced) {
                ctx.Settings.Set("pathTracingAccumulate", false);
                await ctx.Frames(10);
                ctx.Settings.Set("pathTracingAccumulate", true);
                await ctx.Frames(10);
                await ctx.Commands.RunJob("capture.hdr", new { path = Path.GetFullPath(Path.Combine(captureDir, "accumulation.dds")),
                    target = "accumulation", spp = 64u }, TimeSpan.FromSeconds(30));
            } else {
                await ctx.Commands.RunJob("capture.hdr", new { path = Path.GetFullPath(Path.Combine(captureDir, "{target}.bin")),
                    targets = new[] { "hdr" } });
            }
            ctx.Log($"program-growth: {mode} captured to {captureDir}");
        }

        var end = Publications(ctx, "end");
        long Get(string name) => end.GetProperty(name).GetInt64();
        if (Get("mixed") != 0) throw new InvalidOperationException($"{Get("mixed")} frame group checks bound a mixed set");
        if (Get("resolver_mismatches") != 0) throw new InvalidOperationException($"{Get("resolver_mismatches")} resolver mismatches");
        if (Get("growths") == 0) throw new InvalidOperationException("no frame bound a grown version: set BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=1");
        if (Get("posts_bound") < 2) throw new InvalidOperationException("frames bound fewer than two posts");
        ctx.Log("program-growth: passed");
    }

    static JsonElement Publications(ScenarioContext ctx, string when)
    {
        JsonElement r = ctx.Commands.Invoke("module.publications");
        ctx.Log($"program-growth: {when}: {r.GetRawText()}");
        return r;
    }
}
