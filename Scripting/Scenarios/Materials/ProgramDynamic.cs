// Per-frame dynamic values and time in material programs (docs/material/Materials_Cutover.md stage 3d). Two spheres take
// dynamic_programs.mtlx's scrolled texture: dielectric_r40 by the dynamic value material.uvOffset, dielectric_r60 by time.
//   0  offset (0.25, 0.125) set by material.dynamic; time held at 8 s     -> both spheres scrolled by (0.25, 0.125)
//   1  both spheres bound to M_dyn_static, the same offset as a constant  -> must match 0
//   2  back to the dynamic programs, offset (0.5, 0.375), time held at 16 -> both spheres move against 1
//   3, 4  time released, 120 frames apart                                 -> only dielectric_r60 moves
// Compare the hdr.bin files with material_image_compare.py.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramDynamic.cs --script-exit
//
// Environment: PROGRAM_DYNAMIC_DIR (default captures/program_dynamic), PROGRAM_DYNAMIC_MODE (deferred_vsm, the default, or
// stochastic).
using System.IO;
using System.Linq;

[Scenario("program-dynamic", TimeoutSeconds = 60, Description = "Materials cutover stage 3d: dynamic values and time through programs.")]
public sealed class ProgramDynamic : Scenario
{
    const string OffsetSphere = "dielectric_r40";
    const string TimeSphere = "dielectric_r60";

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "dynamic_programs.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("PROGRAM_DYNAMIC_DIR") ?? "captures/program_dynamic");
        string mode = Environment.GetEnvironmentVariable("PROGRAM_DYNAMIC_MODE") ?? "deferred_vsm";
        ctx.Settings.Set("enablePathTracing", false);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        models.Add(scene.Instantiate(Path.Combine(here, OffsetSphere + ".glb"), position: (-0.6, 0.5, 0.0)));
        models.Add(scene.Instantiate(Path.Combine(here, TimeSphere + ".glb"), position: (0.6, 0.5, 0.0)));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.2, 2.8), target: (0, 0.5, 0.0));

        // The content path binds the loaded materials to programs of their own: let those land first, or they replace the
        // bindings below.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= models.Count) break;
            if (ctx.TimeoutTime - waitStart > 10.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }
        ctx.Commands.Invoke("material.time", new { seconds = 8.0 });
        ctx.Commands.Invoke("material.dynamic", new { name = OffsetSphere, slot = "uvOffset", value = new[] { 0.25, 0.125 } });
        await Bind(ctx, file, "M_dyn_offset", "M_dyn_time");
        await Capture(ctx, Path.Combine(root, "0"), "dynamic programs");

        await Bind(ctx, file, "M_dyn_static", "M_dyn_static");
        await Capture(ctx, Path.Combine(root, "1"), "static program");

        ctx.Commands.Invoke("material.time", new { seconds = 16.0 });
        ctx.Commands.Invoke("material.dynamic", new { name = OffsetSphere, slot = "material.uvOffset", value = new[] { 0.5, 0.375 } });
        await Bind(ctx, file, "M_dyn_offset", "M_dyn_time");
        await Capture(ctx, Path.Combine(root, "2"), "moved");

        ctx.Commands.Invoke("material.time", new { release = true });
        await Capture(ctx, Path.Combine(root, "3"), "time running");
        await ctx.Frames(120);
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(root, "4", "{target}.bin"), targets = new[] { "hdr" } });
        ctx.Log("program-dynamic: captured");
    }

    static async Task Bind(ScenarioContext ctx, string file, string offsetProgram, string timeProgram)
    {
        ctx.Commands.Invoke("material.program", new { material = OffsetSphere, file, name = offsetProgram });
        ctx.Commands.Invoke("material.program", new { material = TimeSphere, file, name = timeProgram });
        // The bindings go live when their bins do (material.programs counts the pending rows).
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0) { ctx.Log($"program-dynamic: {offsetProgram}, {timeProgram} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); break; }
            if (ctx.TimeoutTime - waitStart > 10.0) throw new TimeoutException($"the programs did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.WaitUntilStable();
        await ctx.Frames(60);
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "hdr" } });
        ctx.Log($"program-dynamic: {what} captured to {directory}");
    }
}
