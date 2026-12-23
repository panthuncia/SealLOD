// The axes of tangent-space normal maps, as glTF defines them (+x along +u, +y against +v). normal_card.glb's map holds four upright
// bands, left to right: tilted 40 degrees to +x (right), -x (left), +y (up), -y (down). The sun comes from the right, then from above:
// each time the band tilted to it must be the brightest. surface.*: the stored surface, with the shading normals. normal_card_geometry.glb above it has the same tilts as vertex normals and no
// map: the two cards must look alike. Beside it the card as a Skyrim shape (left, its map green down) and as
// UsdPreviewSurface (right). Captures <step>/hdr.bin (raster) and <step>/accumulation.dds (path traced).
//
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/NormalMap.cs --script-exit
//
// NORMAL_MAP_DIR=<dir>: where the captures go.
using System.IO;

[Scenario("normal-map", TimeoutSeconds = 60, Description = "The axes of tangent-space normal maps, raster and path traced.")]
public sealed class NormalMap : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string dir = Environment.GetEnvironmentVariable("NORMAL_MAP_DIR") ?? throw new InvalidOperationException("set NORMAL_MAP_DIR");
        ctx.Settings.Set("enablePathTracing", false);
        var card = ctx.Scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "normal_card.glb"));
        var control = ctx.Scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "normal_card_geometry.glb"));
        control.At(0, 1.3f, 0);
        var skyrim = ctx.Scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "skyrim_library", "normal_card.usda"));
        skyrim.At(-1.8f, 0, 0);
        var usd = ctx.Scene.Instantiate(Path.Combine(ctx.ScenarioDirectory, "normal_card.usda"));
        usd.At(1.8f, 0, 0);
        await card.WhenReady();
        await skyrim.WhenReady();
        await usd.WhenReady();
        await control.WhenReady();
        ctx.Camera.Fov(60).LookAt(eye: (0, 1.25, 3), target: (0, 1.25, 0));
        var sun = ctx.Scene.DirectionalLight(direction: (-1, 0, -0.7), intensity: 6f);
        await ctx.WaitUntilStable();
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.GetFullPath(Path.Combine(dir, "right", "{target}.bin")), targets = new[] { "surface", "hdr" } });
        await PathTraced(ctx, Path.Combine(dir, "right"));
        ctx.Settings.Set("enablePathTracing", false);
        sun.Destroy();
        ctx.Scene.DirectionalLight(direction: (0, -1, -0.7), intensity: 6f);
        await ctx.Frames(30);
        await ctx.WaitUntilStable();
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.GetFullPath(Path.Combine(dir, "above", "hdr.bin")), targets = new[] { "hdr" } });
        await PathTraced(ctx, Path.Combine(dir, "above"));
        ctx.Log("normal-map: captured");
    }

    static async Task PathTraced(ScenarioContext ctx, string dir)
    {
        ctx.Settings.Set("enablePathTracing", true);
        ctx.Settings.Set("pathTracingSampleLimit", 64u);
        ctx.Settings.Set("pathTracingAccumulate", false);
        await ctx.Frames(10);  // the path tracer asks for its programs
        await ctx.WaitUntilStable();
        ctx.Settings.Set("pathTracingAccumulate", true);
        await ctx.Frames(10);
        await ctx.Commands.RunJob("capture.hdr", new { path = Path.GetFullPath(Path.Combine(dir, "accumulation.dds")), target = "accumulation", spp = 64u },
            TimeSpan.FromSeconds(30));
        ctx.Settings.Set("pathTracingAccumulate", false);
    }
}
