// Changes a running scene and compares the image with the same scene reached another way: a light without shadows that moves, many
// lights added at once, objects spawned and removed over and over, and a camera that zooms, cuts away and comes back.
// The log must stay free of errors; run it with BASICRENDERER_VULKAN_VALIDATION=1 after changes to scene ingestion or lights.
//
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/SceneChanges.cs --script-exit
using System.IO;
using System.Linq;

[Scenario("scene-changes", TimeoutSeconds = 85, Description = "A scene changed while it runs looks like the scene made that way.")]
public sealed class SceneChanges : Scenario
{
    const int Tile = 32;

    public override async Task Run(ScenarioContext ctx)
    {
        string folder = Path.Combine(Path.GetTempPath(), $"scene_changes_{Environment.ProcessId}");
        Directory.CreateDirectory(folder);
        try { await Changes(ctx, folder); }
        finally { Directory.Delete(folder, true); }
    }

    static async Task Changes(ScenarioContext ctx, string folder)
    {
        var scene = ctx.Scene;
        string Asset(string name) => Path.Combine(ctx.ScenarioDirectory, "..", "assets", name + ".glb");
        ctx.Settings.Set("enablePathTracing", false);
        var models = new List<Model> { scene.Instantiate(Asset("plane")) };
        for (int x = -2; x <= 2; x++) models.Add(scene.Instantiate(Asset("cube"), position: (x * 2.5, 0.5, 0)));
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(50).LookAt(eye: (0, 7, 11), target: (0, 0, 0));

        async Task<float[]> See(string name)
        {
            await ctx.Frames(40);
            string path = Path.Combine(folder, name + ".dds");
            await ctx.Capture.Hdr(path, target: "hdr");
            return Tiles(path);
        }

        void Same(float[] seen, float[] expected, string what)
        {
            float peak = expected.Max(), worst = 0;
            int bad = 0;
            for (int i = 0; i < expected.Length; i++) {
                float off = MathF.Abs(seen[i] - expected[i]) / MathF.Max(expected[i], 0.02f * peak);
                worst = MathF.Max(worst, off);
                if (off > 0.25f) bad++;
            }
            ctx.Log($"{what}: {bad} of {expected.Length} tiles differ, worst {worst:0.000}");
            ctx.Check(bad <= expected.Length / 200, what);
        }

        // A light without shadows, moved, against one made where it went.
        var light = scene.PointLight(position: (-5, 2, 1.5), intensity: 60f, range: 12, shadows: false);
        var before = await See("light_before");
        light.At(5, 2, 1.5f);
        var moved = await See("light_moved");
        light.Destroy();
        light = scene.PointLight(position: (5, 2, 1.5), intensity: 60f, range: 12, shadows: false);
        var made = await See("light_made");
        Same(moved, made, "a moved light without shadows lights from its new place");
        ctx.Check(before.Zip(made).Count(p => MathF.Abs(p.First - p.Second) > 0.25f * p.Second) > made.Length / 20, "control: the light's place shows");

        // A hundred lights in one frame, and gone again.
        var many = Enumerable.Range(0, 100).Select(i =>
            scene.PointLight(position: (i % 10 * 1.2 - 5.4, 1.5, i / 10 * 1.2 - 5.4), intensity: 4f, range: 4, shadows: false)).ToArray();
        var hundred = await See("many_lights");
        ctx.Check(hundred.Sum() > 1.1f * made.Sum(), "a hundred lights add light");
        await ctx.Frames(60);
        Same(await See("many_lights_later"), hundred, "a hundred lights stay as they were");
        foreach (var one in many) one.Destroy();
        Same(await See("many_lights_gone"), made, "removed lights leave nothing");

        // Objects spawned and removed while others stay.
        for (int round = 0; round < 6; round++) {
            var spawned = Enumerable.Range(0, 120).Select(i =>
                scene.Instantiate(i % 2 == 0 ? Asset("cube") : Asset("sphere"), position: (i % 12 - 5.5, 1.5 + round * 0.1, i / 12 - 4.5))).ToArray();
            await ctx.Frames(round % 3 == 0 ? 1 : 12); // also before they are drawn
            foreach (var one in spawned) one.Destroy();
            await ctx.Frames(2);
        }
        Same(await See("spawned_gone"), made, "removed objects leave nothing and take nothing with them");

        // Zoom, and a cut to another place and back.
        ctx.Camera.Fov(20);
        await ctx.Frames(3);
        ctx.Camera.Fov(50);
        Same(await See("zoomed_back"), made, "a zoom and back");
        ctx.Camera.LookAt(eye: (4000, 7, 11), target: (4000, 0, 0));
        await ctx.Frames(5);
        ctx.Camera.LookAt(eye: (0, 7, 11), target: (0, 0, 0));
        ctx.Camera.ResetHistory();
        Same(await See("cut_back"), made, "a cut away and back");
    }

    // The mean luminance of each tile of an RGBA32F DDS.
    static float[] Tiles(string path)
    {
        byte[] bytes = File.ReadAllBytes(path);
        int height = BitConverter.ToInt32(bytes, 12), width = BitConverter.ToInt32(bytes, 16), start = bytes.Length - width * height * 16;
        int across = width / Tile, down = height / Tile;
        var tiles = new float[across * down];
        for (int y = 0; y < down * Tile; y++)
            for (int x = 0; x < across * Tile; x++) {
                int at = start + (y * width + x) * 16;
                float l = 0.2126f * BitConverter.ToSingle(bytes, at) + 0.7152f * BitConverter.ToSingle(bytes, at + 4) + 0.0722f * BitConverter.ToSingle(bytes, at + 8);
                tiles[y / Tile * across + x / Tile] += l / (Tile * Tile);
            }
        return tiles;
    }
}
