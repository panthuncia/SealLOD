// Strand hair and the ProceduralWind plugin's wind (stage 4 M0; docs/hair.md, "Physical drag and media (M0)"). One wavy groom
// on an 11 cm head, simulated with physical drag in air, and the guides' mean deviation from their rigid pose read every
// frame (hair.sim metrics):
//   (a) still air from hair.sim (wind_source "hair", wind 0): the rest;
//   (b) wind_source "procedural": the ProceduralWind field where that plugin is in the graph and blowing, hair.sim's (still)
//       wind otherwise;
//   (c) wind_source "hair" with hair.sim wind set to what the field gives with no gust (EXPECTED_WIND below) and no gust.
// With the plugin (the demo's BR_DEMO_PROCEDURAL_WIND="strength,gust,x,y"), (b) must move the hair as (c) does on average
// and vary with the shared gust (DynamicWindGust); without it (b) must stay at the rest. Every frame's metrics go to
// HAIR_WIND_OUT (a CSV) when set.
//   BR_DEMO_PROCEDURAL_WIND=0.6,0.5,0,1 BasicRenderer.exe --script scenarios/hair/hair_wind_share.cs --script-exit --script-fixed-dt 0.0166667
// Needs a host with the hair plugin (the demo), in raster mode, and a fixed 1/60 s frame.

[Scenario("hair-wind-share", TimeoutSeconds = 600, Description = "Hair reads the ProceduralWind field when that plugin is present.")]
public sealed class HairWindShare : Scenario
{
    const float HeadScale = 0.22f;
    static readonly Vec3 HeadPosition = (0, 1.6, 0);

    sealed record Sample(ulong Frame, int Phase, double Deviation, double SpeedMax, uint Guides);
    readonly SortedDictionary<ulong, Sample> _samples = new();
    int _phase;

    void Collect(ScenarioContext ctx)
    {
        foreach (var row in ctx.Commands.Invoke("hair.sim").GetProperty("metrics").EnumerateArray()) {
            if (row.GetProperty("instance").GetUInt32() != 0) continue;
            ulong frame = row.GetProperty("frame").GetUInt64();
            if (_samples.ContainsKey(frame)) continue;
            _samples[frame] = new Sample(frame, _phase, row.GetProperty("deviation_mean").GetDouble(), row.GetProperty("speed_max").GetDouble(),
                row.GetProperty("guides").GetUInt32());
        }
    }

    async Task Step(ScenarioContext ctx, int frames)
    {
        for (int frame = 0; frame < frames; ++frame) {
            await ctx.NextFrame();
            Collect(ctx);
        }
    }

    List<Sample> Phase(int phase, int skip) => _samples.Values.Where(s => s.Phase == phase).Skip(skip).ToList();

    static (double Mean, double Spread) Stats(List<Sample> samples)
    {
        if (samples.Count == 0) return (double.NaN, double.NaN);
        double mean = samples.Average(s => s.Deviation);
        return (mean, Math.Sqrt(samples.Average(s => (s.Deviation - mean) * (s.Deviation - mean))));
    }

    public override async Task Run(ScenarioContext ctx)
    {
        ctx.Settings["enablePathTracing"] = false;
        var head = ctx.Scene.Instantiate("../assets/sphere.glb", position: HeadPosition, name: "hair-wind-head").Scaled(HeadScale);
        await head.WhenReady();
        ctx.Camera.Fov(50).LookAt(eye: (HeadPosition.X, HeadPosition.Y + 0.1, HeadPosition.Z + 1.5), target: HeadPosition);

        // What the field gives (no world cache: its fallback, the state's direction with exposure 1) at the speed hair takes for
        // strength 1, in renderer space: Skyrim (x, y, z-up) is renderer (x, z, -y).
        string? asked = Environment.GetEnvironmentVariable("BR_DEMO_PROCEDURAL_WIND");
        bool present = asked != null;
        double[] parts = (asked ?? "0.35,0.2,1,0").Split(',').Select(p => double.Parse(p, System.Globalization.CultureInfo.InvariantCulture)).ToArray();
        double strength = parts[0], gust = parts.Length > 1 ? parts[1] : 0.2, x = parts.Length > 2 ? parts[2] : 1.0, y = parts.Length > 3 ? parts[3] : 0.0;
        double norm = Math.Max(Math.Sqrt(x * x + y * y), 1e-9);
        const double speedPerStrength = 10.0;
        double[] expected = { strength * speedPerStrength * x / norm, 0.0, -strength * speedPerStrength * y / norm };

        var commands = ctx.Commands;
        commands.Invoke("hair.clear");
        commands.Invoke("hair.sim", new {
            enabled = false, frame_seconds = 1.0 / 60.0, lod_force_level = 8.0, lod_point_budget = 0, wind = new[] { 0.0, 0.0, 0.0 }, gust_amplitude = 0.0,
            wind_source = "hair", procedural_wind_speed = speedPerStrength,
        });
        commands.Invoke("hair.medium", new { preset = "air", drag = "physical" });
        uint asset = commands.Invoke("hair.load", new {
            procedural = new { style = "wavy", strands = 10000, seed = 22, radius = 0.5, length = 0.9, droop = 6.0, wave_amplitude = 0.012, wave_count = 5.0,
                root_width = 0.0004, tip_width = 0.0002, points = 33 },
            max_guides = 1024,
        }).GetProperty("asset").GetUInt32();
        uint instance = commands.Invoke("hair.attach", new { asset, entity = "hair-wind-head" }).GetProperty("instance").GetUInt32();
        commands.Invoke("hair.colliders", new { instance, colliders = new[] { new { center = new[] { 0.0, 0.0, 0.0 }, radius = 0.5 } } });
        commands.Invoke("hair.stats", new { continuous = true });
        await ctx.WaitUntilStable();
        ctx.Require(Math.Abs(ctx.DeltaTime - 1.0 / 60.0) < 1e-5, "the scenario runs with --script-fixed-dt 0.0166667");
        commands.Invoke("hair.sim", new { enabled = true, reset = true });

        _phase = 1;
        await Step(ctx, 180);
        _phase = 2;
        commands.Invoke("hair.sim", new { wind_source = "procedural" });
        await Step(ctx, 480);
        _phase = 3;
        commands.Invoke("hair.sim", new { wind_source = "hair", wind = expected, gust_amplitude = 0.0 });
        await Step(ctx, 480);

        var rest = Stats(Phase(1, 120));
        var procedural = Stats(Phase(2, 120));
        var constant = Stats(Phase(3, 120));
        ctx.Log($"wind share: plugin {(present ? asked : "absent")}; expected wind {string.Join(",", expected.Select(v => v.ToString("F2")))} m/s; mean deviation (spread) " +
            $"rest {rest.Mean * 1000:F2} ({rest.Spread * 1000:F2}) mm, procedural {procedural.Mean * 1000:F2} ({procedural.Spread * 1000:F2}) mm, " +
            $"hair.sim's wind of the same speed {constant.Mean * 1000:F2} ({constant.Spread * 1000:F2}) mm");
        if (present) {
            ctx.Check(procedural.Mean > rest.Mean + 0.5 * (constant.Mean - rest.Mean), "the ProceduralWind field moves the hair (mean deviation past half of hair.sim's wind of its speed)");
            ctx.Check(procedural.Mean < rest.Mean + 2.0 * (constant.Mean - rest.Mean), "and not more than twice as far");
            if (gust > 0.0) ctx.Check(procedural.Spread > 2.0 * constant.Spread, "its gust varies the deviation (spread past twice the steady wind's)");
        } else {
            ctx.Check(Math.Abs(procedural.Mean - rest.Mean) < 0.1 * Math.Max(constant.Mean - rest.Mean, 1e-4), "without the plugin, wind_source procedural is hair.sim's still air");
        }

        if (Environment.GetEnvironmentVariable("HAIR_WIND_OUT") is string outPath) {
            using var writer = new System.IO.StreamWriter(outPath);
            writer.WriteLine("frame,phase,deviation_mean,speed_max,guides");
            foreach (var s in _samples.Values) writer.WriteLine($"{s.Frame},{s.Phase},{s.Deviation:R},{s.SpeedMax:R},{s.Guides}");
        }
        commands.Invoke("hair.sim", new { enabled = false, lod_force_level = -1.0, frame_seconds = 0.0, wind = new[] { 0.0, 0.0, 0.0 }, gust_amplitude = 0.5,
            wind_source = "procedural" });
        commands.Invoke("hair.clear");
    }
}
