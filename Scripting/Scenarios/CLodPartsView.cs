// A still view of many copies of one model, for measuring cluster LOD (SARP's scripts/clod_parts_runs.py). Runs until stopped.
//   BasicRenderer.exe --script scenarios/CLodPartsView.cs
// CLOD_VIEW_MODEL is the model file (a sphere by default). CLOD_VIEW_SIDE=n (1) places n x n copies, CLOD_VIEW_SPACING=m (10) metres apart.
// CLOD_VIEW_CAMERA=ex,ey,ez,tx,ty,tz is the eye and the target (default: over the near edge, looking across the field).
// CLOD_VIEW_PATH_TRACED=1 path traces it.

[Scenario("clod-parts-view", TimeoutSeconds = 0, Description = "A still field of copies of one model.")]
public sealed class CLodPartsView : Scenario
{
    static string? Text(string name) => System.Environment.GetEnvironmentVariable(name) is { Length: > 0 } value ? value : null;
    static double Number(string text) => double.Parse(text, System.Globalization.CultureInfo.InvariantCulture);

    public override async Task Run(ScenarioContext ctx)
    {
        var model = Text("CLOD_VIEW_MODEL") ?? "assets/sphere.glb";
        int side = int.Parse(Text("CLOD_VIEW_SIDE") ?? "1");
        double spacing = Number(Text("CLOD_VIEW_SPACING") ?? "10");
        ctx.Settings["enablePathTracing"] = Text("CLOD_VIEW_PATH_TRACED") == "1";
        ctx.Scene.DirectionalLight(direction: (-0.4, -1.0, -0.3), intensity: 6f);

        double half = (side - 1) * spacing / 2;
        var copies = new List<Task>();
        for (int i = 0; i < side * side; i++) {
            copies.Add(ctx.Scene.Instantiate(model, position: (i % side * spacing - half, 0.0, i / side * spacing - half)).WhenReady());
        }

        var c = (Text("CLOD_VIEW_CAMERA") ?? FormattableString.Invariant($"0,{4 + spacing},{half + 2 * spacing},0,2,0")).Split(',').Select(Number).ToArray();
        ctx.Camera.Fov(60).LookAt(eye: (c[0], c[1], c[2]), target: (c[3], c[4], c[5]));
        await Task.WhenAll(copies);
        ctx.Log($"clod-parts-view: {copies.Count} copies placed");
        await ctx.Until(() => false, timeout: null);
    }
}
