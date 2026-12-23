// Per-instance values in material programs (docs/material/Materials_Cutover.md stage 3d2). Two instances of dielectric_r40.glb
// share its material, bound to instance_programs.mtlx's M_inst_tint: each takes its own albedo from instance.tint.
//   0  left tint (0.9, 0.3, 0.2), right tint (0.2, 0.4, 0.9), set by material.instance   -> the spheres differ
//   1  the material bound to M_inst_a, left's tint as a constant                          -> left half must match 0
//   2  the material bound to M_inst_b, right's tint as a constant                         -> right half must match 0
//   3  back to M_inst_tint, left's value cleared                                          -> right half matches 0
//   4  the material bound to M_inst_default, the slot's default as a constant             -> left half must match 3
// Compare the hdr.bin halves (left sphere at x < 0.5 of the image).
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramInstance.cs --script-exit
//
// Environment: PROGRAM_INSTANCE_DIR (default captures/program_instance), PROGRAM_INSTANCE_MODE (deferred_vsm, the default,
// stochastic, or pathtraced: each step's accumulation.dds at PROGRAM_INSTANCE_PT_SPP samples, default 64, through the programs'
// path tracer closest hits).
using System.IO;
using System.Linq;

[Scenario("program-instance", TimeoutSeconds = 60, Description = "Materials cutover stage 3d2: per-instance values through programs.")]
public sealed class ProgramInstance : Scenario
{
    const string Sphere = "dielectric_r40";

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "instance_programs.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("PROGRAM_INSTANCE_DIR") ?? "captures/program_instance");
        string mode = Environment.GetEnvironmentVariable("PROGRAM_INSTANCE_MODE") ?? "deferred_vsm";
        if (mode is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown PROGRAM_INSTANCE_MODE '{mode}'");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("PROGRAM_INSTANCE_PT_SPP"), out var n) && n > 0 ? n : 64u;
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        models.Add(scene.Instantiate(Path.Combine(here, Sphere + ".glb"), position: (-0.6, 0.5, 0.0), name: "left"));
        models.Add(scene.Instantiate(Path.Combine(here, Sphere + ".glb"), position: (0.6, 0.5, 0.0), name: "right"));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.2, 2.8), target: (0, 0.5, 0.0));

        // The content path binds the loaded materials to programs of their own: let those land first, or they replace the
        // bindings below.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= 2) break;
            if (ctx.TimeoutTime - waitStart > 10.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }
        ctx.Commands.Invoke("material.instance", new { @object = "left", slot = "tint", value = new[] { 0.9, 0.3, 0.2 } });
        ctx.Commands.Invoke("material.instance", new { @object = "right", slot = "instance.tint", value = new[] { 0.2, 0.4, 0.9 } });
        await Bind(ctx, file, "M_inst_tint");
        await Capture(ctx, Path.Combine(root, "0"), "per-instance tints");

        await Bind(ctx, file, "M_inst_a");
        await Capture(ctx, Path.Combine(root, "1"), "constant a");
        await Bind(ctx, file, "M_inst_b");
        await Capture(ctx, Path.Combine(root, "2"), "constant b");

        ctx.Commands.Invoke("material.instance", new { @object = "left", slot = "tint", clear = true });
        await Bind(ctx, file, "M_inst_tint");
        await Capture(ctx, Path.Combine(root, "3"), "left cleared");
        await Bind(ctx, file, "M_inst_default");
        await Capture(ctx, Path.Combine(root, "4"), "constant default");
        ctx.Log("program-instance: captured");
    }

    static async Task Bind(ScenarioContext ctx, string file, string program)
    {
        ctx.Commands.Invoke("material.program", new { material = Sphere, file, name = program });
        // The binding goes live when its bin does (material.programs counts the pending rows).
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            if (pending == 0) { ctx.Log($"program-instance: {program} live ({stats.GetProperty("live_rows").GetInt32()} rows)"); break; }
            if (ctx.TimeoutTime - waitStart > 10.0) throw new TimeoutException($"the program did not go live: {pending} pending");
            await ctx.NextFrame();
        }
    }

    static uint s_pathTracedSpp;

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        if (s_pathTracedSpp != 0u) {
            // A fresh accumulation of the step's scene: toggling accumulation restarts it (the toggle rebuilds the graph off the
            // frame, so wait until the buffer is gone and back).
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = s_pathTracedSpp }, TimeSpan.FromSeconds(30));
            ctx.Log($"program-instance: {what} captured to {directory}");
            return;
        }
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "hdr" } });
        ctx.Log($"program-instance: {what} captured to {directory}");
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
