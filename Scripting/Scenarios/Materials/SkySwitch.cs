// Switches the environment while one is still loading, many times over, and compares the image with the same environment set once
// and left alone. The log must stay free of errors; run it with BASICRENDERER_VULKAN_VALIDATION=1 after changes to environments.
//
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/SkySwitch.cs --script-exit
using System.IO;
using System.Linq;

[Scenario("sky-switch", TimeoutSeconds = 85, Description = "Environments switched while they load end as the last one asked for.")]
public sealed class SkySwitch : Scenario
{
    public override async Task Run(ScenarioContext ctx)
    {
        string folder = Path.Combine(Path.GetTempPath(), $"sky_switch_{Environment.ProcessId}");
        Directory.CreateDirectory(folder);
        try { await Switch(ctx, folder); }
        finally { Directory.Delete(folder, true); }
    }

    static async Task Switch(ScenarioContext ctx, string folder)
    {
        string skies = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment");
        foreach (string name in new[] { "black", "furnace" })
            File.Copy(Path.Combine(ctx.ScenarioDirectory, name + ".hdr"), Path.Combine(skies, name + ".hdr"), overwrite: true);

        var scene = ctx.Scene;
        ctx.Settings.Set("enablePathTracing", false);
        string Asset(string name) => Path.Combine(ctx.ScenarioDirectory, "..", "assets", name + ".glb");
        var models = new[] { scene.Instantiate(Asset("plane")), scene.Instantiate(Asset("sphere"), position: (0, 1, 0)) };
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(50).LookAt(eye: (0, 3, 6), target: (0, 0.5, 0));
        await ctx.WaitUntilStable();

        async Task<float[]> See(string name)
        {
            await ctx.Frames(120);
            await ctx.WaitUntilStable();
            string path = Path.Combine(folder, name + ".dds");
            await ctx.Capture.Hdr(path, target: "hdr");
            return Luminance(path);
        }

        async Task<float[]> Settled(string environment)
        {
            scene.Environment(environment);
            return await See(environment);
        }

        void Same(float[] seen, float[] expected, string what)
        {
            float mean = expected.Average(), off = seen.Zip(expected).Average(p => MathF.Abs(p.First - p.Second));
            ctx.Log($"{what}: mean {seen.Average():0.0000}, expected {mean:0.0000}, difference {off:0.0000}");
            ctx.Check(off <= 0.03f * mean + 1e-3f, what);
        }

        var furnace = await Settled("furnace");
        var black = await Settled("black");
        var sky = await Settled("sky");
        ctx.Log($"means: furnace {furnace.Average():0.0000}, black {black.Average():0.0000}, sky {sky.Average():0.0000}");
        ctx.Check(furnace.Average() > 4 * black.Average() + 0.01f, "control: the environment shows");

        // One after the other with 0 to 3 frames between, so that loads, conversions and removals overlap.
        string[] order = { "furnace", "black", "sky" };
        for (int i = 0; i < 45; i++) {
            ctx.Log($"switch {i}: {order[i % 3]}"); // what the log ends with, should the GPU fault
            scene.Environment(order[i % 3]);
            if (i % 4 != 0) await ctx.Frames(i % 4);
        }
        Same(await See("after_switches"), sky, "the last of many switches");

        scene.Environment("no_such_sky");
        await ctx.Frames(3);
        scene.Environment("black");
        Same(await See("after_missing"), black, "a missing environment, then black");

        scene.Environment("furnace");
        scene.Environment("no_such_sky");
        var missing = await See("missing");
        ctx.Log($"missing: mean {missing.Average():0.0000}");
        ctx.Check(missing.Average() < 0.5f * furnace.Average(), "a missing environment lights nothing");

        Same(await Settled("furnace"), furnace, "furnace again");
    }

    // The mean luminance of each 32 x 32 tile of an RGBA32F DDS.
    static float[] Luminance(string path)
    {
        const int Tile = 32;
        byte[] bytes = File.ReadAllBytes(path);
        int height = BitConverter.ToInt32(bytes, 12), width = BitConverter.ToInt32(bytes, 16), start = bytes.Length - width * height * 16;
        int across = width / Tile, down = height / Tile;
        var tiles = new float[across * down];
        for (int y = 0; y < down * Tile; y++)
            for (int x = 0; x < across * Tile; x++) {
                int at = start + (y * width + x) * 16;
                tiles[y / Tile * across + x / Tile] += (0.2126f * BitConverter.ToSingle(bytes, at) + 0.7152f * BitConverter.ToSingle(bytes, at + 4) +
                    0.0722f * BitConverter.ToSingle(bytes, at + 8)) / (Tile * Tile);
            }
        return tiles;
    }
}
