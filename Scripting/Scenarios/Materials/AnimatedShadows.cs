// Materials whose shape changes: a cutout and a displacement that follow time or a per-frame dynamic value. Their shadows and
// motion vectors must follow (docs/material/Materials_Language_Reference.md, "Animated shapes"). animated_programs.mtlx on
// masked_card.glb and displaced_panel.usda, lit by the sun, VSM raster mode Reyes.
//   t4_ref       time held at 4 s, the shadow pages rebuilt (the sun nudged and put back)
//   t12          time held at 12 s                                      -> must match t12_ref
//   t12_ref      the same, the pages rebuilt
//   t12_moving   captured while time moves by a millisecond a frame       -> must match t12_ref
//   t4_stepped   time stepped back to 4 s over 32 frames, then held     -> must match t4_ref
//   v4, v12      the dynamic value programs at the equal values         -> must match t4_ref, t12_ref
//   moving_time  motion and depth while time runs from 4 s to 12 s
//   moving_model the same while the panel moves as far instead          -> the panel's motion must match where the depth does
// animated_shadows_check.py compares them.
//
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0
//   set BR_TEST_REYES_ANY_HEIGHT=1
//   set BR_DEMO_TERRAIN_RVT=1
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/AnimatedShadows.cs --script-exit
//
// Environment: ANIMATED_SHADOWS_DIR (default captures/animated_shadows), ANIMATED_SHADOWS_MODE (deferred_vsm, the default, or
// stochastic).
using System.IO;
using System.Linq;

[Scenario("animated-shadows", TimeoutSeconds = 60, Description = "Shadows and motion vectors of materials whose shape changes.")]
public sealed class AnimatedShadows : Scenario
{
    static readonly Vec3 Sun = (-1.0, -1.0, -0.45);
    static readonly Vec3 PanelNormal = new(0.9119f, 0.0f, 0.4104f); // towards the sun: the panel is one-sided, and its whole shadow is in sight
    const int Steps = 32;
    static readonly string[] MotionTargets = { "raw:sarp.surface.motion", "raw:Builtin::PrimaryCamera::LinearDepthMap" };
    string _root = "", _file = "";
    string[] _materials = System.Array.Empty<string>();

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        _file = Path.Combine(here, "animated_programs.mtlx");
        _root = Path.GetFullPath(Environment.GetEnvironmentVariable("ANIMATED_SHADOWS_DIR") ?? "captures/animated_shadows");
        string mode = Environment.GetEnvironmentVariable("ANIMATED_SHADOWS_MODE") ?? "deferred_vsm";
        ctx.Settings.Set("enablePathTracing", false);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        ctx.Settings.Set("clodDisableReyesRasterization", false);
        ctx.Settings.Set("objectReyesDisplacementScale", 1.0f);
        ctx.Commands.Invoke("settings.set", new { values = new Dictionary<string, object> { ["clodVsmRasterMode"] = 2 } });
        await ctx.Frames(10);
        var scene = ctx.Scene;
        var sun = scene.DirectionalLight(direction: Sun, intensity: 6f);
        var card = scene.Instantiate(Path.Combine(here, "masked_card.glb"), position: (-0.8, 0.7, 0.0));
        var panel = scene.Instantiate(Path.Combine(here, "displaced_panel.usda"), position: (1.0, 0.2, 0.0));
        panel.Rotation = Quat.PointZ(PanelNormal);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")), card, panel };
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(50).LookAt(eye: (0.9, 2.2, 3.0), target: (0, 0.3, -0.3));
        ctx.Commands.Invoke("material.time", new { seconds = 4.0 });
        await Settle(ctx, 0, 0);

        await Bind(ctx, "M_cutout_time", "M_push_time");
        await Nudge(ctx, sun);
        await Capture(ctx, "t4_ref");
        ctx.Commands.Invoke("material.time", new { seconds = 12.0 });
        await Capture(ctx, "t12");
        await Nudge(ctx, sun);
        await Capture(ctx, "t12_ref");
        var moving = Capture(ctx, "t12_moving");
        for (int i = 1; !moving.IsCompleted; i++) {
            ctx.Commands.Invoke("material.time", new { seconds = 12.0 + 0.001 * (i % 8) });
            await ctx.NextFrame();
        }
        await moving;
        for (int i = 1; i <= Steps; i++) {
            ctx.Commands.Invoke("material.time", new { seconds = 12.0 - 8.0 * i / Steps });
            await ctx.NextFrame();
        }
        await Capture(ctx, "t4_stepped");

        // The first capture of a target rebuilds the frame graph and starts once that graph is attached. Taken here, so that the
        // moving captures start at the step they name.
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(_root, "warm", "{target}.{frame}.bin"), frames = 1, targets = MotionTargets });
        await ctx.Frames(20);
        await Moving(ctx, "moving_time", 8, 8, i => ctx.Commands.Invoke("material.time", new { seconds = 4.0 + 8.0 * i / Steps }));
        ctx.Commands.Invoke("material.time", new { seconds = 4.0 });
        await ctx.Frames(20);
        Vec3 rest = panel.Position;
        await Moving(ctx, "moving_model", 8, 28, i => panel.Position = rest + PanelNormal * (0.25f * i / Steps));
        panel.Position = rest;

        ctx.Commands.Invoke("material.dynamic", new { name = "*", slot = "edge", value = 0.25 });
        ctx.Commands.Invoke("material.dynamic", new { name = "*", slot = "push", value = 0.125 });
        await Bind(ctx, "M_cutout_value", "M_push_value");
        await Capture(ctx, "v4");
        ctx.Commands.Invoke("material.dynamic", new { name = "*", slot = "edge", value = 0.75 });
        ctx.Commands.Invoke("material.dynamic", new { name = "*", slot = "push", value = 0.375 });
        await Capture(ctx, "v12");
        ctx.Log("animated-shadows: captured");
    }

    // The sun turned a little and back: every shadow page is made again.
    static async Task Nudge(ScenarioContext ctx, Light sun)
    {
        var rest = sun.Rotation;
        sun.Rotation = Quat.PointZ(Sun + new Vec3(0.05f, 0, 0));
        await ctx.Frames(10);
        sun.Rotation = rest;
        await ctx.Frames(10);
    }

    // Steps `set` once a frame until the capture is done, and captures `frames` frames from `first` on. The model's window is longer: its
    // transform reaches the GPU a few frames after the script writes it, and the check pairs the frames by depth.
    async Task Moving(ScenarioContext ctx, string name, int first, int frames, Action<int> set)
    {
        Task? job = null;
        for (int i = 1; job is null || !job.IsCompleted; i++) {
            set(i);
            if (i == first) {
                job = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(_root, name, "{target}.{frame}.bin"), frames, targets = MotionTargets });
            }
            await ctx.NextFrame();
        }
        await job!;
        ctx.Log($"animated-shadows: {name} captured");
    }

    async Task Bind(ScenarioContext ctx, string cutout, string push)
    {
        ctx.Commands.Invoke("material.program", new { material = "masked_card", file = _file, name = cutout });
        ctx.Commands.Invoke("material.program", new { material = "Material", file = _file, name = push });
        await ctx.Frames(10);
        await Settle(ctx, 1, 1);
        ctx.Log($"animated-shadows: {cutout}, {push} live");
    }

    // Until no row waits for its program and this many rows run a coverage and a displacement slice.
    static async Task Settle(ScenarioContext ctx, uint coverage, uint displacement)
    {
        double start = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            uint pending = stats.GetProperty("pending_rows").GetUInt32();
            uint covers = stats.GetProperty("coverage_live_rows").GetUInt32(), displaces = stats.GetProperty("displacement_live_rows").GetUInt32();
            if (pending == 0 && covers >= coverage && displaces >= displacement) return;
            if (ctx.TimeoutTime - start > 20.0) throw new TimeoutException($"{pending} rows pending, {covers} covering, {displaces} displacing");
            await ctx.NextFrame();
        }
    }

    async Task Capture(ScenarioContext ctx, string name)
    {
        await ctx.WaitUntilStable();
        await ctx.Frames(45);
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(_root, name, "{target}.{frame}.bin"), frames = 16, average = true,
            targets = new[] { "hdr_pre_upscale" } });
        ctx.Log($"animated-shadows: {name} captured");
    }
}
