// Hair in a real raster workload (step S14a, docs/hair.md "S14a results"): the Zorah scene cache at capped quality, sun only,
// a fixed eye-level camera, and a few sphere heads with grooms in view, simulated with every guide (hair_stress.cs's controls
// and its rest / shake / gust motions). For measuring what hair costs in a game-like frame and where async compute can hide it.
//
//   set SARP_RT_PATH_TRACING=0 & set SARP_TEXTURE_FEEDBACK_FORCE_MIP=4
//   BasicRenderer.exe --script scenarios\hair\hair_zorah.cs --script-fixed-dt 0.0166667
//
// ZORAH_SCENE overrides the scene cache (default D:\Caches\zorah\zorah_textured_public.v1.brscene.json); ZORAH_LOD_ERROR_PIXELS
// (3) is clodLodErrorPixels, set before the load. The scene's own sun is the only light.
// HAIR_ZORAH_GROOMS: comma-separated grooms, one head each, left to right (curly,wcurly,combed; names as in hair_stress.cs:
//   straight, wavy, curly, combed, wstraight, wcurly; the two models from HAIR_STRESS_HAIR_DIR).
// HAIR_ZORAH_VIEW=ex,ey,ez,tx,ty,tz: the camera (default: standing in the paved garden court, looking north at the hedge).
//   The heads stand in a row HAIR_ZORAH_DISTANCE (1.8) m in front of the eye, HAIR_ZORAH_SPACING (0.45) m apart, at eye height.
// HAIR_ZORAH_LEAN: comma-separated renderer features to turn off (shadows, gtao, ssr, ibl, bloom, rtreflections, rtshadows), for VRAM.
// HAIR_ZORAH_COST_DIR: cost mode for a driver (cost_zorah.py in the step's tools), as hair_stress.cs's: it holds each state until
//   go.txt names it, after writing it to ready.txt: "nohair" (no grooms loaded), then the grooms are loaded and "static" (simulation
//   off), "rest", "shake" (every head yaws +-40 degrees at 3 Hz) and "gust" (12 m/s across the view, +-60% at 1 Hz), then "done".
//   Without it the scenario loads the grooms, simulates at rest and runs until stopped.
// HAIR_ZORAH_FORCE_LEVEL: hair.sim lod_force_level (8: every guide simulated, as the stress suite; -1: the view decides).

[Scenario("hair-zorah", TimeoutSeconds = 0, Description = "Zorah with simulated grooms in view: hair cost in a raster frame (S14a).")]
public sealed class HairZorah : Scenario
{
    const double FrameSeconds = 1.0 / 60.0;
    const float HeadScale = 0.18f;   // sphere.glb (radius 0.5) as a 9 cm head
    const string DefaultScene = @"D:\Caches\zorah\zorah_textured_public.v1.brscene.json";
    static readonly double[] CombDirection = { 0.0, -0.4, 1.0 };

    sealed record GroomSpec(string Name, string Style, uint Points, uint MaxVertexLevel, double WaveAmplitude, double WaveCount, uint Seed,
        double Length = 0.25, double ExitDegrees = 90.0, string? File = null, double UnitScale = 0.0, double[]? Offset = null, double HeadRadius = 0.5);

    static readonly GroomSpec[] Grooms = {
        new("straight", "straight", 33, 5, 0.0, 0.0, 11),
        new("wavy", "wavy", 33, 5, 0.006, 5.0, 12),
        new("curly", "curly", 65, 6, 0.005, 8.0, 13),
        new("combed", "straight", 33, 5, 0.0, 0.0, 14, ExitDegrees: 15.0),
        new("wstraight", "file", 0, 5, 0.0, 0.0, 0, File: "wStraight.hair", UnitScale: 0.016218, Offset: new[] { 0.184055, -0.471993, -0.006498 }, HeadRadius: 0.4253),
        new("wcurly", "file", 0, 6, 0.0, 0.0, 0, File: "wCurly.hair", UnitScale: 0.016735, Offset: new[] { 0.186672, -0.508775, 0.000462 }, HeadRadius: 0.4210),
    };

    sealed class Head
    {
        public GroomSpec Groom = Grooms[0];
        public Model? Entity;
        public Vec3 Position;
        public double BaseYaw;
        public uint Instance;
    }

    static string Env(string name, string fallback) => Environment.GetEnvironmentVariable(name) is { Length: > 0 } v ? v : fallback;
    static double EnvDouble(string name, double fallback) => double.TryParse(Environment.GetEnvironmentVariable(name),
        System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var v) ? v : fallback;

    public override async Task Run(ScenarioContext ctx)
    {
        var commands = ctx.Commands;
        ctx.Settings["enablePathTracing"] = false;
        double lodError = EnvDouble("ZORAH_LOD_ERROR_PIXELS", 3.0);
        if (lodError > 0) ctx.Settings["clodLodErrorPixels"] = (float)lodError;
        var lean = new Dictionary<string, string> {
            ["shadows"] = "enableShadows", ["gtao"] = "enableGTAO", ["ssr"] = "enableScreenSpaceReflections", ["ibl"] = "enableImageBasedLighting",
            ["bloom"] = "enableBloom", ["rtreflections"] = "enableRayTracedReflections", ["rtshadows"] = "enableRayTracedShadows",
        };
        foreach (var feature in Env("HAIR_ZORAH_LEAN", "").Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)) {
            ctx.Require(lean.ContainsKey(feature), $"HAIR_ZORAH_LEAN names known features ({feature})");
            ctx.Settings[lean[feature]] = false;
        }

        // The camera: eye and target.
        var view = Env("HAIR_ZORAH_VIEW", "-10,1.6,27,-10,1.35,19").Split(',').Select(s => float.Parse(s, System.Globalization.CultureInfo.InvariantCulture)).ToArray();
        ctx.Require(view.Length == 6, "HAIR_ZORAH_VIEW is ex,ey,ez,tx,ty,tz");
        Vec3 eye = new(view[0], view[1], view[2]), target = new(view[3], view[4], view[5]);
        ctx.Camera.Fov(60).LookAt(eye, target, (0, 1, 0));

        string path = Env("ZORAH_SCENE", DefaultScene);
        ctx.Log($"zorah: loading {path} (clodLodErrorPixels {lodError})");
        await ctx.Scene.LoadModel(path, name: "zorah", timeout: TimeSpan.FromMinutes(10));
        ctx.Log("zorah: placed");

        // The heads: in a row across the view, HAIR_ZORAH_DISTANCE in front of the eye, at its height.
        var names = Env("HAIR_ZORAH_GROOMS", "curly,wcurly,combed").Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        string hairDir = Env("HAIR_STRESS_HAIR_DIR", "").Replace('\\', '/');
        Vec3 forward = target - eye;
        forward = new Vec3(forward.X, 0f, forward.Z);
        forward = forward / (float)Math.Sqrt(forward.X * forward.X + forward.Z * forward.Z);
        Vec3 right = new(-forward.Z, 0f, forward.X);
        float distance = (float)EnvDouble("HAIR_ZORAH_DISTANCE", 1.8), spacing = (float)EnvDouble("HAIR_ZORAH_SPACING", 0.45);
        double faceYaw = Math.Atan2(-forward.X, -forward.Z) * 180.0 / Math.PI + 180.0; // the head's -z (its face) towards the eye
        var heads = new List<Head>();
        for (int i = 0; i < names.Length; ++i) {
            var groom = Grooms.FirstOrDefault(g => g.Name == names[i]);
            ctx.Require(groom != null, $"HAIR_ZORAH_GROOMS names known grooms ({names[i]})");
            if (groom!.File != null) ctx.Require(System.IO.File.Exists(hairDir + "/" + groom.File), $"HAIR_STRESS_HAIR_DIR holds {groom.File}");
            var head = new Head { Groom = groom, BaseYaw = faceYaw + (groom.File != null ? 90.0 : 0.0) };
            head.Position = eye + forward * distance + right * (spacing * (i - 0.5f * (names.Length - 1)));
            head.Entity = ctx.Scene.Instantiate("../assets/sphere.glb", position: head.Position, name: $"zorah-head-{i}").Scaled(HeadScale);
            head.Entity.Rotation = Quat.AxisAngle(Vec3.UnitY, head.BaseYaw);
            heads.Add(head);
        }
        foreach (var head in heads) await head.Entity!.WhenReady();

        commands.Invoke("hair.clear");
        commands.Invoke("hair.debug", new { view = "off" });
        // hair_stress.cs's controls (every guide simulated unless HAIR_ZORAH_FORCE_LEVEL says otherwise).
        commands.Invoke("hair.sim", new {
            enabled = false, gravity = new[] { 0.0, -9.81, 0.0 }, damping = 3.0, stretch_compliance = 0.0, bend_compliance = 1e-5, shape_compliance = 0.01,
            step_seconds = FrameSeconds, substeps = 4u, max_steps = 4, wind = new[] { 0.0, 0.0, 0.0 }, gust_amplitude = 0.5, gust_frequency = 0.7,
            friction = 0.3, collision_margin = 0.002, teleport_distance = 1.0, frame_seconds = FrameSeconds, follow_publication = true,
            lod_full_coverage = 1.0, lod_level0_coverage = 0.125, lod_off_coverage = 0.03, lod_rate = 2.0, lod_force_level = EnvDouble("HAIR_ZORAH_FORCE_LEVEL", 8.0),
            lod_point_budget = 0, promote_seconds = 0.25, demote_seconds = 0.25, count_tunnels = false,
        });

        string? costDir = Environment.GetEnvironmentVariable("HAIR_ZORAH_COST_DIR");
        string ready = costDir != null ? System.IO.Path.Combine(costDir, "ready.txt") : "", go = costDir != null ? System.IO.Path.Combine(costDir, "go.txt") : "";
        if (costDir != null) System.IO.Directory.CreateDirectory(costDir);
        // Holds a state until the driver names it in go.txt; `each` runs every frame (k from 1).
        async Task Hold(string token, Action<long>? each = null)
        {
            if (costDir == null) return;
            System.IO.File.WriteAllText(ready, token);
            ctx.Log($"zorah-cost: ready {token}");
            for (long k = 1; ; ++k) {
                each?.Invoke(k);
                await ctx.NextFrame();
                try {
                    if (System.IO.File.Exists(go) && System.IO.File.ReadAllText(go).Trim() == token) break;
                } catch (System.IO.IOException) { }
            }
        }

        await ctx.WaitUntilStable();
        await ctx.Frames(60);
        await Hold("nohair");

        foreach (var head in heads) {
            var groom = head.Groom;
            var load = new Dictionary<string, object?> { ["max_vertex_level"] = groom.MaxVertexLevel };
            if (groom.File != null) {
                load["path"] = hairDir + "/" + groom.File;
                load["unit_scale"] = groom.UnitScale;
                load["offset"] = groom.Offset;
                load["up_axis"] = "z";
            } else {
                load["procedural"] = new {
                    style = groom.Style, strands = 20000u, seed = groom.Seed, radius = 0.5, length = groom.Length / HeadScale, droop = 6.0,
                    wave_amplitude = groom.WaveAmplitude / HeadScale, wave_count = groom.WaveCount, root_width = 80e-6 / HeadScale, tip_width = 40e-6 / HeadScale,
                    points = groom.Points, exit_degrees = groom.ExitDegrees, comb = CombDirection,
                    obstacles = new object[] { new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = 0.28 } },
                };
            }
            uint asset = commands.Invoke("hair.load", load).GetProperty("asset").GetUInt32();
            head.Instance = commands.Invoke("hair.attach", new { asset, entity = head.Entity!.Name, color = new[] { 0.10, 0.06, 0.03 } }).GetProperty("instance").GetUInt32();
            commands.Invoke("hair.colliders", new { instance = head.Instance, colliders = new object[] {
                new { center = new[] { 0.0, 0.0, 0.0 }, radius = groom.HeadRadius },
                new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = groom.File != null ? 0.25 : 0.28 },
            }, body_entity = "" });
            ctx.Log($"zorah: {groom.Name} on {head.Entity.Name} (instance {head.Instance})");
        }
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        var stats = commands.Invoke("hair.stats");
        ctx.Log($"zorah: hair {stats.GetProperty("strands")} strands, memory {stats.GetProperty("memory").GetProperty("capacity_bytes").GetDouble() / 1048576.0:F0} MB pooled");
        await Hold("static");

        commands.Invoke("hair.sim", new { enabled = true, reset = true });
        await ctx.Frames(180);
        if (costDir == null) {
            ctx.Log("zorah: simulating at rest; running until stopped");
            await ctx.Until(() => false, timeout: null);
            return;
        }
        await Hold("rest");
        void Yaw(double degrees) { foreach (var head in heads) head.Entity!.Rotation = Quat.AxisAngle(Vec3.UnitY, head.BaseYaw + degrees); }
        await Hold("shake", k => Yaw(40.0 * Math.Sin(2 * Math.PI * 3.0 * k * FrameSeconds)));
        Yaw(0.0);
        await ctx.Frames(60);
        commands.Invoke("hair.sim", new { wind = new[] { (double)right.X * 12.0, 0.0, (double)right.Z * 12.0 }, gust_amplitude = 0.6, gust_frequency = 1.0 });
        await Hold("gust");
        commands.Invoke("hair.sim", new { wind = new[] { 0.0, 0.0, 0.0 }, gust_amplitude = 0.0 });
        await ctx.Frames(30);
        System.IO.File.WriteAllText(ready, "done");
        ctx.Log("zorah-cost: done");
        await ctx.Until(() => false, timeout: null);
    }
}
