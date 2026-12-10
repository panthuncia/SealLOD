// Registered closure kinds through material programs (docs/material/Materials_Cutover.md stage 3c): the kinds scene of
// MaterialBaselines.cs (clay_sphere, then the two glTF EXTERNAL_DIFFUSE spheres), captured on the fixed path twice (the A/A
// pair), then with the two kind spheres bound by material.program to kind_programs.mtlx's twins of them, whose records the
// kernel encodes on the GPU. Compare 2/hdr.bin (bound) and 1/hdr.bin against 0/hdr.bin with material_image_compare.py.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   set BR_EXAMPLE_MATERIAL_KINDS=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramKinds.cs --script-exit
//
// Environment: PROGRAM_KINDS_DIR (default captures/program_kinds), PROGRAM_KINDS_MODE (deferred_vsm, the default, or stochastic).
using System.IO;
using System.Linq;

[Scenario("program-kinds", TimeoutSeconds = 60, Description = "Materials cutover stage 3c: registered kinds through programs against the fixed path.")]
public sealed class ProgramKinds : Scenario
{
    static readonly (string Material, string Program)[] Bindings =
    {
        ("kind_clay_sphere", "M_kind_clay"),
        ("kind_tinted_sphere", "M_kind_tinted"),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("PROGRAM_KINDS_DIR") ?? "captures/program_kinds");
        string mode = Environment.GetEnvironmentVariable("PROGRAM_KINDS_MODE") ?? "deferred_vsm";
        ctx.Settings.Set("enablePathTracing", false);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        string[] row = { "clay_sphere", "kind_clay_sphere", "kind_tinted_sphere" };
        for (int i = 0; i < row.Length; i++) models.Add(scene.Instantiate(Path.Combine(here, row[i] + ".glb"), position: ((i - 1.0) * 1.2, 0.5, 0.0)));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.4, 3.6), target: (0, 0.5, 0.0));

        for (int n = 0; n < 2; n++) await Capture(ctx, Path.Combine(root, n.ToString()), "fixed path");
        // Since stage 4e the kind spheres' content descriptions bind to programs themselves, so the fixed path above is the
        // programs' path unless BR_MATERIAL_PROGRAMS=0. A name binding replaces a row's content binding: the live row count stays
        // and the program count grows.
        var initial = ctx.Commands.Invoke("material.programs");
        int before = initial.GetProperty("live_rows").GetInt32(), programsBefore = initial.GetProperty("programs").GetInt32();
        foreach (var b in Bindings) {
            ctx.Commands.Invoke("material.program", new { material = b.Material, file = Path.Combine(here, "kind_programs.mtlx"), name = b.Program });
        }
        // The bindings go live when their bins do: wait for a new program and no pending rows (material.programs counts them).
        for (int frame = 0; ; frame++) {
            var stats = ctx.Commands.Invoke("material.programs");
            int live = stats.GetProperty("live_rows").GetInt32(), pending = stats.GetProperty("pending_rows").GetInt32();
            int programs = stats.GetProperty("programs").GetInt32();
            bool content = before > 2; // the kind spheres were already bound by their descriptions
            if (pending == 0 && (content ? programs > programsBefore : live >= before + Bindings.Length)) { ctx.Log($"program-kinds: {live} rows live"); break; }
            if (frame > 600) throw new TimeoutException($"the kind programs did not go live: {live} live, {pending} pending");
            await ctx.NextFrame();
        }
        await Capture(ctx, Path.Combine(root, "2"), "programs");
        ctx.Log("program-kinds: captured");
    }

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.WaitUntilStable();
        await ctx.Frames(60);
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" } });
        ctx.Log($"program-kinds: {what} captured to {directory}");
    }
}
