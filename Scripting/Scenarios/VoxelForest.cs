// A forest of one tree model, for measuring what drawing voxels costs (docs/voxel-raster-optimization-experiments.md). Runs until stopped.
//   BasicRenderer.exe --script scenarios/VoxelForest.cs
// VOXEL_FOREST_MODEL is the tree's file. VOXEL_FOREST_SIDE=n (72) plants n x n trees, VOXEL_FOREST_SPACING=m (9) metres apart, each moved and
// turned by a fixed random sequence. VOXEL_FOREST_VIEW is a view below or ex,ey,ez,yaw,pitch in metres and degrees (yaw 0 looks along -z).
// VOXEL_FOREST_VIEW_FILE is a file that is watched for another view: "<view>;" cuts to it, "<view> move;" also moves it sideways and back.

[Scenario("voxel-forest", TimeoutSeconds = 0, Description = "A forest seen from the air, for the cost of voxels.")]
public sealed class VoxelForest : Scenario
{
    // The forest begins at z = 0 and goes on along -z.
    static readonly Dictionary<string, string> Views = new()
    {
        ["aerial"] = "0,90,20,0,-25",   // near trees to the horizon
        ["mid"] = "0,150,-150,0,-60",   // straight at trees 130 to 250 m away
        ["high"] = "0,420,-60,0,-55",   // trees 400 to 800 m away: a voxel is about a pixel
        ["ground"] = "4,1.8,-40,0,4",
    };

    static string? Text(string name) => System.Environment.GetEnvironmentVariable(name) is { Length: > 0 } value ? value : null;
    static double Number(string text) => double.Parse(text, System.Globalization.CultureInfo.InvariantCulture);

    static void Look(ScenarioContext ctx, double[] c, double aside)
    {
        double yaw = c[3] * System.Math.PI / 180, pitch = c[4] * System.Math.PI / 180;
        double x = c[0] + aside * System.Math.Cos(yaw), z = c[2] + aside * System.Math.Sin(yaw);
        ctx.Camera.LookAt(eye: (x, c[1], z),
            target: (x + System.Math.Sin(yaw) * System.Math.Cos(pitch), c[1] + System.Math.Sin(pitch), z - System.Math.Cos(yaw) * System.Math.Cos(pitch)));
    }

    public override async Task Run(ScenarioContext ctx)
    {
        var model = Text("VOXEL_FOREST_MODEL") ?? "assets/sphere.glb";
        int side = int.Parse(Text("VOXEL_FOREST_SIDE") ?? "72");
        double spacing = Number(Text("VOXEL_FOREST_SPACING") ?? "9");
        ctx.Settings["enablePathTracing"] = false;
        ctx.Scene.DirectionalLight(direction: (-0.4, -1.0, -0.3), intensity: 6f);
        ctx.Scene.Instantiate("assets/plane.glb", position: (0, 0, -side * spacing / 2)).Scaled((float)(side * spacing + 400));

        var random = new System.Random(1);
        var trees = new List<Task>();
        for (int i = 0; i < side * side; i++)
        {
            double x = (i % side - (side - 1) * 0.5 + (random.NextDouble() - 0.5) * 0.5) * spacing;
            double z = -(i / side + (random.NextDouble() - 0.5) * 0.5) * spacing;
            var tree = ctx.Scene.Instantiate(model, position: (x, 0, z));
            tree.Rotated(0, random.NextDouble() * 360);
            trees.Add(tree.WhenReady());
        }

        string last = Text("VOXEL_FOREST_VIEW") ?? "aerial";
        double[] Place(string view) => (Views.TryGetValue(view, out var known) ? known : view).Split(',').Select(Number).ToArray();
        ctx.Camera.Fov(60);
        var place = Place(last);
        Look(ctx, place, 0);
        await Task.WhenAll(trees);
        ctx.Log($"voxel-forest: {trees.Count} copies placed");

        var file = Text("VOXEL_FOREST_VIEW_FILE");
        bool moving = false;
        int frame = 0;
        for (;;)
        {
            string line = last;
            try { if (file != null && System.IO.File.Exists(file)) line = System.IO.File.ReadAllText(file).Trim(); } catch (System.IO.IOException) { }
            if (line != last && line.EndsWith(";"))
            {
                last = line;
                var words = line.TrimEnd(';').Split(' ');
                place = Place(words[0]);
                moving = words.Contains("move");
                frame = 0;
                Look(ctx, place, 0);
                ctx.Camera.ResetHistory();
                ctx.Log($"voxel-forest: view {line}");
            }
            // 0.15 m a frame at most, whatever the frame rate: two builds see the same frames.
            if (moving) Look(ctx, place, 12 * System.Math.Sin(++frame / 80.0));
            await ctx.NextFrame();
        }
    }
}
