// Strand hair simulation under stress (docs/hair.md, "Stress baseline"): a head shaken and stopped, sustained and gusting
// wind, a drop, and a fast turn, each on a straight, a wavy and a curly groom, with every guide simulated. It measures,
// for every case, what the solver does to the hair and writes the numbers to files; it checks only that nothing broke
// (no NaN, the invariant counters 0, the hair settles in the end). Quality thresholds are not this scenario's business.
//
// The head is a sphere of radius 9 cm (the demo's sphere.glb scaled 0.18) with a neck capsule of radius 5 cm under it,
// both colliders. Each groom is 20,000 strands of shoulder length (20 to 25 cm), 80 microns wide at the root and 40 at
// the tip, on the upper half of the head, hanging under its own droop:
//   straight - 33 points a strand;
//   wavy     - 33 points, waves of 6 mm amplitude, five along the strand (a 5 cm wavelength);
//   curly    - 65 points (the builder's vertex level 6), curls of 5 mm radius, eight turns along the strand (3 cm pitch).
// The cases, timed in frames of 1/60 s (the scenario keys every motion to its frame count, and the simulation takes
// frame_seconds 1/60 a frame, so the motion is the same whatever the frame rate):
//   shake_mid  - yaw +-20 degrees at 2 Hz for 2.25 cycles, stopping at the end of a swing: peak 4.4 rad/s, 55 rad/s^2
//                (0.39 m/s and 5.0 m/s^2 at the scalp);
//   shake_hard - yaw +-40 degrees at 3 Hz the same way: peak 13.2 rad/s, 248 rad/s^2 (1.18 m/s, 22 m/s^2 at the scalp);
//   wind_steady - 6 m/s across the head for 4 s, no gusts, then still air;
//   wind_gust  - 12 m/s across the head for 4 s, gusting by +-60% at 1 Hz (4.8 to 19.2 m/s), then still air;
//   drop       - free fall from rest for 0.30 s (0.44 m, to 2.94 m/s), then stopped at a constant 58.9 m/s^2 (6 g) in
//                0.05 s, and held;
//   turn       - yaw through 180 degrees in 0.4 s on a cosine profile: peak 12.3 rad/s and 96.9 rad/s^2, and held.
// Each case starts from a reset, settles, runs its motion, and settles again. It writes:
//   <HAIR_STRESS_OUT>.json        - one row per case (metric definitions in docs/hair.md);
//   <HAIR_STRESS_OUT>_frames.csv  - every frame's metrics, by groom, case and phase.
// HAIR_STRESS_OUT defaults to hair_stress in the temporary directory. Other environment variables:
//   HAIR_SOLVER          - sent as hair.sim {solver}; the scenario fails unless the reply names that solver. Unset: the
//                          runtime's default solver, whatever it is.
//   HAIR_STRESS_FOLLOW   - 0 turns off hair.sim follow_publication (on by default: the simulation follows the scene's
//                          updates and not the frames, so the root motion is the same in every run).
//   HAIR_STRESS_GROOMS, HAIR_STRESS_CASES - comma-separated subsets.
//   HAIR_STRESS_CAPTURE  - 1: captures (settled before, mid-motion, settled after) into HAIR_CAPTURE_DIR.
//   HAIR_STRESS_EYE_DISTANCE, HAIR_STRESS_WIDTH_SCALE - for captures that read as hair: the camera's distance from the
//                          head's axis (metres, 1.4 by default) and a factor on the strands' widths (1). Neither changes
//                          what the solver does.
//   HAIR_STRESS_COST_DIR - cost mode for the statistical profiler: no cases; for each groom it holds three states
//                          (rest, shake_loop, gust_loop) in turn, writes "<groom> <state>" to ready.txt in that folder and
//                          goes on when a driver writes the same text to go.txt.
//   HAIR_PATH            - as in the other hair scenarios.
//   BasicRenderer.exe --script scenarios/hair/hair_stress.cs --script-exit --script-fixed-dt 0.0166667
// Needs a host with the hair plugin (the demo), in raster mode.

[Scenario("hair-stress", TimeoutSeconds = 7200, Description = "Simulation stress cases (shake, wind, drop, turn) on three grooms, with metrics written to files.")]
public sealed class HairStress : Scenario
{
    const double FrameSeconds = 1.0 / 60.0;
    // The head: the demo's sphere (radius 0.5) scaled to 9 cm.
    const double HeadRadius = 0.09;
    const float HeadScale = (float)(HeadRadius / 0.5);
    static readonly Vec3 HeadHome = (0, 1.6, 0);
    // Settled: the guides' mean speed stays under this for SettledSteps simulation steps.
    const double SettleSpeed = 0.003;
    const ulong SettledSteps = 30;
    const double SettleLimitSeconds = 20.0;
    // Frames measured at rest after each settle (jitter).
    const int RestWindowFrames = 60;
    // A root that began a frame further than this from the frame's previous root frame (hair.sim root_shift).
    const double RootShiftThreshold = 1e-4;

    sealed record Groom(string Name, string Style, uint Points, uint MaxVertexLevel, double WaveAmplitude, double WaveCount, uint Seed);

    static readonly Groom[] Grooms = {
        new("straight", "straight", 33, 5, 0.0, 0.0, 11),
        new("wavy", "wavy", 33, 5, 0.006, 5.0, 12),
        new("curly", "curly", 65, 6, 0.005, 8.0, 13),
    };
    const uint StrandCount = 20000;
    const double HairLength = 0.25;   // metres; each strand is shortened by up to 20%
    const double RootWidth = 80e-6;   // metres
    const double TipWidth = 40e-6;
    const double Droop = 6.0;

    // The head's pose in frame k (1-based) of a case's motion, and the air: wind in m/s with its gust share and rate.
    sealed record Pose(Vec3 Position, double YawDegrees);
    sealed record Air(double[] Wind, double GustAmplitude, double GustFrequency);
    static readonly Air StillAir = new(new[] { 0.0, 0.0, 0.0 }, 0.0, 0.7);

    sealed record Case(string Name, string Motion, int Frames, Func<int, Pose> PoseAt, Air AirDuring)
    {
        public Pose Final => PoseAt(Frames);
    }

    static Pose Home(double yaw = 0.0) => new(HeadHome, yaw);

    // Yaw A sin(2 pi f t) for 2.25 cycles, ending at the extreme of a swing (angular velocity 0, acceleration at its peak).
    static Case Shake(string name, double amplitudeDegrees, double frequency)
    {
        double end = 2.25 / frequency;
        int frames = (int)Math.Ceiling(end / FrameSeconds - 1e-9);
        double omega = 2 * Math.PI * frequency * amplitudeDegrees * Math.PI / 180.0;
        double alpha = Math.Pow(2 * Math.PI * frequency, 2) * amplitudeDegrees * Math.PI / 180.0;
        return new Case(name,
            $"yaw +-{amplitudeDegrees} deg at {frequency} Hz for 2.25 cycles, stopping at the end of a swing; peak {omega:F1} rad/s, {alpha:F0} rad/s^2 " +
            $"({omega * HeadRadius:F2} m/s, {alpha * HeadRadius:F1} m/s^2 at the scalp)",
            frames, k => Home(amplitudeDegrees * Math.Sin(2 * Math.PI * frequency * Math.Min(k * FrameSeconds, end))), StillAir);
    }

    static Case Wind(string name, double speed, double gustAmplitude, double gustFrequency, double seconds)
    {
        string gusts = gustAmplitude > 0 ? $", gusting by +-{gustAmplitude:P0} at {gustFrequency} Hz ({speed * (1 - gustAmplitude):F1} to {speed * (1 + gustAmplitude):F1} m/s)" : ", no gusts";
        return new Case(name, $"{speed} m/s across the head (+z) for {seconds} s{gusts}, then still air",
            (int)Math.Round(seconds / FrameSeconds), k => Home(), new Air(new[] { 0.0, 0.0, speed }, gustAmplitude, gustFrequency));
    }

    // Free fall from rest for fallSeconds, then a constant deceleration to rest over stopSeconds.
    static Case Drop(double fallSeconds, double stopSeconds)
    {
        const double g = 9.81;
        double speed = g * fallSeconds, fall = 0.5 * g * fallSeconds * fallSeconds;
        double deceleration = speed / stopSeconds;
        int frames = (int)Math.Round((fallSeconds + stopSeconds) / FrameSeconds);
        Vec3 At(double t)
        {
            double y;
            if (t <= fallSeconds) y = 0.5 * g * t * t;
            else {
                double s = Math.Min(t - fallSeconds, stopSeconds);
                y = fall + speed * s - 0.5 * deceleration * s * s;
            }
            return (HeadHome.X, HeadHome.Y - y, HeadHome.Z);
        }
        return new Case("drop",
            $"free fall from rest for {fallSeconds} s ({fall:F3} m, to {speed:F2} m/s), stopped at {deceleration:F1} m/s^2 ({deceleration / g:F1} g) in {stopSeconds} s, held",
            frames, k => new Pose(At(k * FrameSeconds), 0.0), StillAir);
    }

    // Yaw through `degrees` in `seconds` on a cosine profile, held.
    static Case Turn(double degrees, double seconds)
    {
        double angle = degrees * Math.PI / 180.0;
        double omega = angle * Math.PI / (2 * seconds), alpha = angle * Math.PI * Math.PI / (2 * seconds * seconds);
        return new Case("turn", $"yaw through {degrees} deg in {seconds} s on a cosine profile, held; peak {omega:F1} rad/s, {alpha:F1} rad/s^2",
            (int)Math.Round(seconds / FrameSeconds),
            k => Home(degrees * 0.5 * (1 - Math.Cos(Math.PI * Math.Min(k * FrameSeconds / seconds, 1.0)))), StillAir);
    }

    static readonly Case[] Cases = {
        Shake("shake_mid", 20.0, 2.0),
        Shake("shake_hard", 40.0, 3.0),
        Wind("wind_steady", 6.0, 0.0, 0.7, 4.0),
        Wind("wind_gust", 12.0, 0.6, 1.0, 4.0),
        Drop(0.30, 0.05),
        Turn(180.0, 0.4),
    };

    // One frame's metrics (hair.sim). NaN where the reply has null (a NaN on the GPU) or nothing.
    sealed record Row(ulong Frame, ulong Steps, uint Guides, uint ResetGuides, double StretchMax, double StretchMean, uint Stretched,
        double SpeedMax, double SpeedMean, double Deviation, double ColliderDistance, double StrandColliderDistance, uint StrandInside,
        double SteadyMotion, double RootShift, uint StaleGuides, bool InView, bool Starved);

    static double Number(System.Text.Json.JsonElement row, string name) =>
        row.TryGetProperty(name, out var value) && value.ValueKind == System.Text.Json.JsonValueKind.Number ? value.GetDouble() : double.NaN;

    static bool Finite(double value) => !double.IsNaN(value) && !double.IsInfinity(value);

    readonly SortedDictionary<ulong, Row> _rows = new();
    ulong _gpuFrameSeen;
    long _staleGuidesDrawn, _unseenStrandsDrawn, _gpuFramesRead;
    int _collectCalls;

    void Collect(ScenarioContext ctx)
    {
        var sim = ctx.Commands.Invoke("hair.sim");
        ulong stepsNow = sim.GetProperty("steps").GetUInt64();
        foreach (var row in sim.GetProperty("metrics").EnumerateArray()) {
            if (row.GetProperty("guides").GetUInt32() == 0) continue; // not simulated in that frame
            // A reset zeroes the step count: frames from before it, read back after it, count more steps than there are.
            if (row.GetProperty("steps").GetUInt64() > stepsNow) continue;
            var sample = new Row(row.GetProperty("frame").GetUInt64(), row.GetProperty("steps").GetUInt64(), row.GetProperty("guides").GetUInt32(),
                row.GetProperty("reset_guides").GetUInt32(), Number(row, "stretch_max"), Number(row, "stretch_mean"),
                row.GetProperty("stretched_guides").GetUInt32(), Number(row, "speed_max"), Number(row, "speed_mean"), Number(row, "deviation_mean"),
                Number(row, "collider_distance"), Number(row, "strand_collider_distance"),
                row.TryGetProperty("strand_inside_vertices", out var inside) ? inside.GetUInt32() : 0u,
                Number(row, "steady_motion"), Number(row, "root_shift"), row.GetProperty("stale_guides").GetUInt32(),
                row.GetProperty("in_view").GetBoolean(), row.GetProperty("starved").GetBoolean());
            _rows[sample.Frame] = sample;
        }
        // The GPU's own invariant counters, from the last 32 frames read back.
        if (++_collectCalls % 16 == 0) {
            foreach (var frame in ctx.Commands.Invoke("hair.stats").GetProperty("gpu_history").EnumerateArray()) {
                ulong number = frame.GetProperty("frame").GetUInt64();
                if (number <= _gpuFrameSeen) continue;
                _gpuFrameSeen = number;
                ++_gpuFramesRead;
                _staleGuidesDrawn += frame.GetProperty("stale_guides_drawn").GetUInt32();
                _unseenStrandsDrawn += frame.GetProperty("unseen_strands_drawn").GetUInt32();
            }
        }
    }

    async Task Step(ScenarioContext ctx, int frames = 1)
    {
        for (int frame = 0; frame < frames; ++frame) {
            await ctx.NextFrame();
            Collect(ctx);
        }
    }

    // The simulation steps taken so far (hair.sim's own count: the frame the reply is about, not the lagging metrics).
    static ulong StepsNow(ScenarioContext ctx) => ctx.Commands.Invoke("hair.sim").GetProperty("steps").GetUInt64();

    List<Row> Between(ulong afterSteps, ulong uptoSteps = ulong.MaxValue) =>
        _rows.Values.Where(row => row.Steps > afterSteps && row.Steps <= uptoSteps).ToList();

    // Runs until the frames read back since `afterSteps` end with a run under SettleSpeed that covers SettledSteps
    // steps; returns the step the run began at, or null if it did not settle in `limitSeconds` of frames.
    async Task<ulong?> Settle(ScenarioContext ctx, ulong afterSteps, double limitSeconds)
    {
        int limitFrames = (int)(limitSeconds / FrameSeconds);
        for (int frame = 0; frame < limitFrames; ++frame) {
            await Step(ctx);
            var rows = Between(afterSteps);
            int run = 0;
            for (int i = rows.Count - 1; i >= 0 && rows[i].SpeedMean < SettleSpeed; --i) ++run;
            if (run < 4) continue;
            var first = rows[rows.Count - run];
            if (rows[^1].Steps + 1 >= first.Steps + SettledSteps) return first.Steps;
        }
        return null;
    }

    static string CaptureFolder()
    {
        string folder = Environment.GetEnvironmentVariable("HAIR_CAPTURE_DIR") ?? System.IO.Path.Combine(System.IO.Path.GetTempPath(), "hair_captures");
        System.IO.Directory.CreateDirectory(folder);
        return folder.Replace('\\', '/');
    }

    static bool CapturePending(ScenarioContext ctx) =>
        ctx.Commands.Invoke("hair.stats").GetProperty("capture").GetProperty("state").GetString() == "pending";

    // Asks for a capture if none is pending (a capture takes a few frames; the scene does not wait for it).
    void Capture(ScenarioContext ctx, string name)
    {
        if (CapturePending(ctx)) return;
        ctx.Commands.Invoke("hair.capture", new { path = CaptureFolder() + "/" + name + ".bmp" });
    }

    async Task WaitForCapture(ScenarioContext ctx)
    {
        for (int frame = 0; frame < 600 && CapturePending(ctx); ++frame) await Step(ctx);
    }

    // The guide state of the instance as a frame leaves it (hair.dump guide_points), as (position, rigid) pairs. The
    // file is read and deleted at once.
    async Task<(Vec3 Position, Vec3 Rigid)[]?> DumpGuides(ScenarioContext ctx, string path)
    {
        var instance = ctx.Commands.Invoke("hair.stats").GetProperty("instance_list")[0];
        long rowBase = instance.GetProperty("guide_row_base").GetInt64();
        uint rowCount = instance.GetProperty("guide_rows").GetUInt32();
        if (rowBase < 0 || rowCount == 0) return null;
        uint written = ctx.Commands.Invoke("hair.stats").GetProperty("dumps").GetProperty("written").GetUInt32();
        ctx.Commands.Invoke("hair.dump", new { buffer = "guide_points", path, rows = (uint)rowBase + rowCount });
        for (int frame = 0; frame < 600; ++frame) {
            await Step(ctx);
            var dumps = ctx.Commands.Invoke("hair.stats").GetProperty("dumps");
            if (dumps.GetProperty("written").GetUInt32() > written || dumps.GetProperty("failed").GetUInt32() > 0) break;
        }
        if (!System.IO.File.Exists(path)) return null;
        byte[] bytes = System.IO.File.ReadAllBytes(path);
        System.IO.File.Delete(path);
        const int Stride = 80; // HairGuidePoint: position at 0, rigid at 48
        var result = new (Vec3, Vec3)[rowCount];
        for (long row = 0; row < rowCount; ++row) {
            int offset = 8 + (int)((rowBase + row) * Stride);
            if (offset + Stride > bytes.Length) return null;
            Vec3 Read(int at) => (BitConverter.ToSingle(bytes, at), BitConverter.ToSingle(bytes, at + 4), BitConverter.ToSingle(bytes, at + 8));
            result[row] = (Read(offset), Read(offset + 48));
        }
        return result;
    }

    // How far each guide point's offset from its rigid pose (the groomed shape where the head is) moved between two
    // settled states, with the head's turn between them taken out: the change of style a case left. Mean and largest
    // over the guide points, metres, and how well the head's turn explains the rigid poses (should be ~1e-6 m).
    static (double Mean, double Max, double RigidError) StyleChange((Vec3 Position, Vec3 Rigid)[] before, (Vec3 Position, Vec3 Rigid)[] after,
        Vec3 headBefore, Vec3 headAfter, double yawDegrees)
    {
        // The rigid poses say which way the rotation goes: try both.
        Quat turn = Quat.AxisAngle((0, 1, 0), yawDegrees);
        double bestError = double.MaxValue;
        Quat best = turn;
        foreach (var candidate in new[] { turn, turn.Inverse }) {
            double error = 0.0;
            for (int i = 0; i < before.Length; ++i) {
                error = Math.Max(error, Vec3.Distance(candidate * (before[i].Rigid - headBefore), after[i].Rigid - headAfter));
            }
            if (error < bestError) { bestError = error; best = candidate; }
        }
        double sum = 0.0, max = 0.0;
        int counted = 0;
        for (int i = 0; i < before.Length; ++i) {
            Vec3 offsetBefore = before[i].Position - before[i].Rigid, offsetAfter = after[i].Position - after[i].Rigid;
            if (offsetBefore.LengthSquared == 0 && offsetAfter.LengthSquared == 0) continue; // a kinematic point
            double change = Vec3.Distance(best * offsetBefore, offsetAfter);
            sum += change;
            max = Math.Max(max, change);
            ++counted;
        }
        return (counted > 0 ? sum / counted : 0.0, max, bestError);
    }

    static double Max(IEnumerable<double> values, double empty = double.NaN)
    {
        var list = values.ToList();
        return list.Count == 0 ? empty : list.Any(v => double.IsNaN(v)) ? double.NaN : list.Max();
    }

    static double Min(IEnumerable<double> values, double empty = double.NaN)
    {
        var list = values.Where(v => !double.IsNaN(v)).ToList();
        return list.Count == 0 ? empty : list.Min();
    }

    static double Mean(IEnumerable<double> values, double empty = double.NaN)
    {
        var list = values.ToList();
        return list.Count == 0 ? empty : list.Average();
    }

    static object? Json(double value) => Finite(value) ? Math.Round(value, 9) : null;

    // Rest: the window of frames after a settle. Jitter: mean and largest point speed, and the largest motion of a guide in
    // a frame relative to its root (steady_motion).
    static Dictionary<string, object?> RestMetrics(List<Row> rows) => new() {
        ["frames"] = rows.Count,
        ["deviation_mean_m"] = Json(Mean(rows.Select(r => r.Deviation))),
        ["speed_mean_mps"] = Json(Mean(rows.Select(r => r.SpeedMean))),
        ["speed_max_mps"] = Json(Max(rows.Select(r => r.SpeedMax))),
        ["steady_motion_max_m"] = Json(Max(rows.Select(r => r.SteadyMotion))),
        ["stretch_max"] = Json(Max(rows.Select(r => r.StretchMax))),
        ["guide_clearance_min_m"] = Json(Min(rows.Select(r => r.ColliderDistance))),
        ["strand_clearance_min_m"] = Json(Min(rows.Select(r => r.StrandColliderDistance))),
        ["strand_inside_vertices_max"] = rows.Count == 0 ? null : rows.Max(r => r.StrandInside),
    };

    readonly List<Dictionary<string, object?>> _results = new();
    readonly System.Text.StringBuilder _csv = new("groom,case,phase,frame,steps,guides,reset_guides,stretch_max,stretch_mean,stretched_guides,speed_max,speed_mean," +
        "deviation_mean,collider_distance,strand_collider_distance,strand_inside_vertices,steady_motion,root_shift\n");

    void AddCsv(string groom, string name, string phase, IEnumerable<Row> rows)
    {
        static string F(double v) => Finite(v) ? v.ToString("G7", System.Globalization.CultureInfo.InvariantCulture) : "";
        foreach (var r in rows) {
            _csv.Append($"{groom},{name},{phase},{r.Frame},{r.Steps},{r.Guides},{r.ResetGuides},{F(r.StretchMax)},{F(r.StretchMean)},{r.Stretched},{F(r.SpeedMax)}," +
                $"{F(r.SpeedMean)},{F(r.Deviation)},{F(r.ColliderDistance)},{F(r.StrandColliderDistance)},{r.StrandInside},{F(r.SteadyMotion)},{F(r.RootShift)}\n");
        }
    }

    string _outBase = "";
    Dictionary<string, object?> _run = new();

    void WriteResults()
    {
        var document = new Dictionary<string, object?>(_run) { ["cases"] = _results };
        System.IO.File.WriteAllText(_outBase + ".json",
            System.Text.Json.JsonSerializer.Serialize(document, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
        System.IO.File.WriteAllText(_outBase + "_frames.csv", _csv.ToString());
    }

    Model? _head;

    void SetPose(Pose pose)
    {
        _head!.Position = pose.Position;
        _head.Rotation = Quat.AxisAngle((0, 1, 0), pose.YawDegrees);
    }

    static void SetAir(ScenarioContext ctx, Air air) =>
        ctx.Commands.Invoke("hair.sim", new { wind = air.Wind, gust_amplitude = air.GustAmplitude, gust_frequency = air.GustFrequency });

    async Task<uint> LoadGroom(ScenarioContext ctx, Groom groom)
    {
        var commands = ctx.Commands;
        commands.Invoke("hair.clear");
        // The groom's rest space is the head's mesh space (the 0.5 sphere), so lengths are given over the head's scale.
        double s = HeadScale / (double.TryParse(Environment.GetEnvironmentVariable("HAIR_STRESS_WIDTH_SCALE"),
            System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var widthScale) ? widthScale : 1.0);
        double lengthScale = HeadScale;
        uint asset = commands.Invoke("hair.load", new {
            procedural = new { style = groom.Style, strands = StrandCount, seed = groom.Seed, radius = 0.5, length = HairLength / lengthScale, droop = Droop,
                wave_amplitude = groom.WaveAmplitude / lengthScale, wave_count = groom.WaveCount, root_width = RootWidth / s, tip_width = TipWidth / s,
                points = groom.Points },
            max_vertex_level = groom.MaxVertexLevel,
        }).GetProperty("asset").GetUInt32();
        uint instance = commands.Invoke("hair.attach", new { asset, entity = "stress-head", color = new[] { 0.10, 0.06, 0.03 } })
            .GetProperty("instance").GetUInt32();
        // The head sphere, and a neck under it (radius 5 cm, from 8 to 29 cm below the head's centre), in mesh space.
        commands.Invoke("hair.colliders", new {
            instance,
            colliders = new object[] {
                new { center = new[] { 0.0, 0.0, 0.0 }, radius = 0.5 },
                new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = 0.28 },
            },
        });
        await ctx.WaitUntilStable();
        await ctx.Frames(10);
        return instance;
    }

    public override async Task Run(ScenarioContext ctx)
    {
        ctx.Settings["enablePathTracing"] = false;
        var commands = ctx.Commands;
        _outBase = (Environment.GetEnvironmentVariable("HAIR_STRESS_OUT") ?? System.IO.Path.Combine(System.IO.Path.GetTempPath(), "hair_stress")).Replace('\\', '/');
        string? solver = Environment.GetEnvironmentVariable("HAIR_SOLVER");
        if (string.IsNullOrWhiteSpace(solver)) solver = null;
        bool follow = Environment.GetEnvironmentVariable("HAIR_STRESS_FOLLOW") != "0";
        bool captures = Environment.GetEnvironmentVariable("HAIR_STRESS_CAPTURE") == "1";
        string? costDir = Environment.GetEnvironmentVariable("HAIR_STRESS_COST_DIR");
        var groomFilter = (Environment.GetEnvironmentVariable("HAIR_STRESS_GROOMS") ?? "").Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var caseFilter = (Environment.GetEnvironmentVariable("HAIR_STRESS_CASES") ?? "").Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var grooms = Grooms.Where(g => groomFilter.Length == 0 || groomFilter.Contains(g.Name)).ToList();
        var cases = Cases.Where(c => caseFilter.Length == 0 || caseFilter.Contains(c.Name)).ToList();
        ctx.Require(grooms.Count > 0 && (cases.Count > 0 || costDir != null), "the groom and case filters leave something to run");

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.6, -0.7, -0.4), intensity: 4f);
        _head = scene.Instantiate("../assets/sphere.glb", position: HeadHome, name: "stress-head").Scaled(HeadScale);
        var floor = scene.Instantiate("../assets/plane.glb", position: (0, 0, 0), name: "stress-floor");
        await Task.WhenAll(_head.WhenReady(), floor.WhenReady());
        // From the side: the wind blows across the view, the drop stays inside it (the view is 1.3 m tall at the head).
        double eyeDistance = double.TryParse(Environment.GetEnvironmentVariable("HAIR_STRESS_EYE_DISTANCE"), System.Globalization.NumberStyles.Float,
            System.Globalization.CultureInfo.InvariantCulture, out var eye) ? eye : 1.4;
        ctx.Camera.Fov(50).LookAt(eye: (eyeDistance, 1.45, 0.0), target: (0, 1.45, 0));

        commands.Invoke("hair.clear");
        commands.Invoke("hair.lod", new { error_pixels = 1.0, max_width_scale = 8.0, min_detail = 0.02, force_detail = 0.0, segment_pixels = 4.0, freeze = false });
        if (Environment.GetEnvironmentVariable("HAIR_PATH") is string path) commands.Invoke("hair.render", new { path });
        commands.Invoke("hair.debug", new { view = "off" });
        // Every control, so an earlier session's values do not carry over; every guide simulated (lod_force_level 8): the
        // scenario is about the solver.
        var controls = commands.Invoke("hair.sim", new {
            enabled = false, gravity = new[] { 0.0, -9.81, 0.0 }, damping = 3.0, stretch_compliance = 0.0, bend_compliance = 1e-5, shape_compliance = 0.01,
            step_seconds = FrameSeconds, substeps = 4, max_steps = 4, wind = new[] { 0.0, 0.0, 0.0 }, gust_amplitude = 0.5, gust_frequency = 0.7,
            friction = 0.3, collision_margin = 0.002, teleport_distance = 1.0, frame_seconds = FrameSeconds, follow_publication = follow,
            lod_full_coverage = 1.0, lod_level0_coverage = 0.125, lod_off_coverage = 0.03, lod_rate = 2.0, lod_force_level = 8.0, lod_point_budget = 0,
            promote_seconds = 0.25, demote_seconds = 0.25,
        });
        ctx.Require(controls.TryGetProperty("follow_publication", out var followReply) && followReply.GetBoolean() == follow,
            $"hair.sim takes follow_publication ({follow})");
        if (solver != null) {
            var reply = commands.Invoke("hair.sim", new { solver });
            ctx.Require(reply.TryGetProperty("solver", out var named) && named.GetString() == solver, $"hair.sim takes solver \"{solver}\" (reply: {reply})");
        }
        string solverName = commands.Invoke("hair.sim").TryGetProperty("solver", out var current) ? current.GetString() ?? "default" : "default";
        ctx.Log($"stress: solver {solverName}, follow_publication {follow}, out {_outBase}");
        _run = new() {
            ["scenario"] = "hair-stress", ["solver"] = solverName, ["follow_publication"] = follow,
            ["controls"] = System.Text.Json.JsonSerializer.Deserialize<object>(commands.Invoke("hair.sim").ToString()),
            ["head"] = new Dictionary<string, object?> { ["radius_m"] = HeadRadius, ["neck_radius_m"] = 0.28 * HeadScale, ["neck_from_m"] = -0.45 * HeadScale, ["neck_to_m"] = -1.6 * HeadScale },
            ["grooms"] = grooms.Select(g => new Dictionary<string, object?> {
                ["name"] = g.Name, ["strands"] = StrandCount, ["points"] = g.Points, ["length_m"] = HairLength, ["length_variation"] = 0.2, ["root_width_m"] = RootWidth,
                ["tip_width_m"] = TipWidth, ["wave_amplitude_m"] = g.WaveAmplitude, ["wave_count"] = g.WaveCount, ["droop"] = Droop }).ToList(),
        };

        if (costDir != null) {
            await CostMode(ctx, grooms, costDir);
            return;
        }

        commands.Invoke("hair.stats", new { continuous = true });
        int failedSettles = 0, nanCases = 0;
        long staleGuides = 0, starvedRows = 0, outOfViewRows = 0;
        foreach (var groom in grooms) {
            await LoadGroom(ctx, groom);
            var loaded = commands.Invoke("hair.stats");
            ctx.Log($"stress: {groom.Name}: {loaded.GetProperty("strands")} strands, {loaded.GetProperty("instance_list")[0].GetProperty("guide_rows")} guide points");
            commands.Invoke("hair.sim", new { enabled = true });
            await Step(ctx, 4);
            foreach (var stress in cases) {
                // Home, still air, from the rigid pose.
                SetPose(Home());
                SetAir(ctx, StillAir);
                await Step(ctx, 10);
                commands.Invoke("hair.sim", new { reset = true });
                _rows.Clear();
                ulong resetSteps = StepsNow(ctx);
                await Step(ctx, 4);
                ulong? preSettled = await Settle(ctx, resetSteps, SettleLimitSeconds);
                ulong preStart = StepsNow(ctx);
                await Step(ctx, RestWindowFrames);
                var preRows = Between(preStart);
                if (captures) { Capture(ctx, $"stress_{groom.Name}_{stress.Name}_0_before"); await WaitForCapture(ctx); }
                var before = await DumpGuides(ctx, _outBase + "_dump.bin");
                Vec3 headBefore = HeadHome;

                // The motion.
                var sim0 = commands.Invoke("hair.sim");
                long repeats0 = sim0.GetProperty("publication_repeats").GetInt64(), skips0 = sim0.GetProperty("publication_skips").GetInt64();
                ulong motionStart = StepsNow(ctx);
                SetAir(ctx, stress.AirDuring);
                for (int k = 1; k <= stress.Frames; ++k) {
                    SetPose(stress.PoseAt(k));
                    await Step(ctx);
                    if (captures && k == stress.Frames / 2) Capture(ctx, $"stress_{groom.Name}_{stress.Name}_1_motion");
                }
                SetAir(ctx, StillAir);
                ulong motionEnd = StepsNow(ctx);
                ulong? postSettled = await Settle(ctx, motionEnd, SettleLimitSeconds);
                ulong postStart = StepsNow(ctx);
                await Step(ctx, RestWindowFrames);
                var postRows = Between(postStart);
                var sim1 = commands.Invoke("hair.sim");
                if (captures) { await WaitForCapture(ctx); Capture(ctx, $"stress_{groom.Name}_{stress.Name}_2_after"); await WaitForCapture(ctx); }
                var after = await DumpGuides(ctx, _outBase + "_dump.bin");

                // Measured from the first step of the motion to the step the hair was settled at (or the end of the
                // post-motion wait when it never settled).
                var motionRows = Between(motionStart, motionEnd);
                var stressRows = Between(motionStart, postSettled ?? postStart);
                var allRows = Between(resetSteps);
                bool nan = allRows.Any(r => !Finite(r.StretchMax) || !Finite(r.SpeedMean) || !Finite(r.SpeedMax) || !Finite(r.Deviation) || r.SpeedMax > 100.0);
                if (nan) ++nanCases;
                if (postSettled == null) ++failedSettles;
                staleGuides += allRows.Sum(r => (long)r.StaleGuides);
                starvedRows += allRows.Count(r => r.Starved);
                outOfViewRows += allRows.Count(r => !r.InView);
                var style = before != null && after != null && before.Length == after.Length
                    ? StyleChange(before, after, headBefore, stress.Final.Position, stress.Final.YawDegrees) : (double.NaN, double.NaN, double.NaN);
                double settleSeconds = postSettled.HasValue ? (postSettled.Value - motionEnd) * FrameSeconds : double.NaN;
                var result = new Dictionary<string, object?> {
                    ["groom"] = groom.Name, ["case"] = stress.Name, ["motion"] = stress.Motion, ["motion_frames"] = stress.Frames,
                    ["guides"] = motionRows.Count > 0 ? motionRows[0].Guides : 0u,
                    ["settled_before"] = preSettled.HasValue, ["settled_after"] = postSettled.HasValue,
                    ["settle_seconds"] = Json(settleSeconds),
                    ["stretch_max"] = Json(Max(stressRows.Select(r => r.StretchMax))),
                    ["stretch_mean_peak"] = Json(Max(stressRows.Select(r => r.StretchMean))),
                    ["stretch_mean_motion"] = Json(Mean(motionRows.Select(r => r.StretchMean))),
                    ["stretched_guides_peak"] = stressRows.Count == 0 ? null : stressRows.Max(r => r.Stretched),
                    ["stretched_frames"] = stressRows.Count(r => r.Stretched > 0),
                    ["speed_mean_peak_mps"] = Json(Max(stressRows.Select(r => r.SpeedMean))),
                    ["speed_max_peak_mps"] = Json(Max(stressRows.Select(r => r.SpeedMax))),
                    ["deviation_peak_m"] = Json(Max(stressRows.Select(r => r.Deviation))),
                    ["guide_clearance_min_m"] = Json(Min(stressRows.Select(r => r.ColliderDistance))),
                    ["strand_clearance_min_m"] = Json(Min(stressRows.Select(r => r.StrandColliderDistance))),
                    ["strand_inside_vertices_peak"] = stressRows.Count == 0 ? null : stressRows.Max(r => r.StrandInside),
                    ["strand_inside_frames"] = stressRows.Count(r => r.StrandInside > 0),
                    ["style_change_mean_m"] = Json(style.Item1), ["style_change_max_m"] = Json(style.Item2), ["style_rigid_error_m"] = Json(style.Item3),
                    ["reset_guides_in_motion"] = stressRows.Sum(r => (long)r.ResetGuides),
                    ["root_shift_frames"] = stressRows.Count(r => r.RootShift > RootShiftThreshold),
                    ["root_shift_max_m"] = Json(Max(stressRows.Select(r => r.RootShift), 0.0)),
                    ["publication_repeats"] = sim1.GetProperty("publication_repeats").GetInt64() - repeats0,
                    ["publication_skips"] = sim1.GetProperty("publication_skips").GetInt64() - skips0,
                    ["nan"] = nan,
                    ["before"] = RestMetrics(preRows), ["after"] = RestMetrics(postRows),
                };
                result["style_loss_m"] = ((Dictionary<string, object?>)result["after"]!)["deviation_mean_m"];
                _results.Add(result);
                AddCsv(groom.Name, stress.Name, "settle", Between(resetSteps, motionStart));
                AddCsv(groom.Name, stress.Name, "motion", motionRows);
                AddCsv(groom.Name, stress.Name, "after", Between(motionEnd));
                WriteResults();
                ctx.Log($"stress: {groom.Name} {stress.Name}: settled {(postSettled.HasValue ? $"{settleSeconds:F2} s" : "never")} after; " +
                    $"stretch max {Max(stressRows.Select(r => r.StretchMax)):P2}, style loss {Mean(postRows.Select(r => r.Deviation)) * 1000:F2} mm " +
                    $"(before {Mean(preRows.Select(r => r.Deviation)) * 1000:F2} mm), style change {style.Item1 * 1000:F2} mm (max {style.Item2 * 1000:F1} mm), " +
                    $"strand clearance {Min(stressRows.Select(r => r.StrandColliderDistance)) * 1000:F2} mm, " +
                    $"root jumps {result["root_shift_frames"]}, publication repeats {result["publication_repeats"]} skips {result["publication_skips"]}");
                ctx.Check(!nan, $"{groom.Name} {stress.Name}: every metric stays finite and no point is lost");
                ctx.Check(postSettled.HasValue, $"{groom.Name} {stress.Name}: the hair settles within {SettleLimitSeconds} s after the motion");
                _rows.Clear();
            }
            commands.Invoke("hair.sim", new { enabled = false });
            await Step(ctx, 4);
        }
        // The invariants, over every case.
        await Step(ctx, 40);
        var status = commands.Invoke("hair.sim");
        _run["invariants"] = new Dictionary<string, object?> {
            ["stale_guides"] = staleGuides, ["starved_rows"] = starvedRows, ["out_of_view_rows"] = outOfViewRows,
            ["stale_guides_drawn"] = _staleGuidesDrawn, ["unseen_strands_drawn"] = _unseenStrandsDrawn, ["gpu_frames_read"] = _gpuFramesRead,
            ["capped_frames"] = status.GetProperty("capped_frames").GetUInt64(),
        };
        _run["fixed_step"] = Math.Abs(ctx.DeltaTime - FrameSeconds) < 1e-5;
        WriteResults();
        ctx.Check(staleGuides == 0 && starvedRows == 0, $"every guide went on from its own rows and no groom went without rows ({staleGuides} stale, {starvedRows} starved rows)");
        ctx.Check(_staleGuidesDrawn == 0 && _unseenStrandsDrawn == 0 && _gpuFramesRead > 0,
            $"no drawn strand read stale guide rows or belonged to an unsimulated groom ({_staleGuidesDrawn}, {_unseenStrandsDrawn} over {_gpuFramesRead} frames)");
        ctx.Check(status.GetProperty("capped_frames").GetUInt64() == 0, "no frame hit the step cap");
        ctx.Log($"stress: {_results.Count} cases, {failedSettles} did not settle, {nanCases} with NaN; {outOfViewRows} metric rows out of view; results in {_outBase}.json");
        commands.Invoke("hair.stats", new { continuous = false });
        commands.Invoke("hair.sim", new { enabled = false, lod_force_level = -1.0, frame_seconds = 0.0, follow_publication = false });
    }

    // Cost mode: each groom held in three states for a driver that profiles them (stress_cost.py in the step's tools).
    async Task CostMode(ScenarioContext ctx, List<Groom> grooms, string folder)
    {
        System.IO.Directory.CreateDirectory(folder);
        string ready = System.IO.Path.Combine(folder, "ready.txt"), go = System.IO.Path.Combine(folder, "go.txt");
        var gust = Cases.First(c => c.Name == "wind_gust");
        // shake_hard's sine without its stop: 3 Hz, 20 frames a cycle.
        double shakeAmplitude = 40.0, shakeFrequency = 3.0;
        foreach (var groom in grooms) {
            await LoadGroom(ctx, groom);
            SetPose(Home());
            ctx.Commands.Invoke("hair.sim", new { enabled = true, reset = true });
            await ctx.Frames(180);
            foreach (string state in new[] { "rest", "shake_loop", "gust_loop" }) {
                SetAir(ctx, state == "gust_loop" ? gust.AirDuring : StillAir);
                string token = $"{groom.Name} {state}";
                System.IO.File.WriteAllText(ready, token);
                ctx.Log($"stress-cost: ready {token}");
                for (long frame = 1; ; ++frame) {
                    if (state == "shake_loop") SetPose(Home(shakeAmplitude * Math.Sin(2 * Math.PI * shakeFrequency * frame * FrameSeconds)));
                    await ctx.NextFrame();
                    try {
                        if (System.IO.File.Exists(go) && System.IO.File.ReadAllText(go).Trim() == token) break;
                    } catch (System.IO.IOException) { }
                }
                SetPose(Home());
                SetAir(ctx, StillAir);
                await ctx.Frames(60);
            }
            ctx.Commands.Invoke("hair.sim", new { enabled = false });
        }
        System.IO.File.WriteAllText(ready, "done");
        ctx.Log("stress-cost: done");
        ctx.Commands.Invoke("hair.sim", new { lod_force_level = -1.0, frame_seconds = 0.0, follow_publication = false });
    }
}
