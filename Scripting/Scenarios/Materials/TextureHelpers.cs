// orgmlib's coordinate, texture animation and blending helpers, and the vertex colour's alpha, each beside a twin written out with
// standard nodes (texture_helpers.mtlx): eight cards of texture_helpers/, material time held at 3 s.
//   helpers   the eight programs that use a helper
//   twins     the same cards with the twins       -> must match helpers
// texture_helpers_check.py compares them, card by card.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/TextureHelpers.cs --script-exit
//
// Environment: TEXTURE_HELPERS_DIR (default captures/texture_helpers), TEXTURE_HELPERS_MODE (deferred_vsm, the default, or pathtraced).
using System.IO;
using System.Linq;

[Scenario("texture-helpers", TimeoutSeconds = 60, Description = "orgmlib's texture helpers against written-out twins.")]
public sealed class TextureHelpers : Scenario
{
    const int Cards = 8;

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "texture_helpers.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("TEXTURE_HELPERS_DIR") ?? "captures/texture_helpers");
        bool traced = Environment.GetEnvironmentVariable("TEXTURE_HELPERS_MODE") == "pathtraced";
        ctx.Settings.Set("enablePathTracing", traced);
        if (traced) ctx.Settings.Set("pathTracingMaxBounces", 1);
        ctx.Settings.Set("enableStochasticLighting", false);
        await ctx.Frames(10);
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.3, -0.4, -1.0), intensity: 4f);
        var models = new List<Model>();
        for (int i = 0; i < Cards; i++) {
            models.Add(scene.Instantiate(Path.Combine(here, "texture_helpers", $"helper_card_{i}.glb"), position: ((i % 4 - 1.5) * 1.1, i < 4 ? 1.1 : 0.0, 0.0)));
        }
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0.0, 1.05, 4.2), target: (0, 1.05, 0));
        ctx.Commands.Invoke("material.time", new { seconds = 3.0 });
        foreach (var (step, prefix) in new[] { ("helpers", "M_H"), ("twins", "M_T") }) {
            for (int i = 0; i < Cards; i++) {
                ctx.Commands.Invoke("material.program", new { material = $"helper_card_{i}", file, name = $"{prefix}{i}" });
            }
            await ctx.Frames(10);
            double start = ctx.TimeoutTime;
            while (ctx.Commands.Invoke("material.programs").GetProperty("pending_rows").GetUInt32() != 0) {
                if (ctx.TimeoutTime - start > 25.0) throw new TimeoutException($"{step}: programs still pending");
                await ctx.NextFrame();
            }
            await ctx.WaitUntilStable();
            await ctx.Frames(45);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(root, step, "{target}.{frame}.bin"), frames = 16, average = true,
                targets = new[] { "hdr_pre_upscale" } });
            ctx.Log($"texture-helpers: {step} captured");
        }
    }
}
