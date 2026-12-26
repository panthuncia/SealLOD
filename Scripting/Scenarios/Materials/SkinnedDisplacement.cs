// A displaced material on a skinned mesh, seen where only the animated pose is in view: the Reyes stages must cull and tessellate the
// pose they draw. skinned_bar.glb swings its tip by 40 degrees; the camera looks closely at where the tip is at one end of the swing,
// with the tip's bind pose off screen. The bar's largest share of the image over a swing must be the same with a small displacement
// (M_push_time, a thirty-second of a metre) as without. skinned_displacement_check.py compares them.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   set BR_TEST_REYES_ANY_HEIGHT=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/SkinnedDisplacement.cs --script-exit
//
// Environment: SKINNED_DISPLACEMENT_DIR (default captures/skinned_displacement).
using System.IO;

[Scenario("skinned-displacement", TimeoutSeconds = 60, Description = "A displaced material on a skinned mesh keeps its animated shape.")]
public sealed class SkinnedDisplacement : Scenario
{
    static readonly string[] Targets = { "raw:Builtin::PrimaryCamera::LinearDepthMap" };
    const int Samples = 40;

    public override async Task Run(ScenarioContext ctx)
    {
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("SKINNED_DISPLACEMENT_DIR") ?? "captures/skinned_displacement");
        ctx.Settings.Set("enablePathTracing", false);
        ctx.Settings.Set("clodDisableReyesRasterization", false);
        ctx.Settings.Set("objectReyesDisplacementScale", 1.0f);
        await ctx.Frames(10);
        ctx.Scene.DirectionalLight(direction: (-0.3, -1.0, -0.6), intensity: 6f);
        var bar = ctx.Scene.Instantiate("../assets/skinned_bar.glb");
        await bar.WhenReady();
        ctx.Camera.Fov(22).LookAt(eye: (-0.32, 0.87, 0.9), target: (-0.32, 0.87, 0.0));
        ctx.Commands.Invoke("material.time", new { seconds = 1.0 });
        await ctx.WaitUntilStable();
        await Swing(ctx, root, "plain");
        ctx.Commands.Invoke("material.program", new { material = "skinned_bar", file = Path.Combine(ctx.ScenarioDirectory, "animated_programs.mtlx"), name = "M_push_time" });
        await ctx.Frames(10);
        double start = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetUInt32() == 0 && stats.GetProperty("displacement_live_rows").GetUInt32() >= 1) break;
            if (ctx.TimeoutTime - start > 20.0) throw new TimeoutException("the displacement program did not go live");
            await ctx.NextFrame();
        }
        await ctx.WaitUntilStable();
        await Swing(ctx, root, "displaced");
        ctx.Log("skinned-displacement: captured");
    }

    // Single frames spread over a little more than one swing (4 s).
    static async Task Swing(ScenarioContext ctx, string root, string name)
    {
        double begin = ctx.TimeoutTime;
        for (int i = 0; i < Samples; i++) {
            while (ctx.TimeoutTime - begin < 4.4 * i / Samples) await ctx.NextFrame();
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(root, name, i.ToString("00"), "{target}.{frame}.bin"), frames = 1, targets = Targets });
        }
        ctx.Log($"skinned-displacement: {name} captured");
    }
}
