// Strand hair crowd tiers and sleep (docs/hair.md, "Crowd tiers and memory (S9)"). One of the crowd's grooms on an 11 cm head,
// as hair_crowd.cs has them. The scenario reads the simulation's metrics of every frame (hair.sim) and
//   (a) lets the hair settle with the head still, near the camera, until its guides sleep;
//   (b) starts the head swaying and measures the largest move of a drawn vertex in the frames it wakes in;
//   (c) dollies the camera away until the groom is in the far tier and back, with the head swaying, and measures the
//       largest move of a drawn vertex in the frames its tier changes, against the frames either side;
//   (d) dollies again with the head still (the hair asleep through the tier changes).
// It writes every frame's metrics to HAIR_TIERS_OUT (a CSV) when that is set, for comparing runs with tiers and sleep on and
// off on the same motion (HAIR_TIERS_TIERS=0, HAIR_TIERS_SLEEP=0; HAIR_TIERS_GRID=0 turns the grid off, HAIR_TIERS_FAR_CURRENT=1 puts
// the far tier on the current solver).
//   BasicRenderer.exe --script scenarios/hair/hair_tiers.cs --script-exit --script-fixed-dt 0.0166667
// Needs a host with the hair plugin (the demo), in raster mode, and a fixed 1/60 s frame.

[Scenario("hair-tiers", TimeoutSeconds = 900, Description = "Crowd tiers and sleep: tier changes and waking without jumps.")]
public sealed class HairTiers : Scenario
{
    const float HeadScale = 0.22f;
    static readonly Vec3 HeadPosition = (0, 1.6, 0);

    sealed record Sample(ulong Frame, int Phase, double Distance, double Coverage, double Level, uint Tier, uint Guides, uint Sleeping, uint Woken,
        uint SleepingEvaluated, double VertexMotionMax, double VertexMotionMean, double SteadyMotion, double TransitionMotion, double SpeedMax,
        uint ScratchRows, uint StaleGuides);

    readonly SortedDictionary<ulong, Sample> _samples = new();
    Entity? _head;
    bool _sway;
    int _swayFrame;
    int _phase;
    double _distance;

    static bool EnvOn(string name) => Environment.GetEnvironmentVariable(name) != "0";

    void Collect(ScenarioContext ctx)
    {
        foreach (var row in ctx.Commands.Invoke("hair.sim").GetProperty("metrics").EnumerateArray()) {
            if (row.GetProperty("instance").GetUInt32() != 0) continue;
            ulong frame = row.GetProperty("frame").GetUInt64();
            if (_samples.ContainsKey(frame)) continue;
            _samples[frame] = new Sample(frame, _phase, _distance, row.GetProperty("coverage").GetDouble(), row.GetProperty("sim_level").GetDouble(),
                row.GetProperty("tier").GetUInt32(), row.GetProperty("guides").GetUInt32(), row.GetProperty("sleeping_guides").GetUInt32(),
                row.GetProperty("woken_guides").GetUInt32(), row.GetProperty("sleeping_evaluated").GetUInt32(), row.GetProperty("vertex_motion_max").GetDouble(),
                row.GetProperty("vertex_motion_mean").GetDouble(), row.GetProperty("steady_motion").GetDouble(), row.GetProperty("transition_motion").GetDouble(),
                row.GetProperty("speed_max").GetDouble(), row.GetProperty("scratch_rows").GetUInt32(), row.GetProperty("stale_guides").GetUInt32());
        }
    }

    async Task Step(ScenarioContext ctx, int frames = 1)
    {
        for (int frame = 0; frame < frames; ++frame) {
            if (_sway) {
                ++_swayFrame;
                _head!.Position = (HeadPosition.X + 0.05 * Math.Sin(2 * Math.PI * _swayFrame / 120.0), HeadPosition.Y, HeadPosition.Z);
            }
            ctx.Camera.LookAt(eye: (HeadPosition.X, HeadPosition.Y + 0.1, HeadPosition.Z + _distance), target: HeadPosition);
            await ctx.NextFrame();
            Collect(ctx);
        }
    }

    // The camera from `from` to `to` metres over `frames` frames, geometrically (coverage changes at a steady rate).
    async Task Dolly(ScenarioContext ctx, double from, double to, int frames)
    {
        for (int frame = 1; frame <= frames; ++frame) {
            _distance = from * Math.Pow(to / from, (double)frame / frames);
            await Step(ctx);
        }
    }

    List<Sample> Phase(int phase) => _samples.Values.Where(sample => sample.Phase == phase).ToList();

    public override async Task Run(ScenarioContext ctx)
    {
        ctx.Settings["enablePathTracing"] = false;
        var scene = ctx.Scene;
        _head = scene.Instantiate("../assets/sphere.glb", position: HeadPosition, name: "hair-tiers-head").Scaled(HeadScale);
        await _head.WhenReady();
        _distance = 1.5;
        ctx.Camera.Fov(50).LookAt(eye: (HeadPosition.X, HeadPosition.Y + 0.1, HeadPosition.Z + _distance), target: HeadPosition);

        var commands = ctx.Commands;
        commands.Invoke("hair.clear");
        commands.Invoke("hair.sim", new {
            enabled = false, frame_seconds = 1.0 / 60.0, lod_force_level = -1.0, lod_point_budget = 0, wind = new[] { 0.0, 0.0, 0.0 },
            tiers = EnvOn("HAIR_TIERS_TIERS"), sleep_speed = EnvOn("HAIR_TIERS_SLEEP") ? 0.002 : 0.0, grid = EnvOn("HAIR_TIERS_GRID"),
            tier_far_current = Environment.GetEnvironmentVariable("HAIR_TIERS_FAR_CURRENT") == "1", // the far tier on the current solver (test)
        });
        // Stage 4 M2: HAIR_TIERS_MEDIUM, a JSON object sent as hair.medium (e.g. {"preset": "air", "airflow": true}: the near tier's
        // local air field, faded in and out as the groom changes tier).
        if (Environment.GetEnvironmentVariable("HAIR_TIERS_MEDIUM") is string mediumAsked && mediumAsked.TrimStart().StartsWith("{")) {
            var mediumFields = new Dictionary<string, object?>();
            foreach (var p in System.Text.Json.JsonSerializer.Deserialize<System.Text.Json.JsonElement>(mediumAsked).EnumerateObject()) mediumFields[p.Name] = p.Value;
            ctx.Log($"tiers: medium {mediumAsked}: {commands.Invoke("hair.medium", mediumFields)}");
        }
        uint asset = commands.Invoke("hair.load", new {
            procedural = new { style = "wavy", strands = 10000, seed = 22, radius = 0.5, length = 0.9, droop = 6.0, wave_amplitude = 0.012, wave_count = 5.0,
                root_width = 0.0004, tip_width = 0.0002, points = 33 },
            max_guides = 1024,
        }).GetProperty("asset").GetUInt32();
        uint instance = commands.Invoke("hair.attach", new { asset, entity = "hair-tiers-head" }).GetProperty("instance").GetUInt32();
        commands.Invoke("hair.colliders", new { instance, colliders = new[] { new { center = new[] { 0.0, 0.0, 0.0 }, radius = 0.5 } } });
        commands.Invoke("hair.stats", new { continuous = true });
        await ctx.WaitUntilStable();
        ctx.Require(Math.Abs(ctx.DeltaTime - 1.0 / 60.0) < 1e-5, "the scenario runs with --script-fixed-dt 0.0166667");
        var controls = commands.Invoke("hair.sim", new { enabled = true, reset = true });
        ctx.Log($"controls: tiers {controls.GetProperty("tiers")}, sleep_speed {controls.GetProperty("sleep_speed")}");

        // (a) settle, still, near.
        _phase = 1;
        await Step(ctx, 360);
        // (b) the head starts to sway.
        _phase = 2;
        _sway = true;
        await Step(ctx, 120);
        // (c) a dolly out to the far tier and back, swaying.
        _phase = 3;
        await Dolly(ctx, 1.5, 8.0, 480);
        await Dolly(ctx, 8.0, 1.5, 480);
        // (d) the same, still: the hair falls asleep, then the tiers change under it.
        _phase = 4;
        _sway = false;
        await Step(ctx, 240);
        await Dolly(ctx, 1.5, 8.0, 360);
        await Dolly(ctx, 8.0, 1.5, 360);
        _phase = 5;
        await Step(ctx, 60);

        // Reports.
        var settled = Phase(1).Skip(300).ToList();
        var asleep = settled.Where(sample => sample.Guides > 0).ToList();
        ctx.Log($"(a) settled, still: guides {asleep.Select(s => s.Guides).DefaultIfEmpty().Max()}, asleep {asleep.Select(s => s.Sleeping).DefaultIfEmpty().Max()} simulated " +
            $"and {asleep.Select(s => s.SleepingEvaluated).DefaultIfEmpty().Max()} evaluated; fastest point {settled.Select(s => s.SpeedMax).DefaultIfEmpty().Max() * 1000:F2} mm/s; " +
            $"largest vertex move {settled.Select(s => s.VertexMotionMax).DefaultIfEmpty().Max() * 1000:F4} mm");
        var wake = Phase(2);
        var firstWake = wake.FirstOrDefault(sample => sample.Woken > 0);
        ctx.Log($"(b) waking: first woken frame {(firstWake is null ? "none" : firstWake.Frame.ToString())} ({firstWake?.Woken} guides); largest vertex move by frame " +
            string.Join(", ", wake.Take(20).Select(s => $"{s.VertexMotionMax * 1000:F3}")) + " mm");
        foreach (int phase in new[] { 3, 4 }) {
            var samples = Phase(phase);
            var changes = new List<string>();
            double worstRatio = 0.0, worstJump = 0.0;
            for (int i = 1; i < samples.Count; ++i) {
                if (samples[i].Tier == samples[i - 1].Tier) continue;
                var around = samples.Skip(Math.Max(0, i - 6)).Take(5).Concat(samples.Skip(i + 3).Take(5)).Select(s => s.VertexMotionMax).ToList();
                double jump = samples.Skip(i).Take(3).Max(s => s.VertexMotionMax);
                double reference = around.Count > 0 ? around.Max() : 0.0;
                worstJump = Math.Max(worstJump, jump);
                worstRatio = Math.Max(worstRatio, reference > 0.0 ? jump / reference : 0.0);
                changes.Add($"frame {samples[i].Frame} tier {samples[i - 1].Tier}->{samples[i].Tier} at {samples[i].Distance:F2} m (coverage {samples[i].Coverage:F3}): " +
                    $"largest vertex move {jump * 1000:F3} mm against {reference * 1000:F3} mm in the frames either side");
            }
            ctx.Log($"({(phase == 3 ? "c" : "d")}) {changes.Count} tier changes; worst {worstJump * 1000:F3} mm, {worstRatio:F2} x the frames either side");
            foreach (var line in changes) ctx.Log("    " + line);
        }
        long stale = _samples.Values.Sum(sample => (long)sample.StaleGuides);
        ctx.Check(stale == 0, $"every guide went on from its own rows of the frame before ({stale} stale)");
        var drawn = commands.Invoke("hair.stats").GetProperty("gpu_frame");
        ctx.Check(drawn.GetProperty("stale_guides_drawn").GetUInt32() == 0, "no drawn strand read stale guide rows");

        if (Environment.GetEnvironmentVariable("HAIR_TIERS_OUT") is string path && path.Length > 0) {
            var lines = new List<string> { "frame,phase,distance,coverage,level,tier,guides,sleeping,woken,sleeping_evaluated,vertex_motion_max,vertex_motion_mean,steady_motion,transition_motion,speed_max,scratch_rows,stale" };
            lines.AddRange(_samples.Values.Select(s => string.Join(",", s.Frame, s.Phase, s.Distance.ToString("F4", System.Globalization.CultureInfo.InvariantCulture),
                s.Coverage.ToString("G6", System.Globalization.CultureInfo.InvariantCulture), s.Level.ToString("F4", System.Globalization.CultureInfo.InvariantCulture),
                s.Tier, s.Guides, s.Sleeping, s.Woken, s.SleepingEvaluated,
                s.VertexMotionMax.ToString("G6", System.Globalization.CultureInfo.InvariantCulture), s.VertexMotionMean.ToString("G6", System.Globalization.CultureInfo.InvariantCulture),
                s.SteadyMotion.ToString("G6", System.Globalization.CultureInfo.InvariantCulture), s.TransitionMotion.ToString("G6", System.Globalization.CultureInfo.InvariantCulture),
                s.SpeedMax.ToString("G6", System.Globalization.CultureInfo.InvariantCulture), s.ScratchRows, s.StaleGuides)));
            System.IO.File.WriteAllLines(path, lines);
        }
        commands.Invoke("hair.sim", new { enabled = false, frame_seconds = 0.0 });
    }
}
