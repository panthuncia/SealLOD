// Step S7: ties, pins and bundles on the GPU (docs/hair.md, "Ties, bundles and braids (S7)"). One rigged procedural groom
// on hair_stress.cs's head (a 9 cm sphere and a neck capsule), every guide simulated with the rod solver, through:
//   rest     - 1.5 s from the groomed shape: the ties carry the hair past them (tie_load_share, transform ties);
//   shake    - hair_stress.cs's shake_hard (yaw +-40 deg at 3 Hz, 2.25 cycles), then 1.5 s still: containment;
//   turn     - yaw through 90 deg in 0.5 s, held 1.5 s;
//   light, heavy - (sliding ties, after rest) the tail pulled along the ring's axis by its weight's worth for 1 s, then six
//              times it for 1 s: the tie holds under the one and slides under the other;
//   release  - hair.tie releases the ties, the shape pull is turned off, and the hair falls free for 2 s.
// HAIR_TIES_GROOM: ponytail (a locked tie on the head, the hair before it pinned), ponytail_free (a free tie, no pins),
// ponytail_slide (a sliding tie) or braid (three bundles with free ties along them). Per-frame metrics go to
// <HAIR_TIES_OUT>_frames.csv, one row a phase to <HAIR_TIES_OUT>.json; HAIR_TIES_CAPTURE=1 captures each phase. HAIR_TIES_SOLVER=fast
// (steps S17c, S17g) loads the groom on the fast solver (hair.load {solver}) and checks that it simulated every frame (every rig since
// S17g); the fast solver's strain is the frame end's.
//   BasicRenderer.exe --script scenarios/hair/hair_ties.cs --script-exit --script-fixed-dt 0.0166667

[Scenario("hair-ties", TimeoutSeconds = 1800, Description = "Ties, pins and bundles: rest, shake, turn, a heavier pull and a release on a rigged groom.")]
public sealed class HairTies : Scenario
{
    const double FrameSeconds = 1.0 / 60.0;
    const double HeadRadius = 0.09;
    const float HeadScale = (float)(HeadRadius / 0.5);
    static readonly Vec3 HeadHome = (0, 1.6, 0);

    Model? _head;
    readonly System.Text.StringBuilder _csv = new("phase,frame,guides,speed_max,stretch_max,substep_strain_max,tie_containment,tie_load_share,tie_slide,nonfinite_resets,stale_guides,strand_inside_strands,deviation_mean\n");
    readonly List<Dictionary<string, object?>> _phases = new();
    string _capturePrefix = "";
    static readonly string? Solver = Environment.GetEnvironmentVariable("HAIR_TIES_SOLVER") is string solver && solver != "" ? solver : null;

    static double Number(System.Text.Json.JsonElement row, string name) =>
        row.TryGetProperty(name, out var value) && value.ValueKind == System.Text.Json.JsonValueKind.Number ? value.GetDouble() : double.NaN;

    sealed class PhaseStats
    {
        public double SpeedMax, SpeedEnd, StrainMax, Containment, LoadShare = double.NaN, SlideMax, SlideEnd, Deviation;
        public long Nonfinite, Stale, OtherSolver;
        public int Frames;
        public bool Nan;
    }

    async Task<PhaseStats> Run(ScenarioContext ctx, string phase, int frames, Func<int, double> yaw)
    {
        var stats = new PhaseStats();
        ulong seen = 0;
        for (int k = 1; k <= frames; ++k) {
            _head!.Rotation = Quat.AxisAngle((0, 1, 0), yaw(k));
            await ctx.NextFrame();
            var sim = ctx.Commands.Invoke("hair.sim");
            foreach (var row in sim.GetProperty("metrics").EnumerateArray()) {
                if (row.GetProperty("guides").GetUInt32() == 0) continue;
                ulong frame = row.GetProperty("frame").GetUInt64();
                if (frame <= seen) continue;
                seen = frame;
                double speed = Number(row, "speed_max"), strain = Math.Max(Number(row, "substep_strain_max"), Number(row, "stretch_max")), containment = Number(row, "tie_containment");
                if (Solver != null && !(row.TryGetProperty("solver", out var solverName) && solverName.GetString() == Solver)) ++stats.OtherSolver;
                double load = Number(row, "tie_load_share"), slide = Number(row, "tie_slide"), deviation = Number(row, "deviation_mean");
                stats.Nan |= double.IsNaN(speed) || double.IsNaN(strain);
                stats.SpeedMax = Math.Max(stats.SpeedMax, speed);
                stats.SpeedEnd = speed;
                stats.StrainMax = Math.Max(stats.StrainMax, strain);
                stats.Containment = Math.Max(stats.Containment, containment);
                stats.LoadShare = load;
                stats.SlideMax = Math.Max(stats.SlideMax, slide);
                stats.SlideEnd = slide;
                stats.Deviation = deviation;
                stats.Nonfinite += row.TryGetProperty("nonfinite_resets", out var nf) ? nf.GetUInt32() : 0;
                stats.Stale += row.GetProperty("stale_guides").GetUInt32();
                ++stats.Frames;
                _csv.Append(System.FormattableString.Invariant(
                    $"{phase},{frame},{row.GetProperty("guides").GetUInt32()},{speed},{Number(row, "stretch_max")},{strain},{containment},{load},{slide},{(row.TryGetProperty("nonfinite_resets", out var n2) ? n2.GetUInt32() : 0)},{row.GetProperty("stale_guides").GetUInt32()},{(row.TryGetProperty("strand_inside_strands", out var si) ? si.GetUInt32() : 0)},{deviation}\n"));
            }
            if (Environment.GetEnvironmentVariable("HAIR_TIES_CAPTURE") == "1" && (k == frames / 2 || k == frames)) {
                ctx.Commands.Invoke("hair.capture", new { path = _capturePrefix + phase + (k == frames ? "_end" : "_mid") + ".bmp" });
                for (int wait = 0; wait < 600 && ctx.Commands.Invoke("hair.stats").GetProperty("capture").GetProperty("state").GetString() == "pending"; ++wait) {
                    await ctx.NextFrame();
                }
            }
        }
        _phases.Add(new Dictionary<string, object?> {
            ["phase"] = phase, ["frames"] = stats.Frames, ["speed_max"] = stats.SpeedMax, ["speed_end"] = stats.SpeedEnd, ["substep_strain_max"] = stats.StrainMax,
            ["tie_containment"] = stats.Containment, ["tie_load_share"] = stats.LoadShare, ["tie_slide_max"] = stats.SlideMax, ["tie_slide_end"] = stats.SlideEnd,
            ["deviation_mean"] = stats.Deviation, ["nonfinite_resets"] = stats.Nonfinite, ["stale_guides"] = stats.Stale, ["nan"] = stats.Nan,
        });
        ctx.Log(System.FormattableString.Invariant(
            $"ties: {phase}: speed max {stats.SpeedMax:F3} end {stats.SpeedEnd:F3} m/s, strain max {stats.StrainMax:P2}, containment {stats.Containment * 1000:F2} mm, load share {stats.LoadShare:F3}, slide max {stats.SlideMax * 1000:F2} mm, nonfinite {stats.Nonfinite}, stale {stats.Stale}"));
        return stats;
    }

    public override async Task Run(ScenarioContext ctx)
    {
        ctx.Settings["enablePathTracing"] = false;
        var commands = ctx.Commands;
        string groomName = Environment.GetEnvironmentVariable("HAIR_TIES_GROOM") ?? "ponytail";
        string outBase = (Environment.GetEnvironmentVariable("HAIR_TIES_OUT") ?? System.IO.Path.Combine(System.IO.Path.GetTempPath(), "hair_ties")).Replace('\\', '/');
        _capturePrefix = outBase + "_" + groomName + "_";
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.6, -0.7, -0.4), intensity: 4f);
        _head = scene.Instantiate("../assets/sphere.glb", position: HeadHome, name: "ties-head").Scaled(HeadScale);
        var floor = scene.Instantiate("../assets/plane.glb", position: (0, 0, 0), name: "ties-floor");
        await Task.WhenAll(_head.WhenReady(), floor.WhenReady());
        // From behind and to the side: the ponytail and the braid hang at the back of the head (+z).
        ctx.Camera.Fov(50).LookAt(eye: (0.55, 1.5, 0.75), target: (0, 1.42, 0.05));

        commands.Invoke("hair.clear");
        commands.Invoke("hair.lod", new { error_pixels = 1.0, max_width_scale = 8.0, min_detail = 0.02, force_detail = 0.0, segment_pixels = 4.0, freeze = false });
        if (Environment.GetEnvironmentVariable("HAIR_PATH") is string path) commands.Invoke("hair.render", new { path });
        commands.Invoke("hair.sim", new {
            enabled = false, gravity = new[] { 0.0, -9.81, 0.0 }, step_seconds = FrameSeconds, substeps = 4u, max_steps = 4, wind = new[] { 0.0, 0.0, 0.0 },
            collision_margin = 0.002, teleport_distance = 1.0, frame_seconds = FrameSeconds, follow_publication = true, lod_force_level = 8.0,
        });
        if (Environment.GetEnvironmentVariable("HAIR_TIES_COST_DIR") is string costDir && costDir != "") {
            await CostMode(ctx, costDir);
            return;
        }
        var (instance, loaded, braid) = await LoadGroom(ctx, groomName);
        commands.Invoke("hair.stats", new { continuous = true });
        commands.Invoke("hair.sim", new { enabled = true });
        await Phases(ctx, groomName, outBase, instance, loaded, braid);
    }

    // Cost mode (HAIR_TIES_COST_DIR, ties_cost.py): for each groom of HAIR_TIES_GROOMS, two states held until the profiler is
    // done: rest, and shake_loop (shake_hard's 3 Hz +-40 deg without its stop), with the ready/go handshake of hair_stress.cs.
    async Task CostMode(ScenarioContext ctx, string folder)
    {
        System.IO.Directory.CreateDirectory(folder);
        string ready = System.IO.Path.Combine(folder, "ready.txt"), go = System.IO.Path.Combine(folder, "go.txt");
        foreach (string groom in (Environment.GetEnvironmentVariable("HAIR_TIES_GROOMS") ?? "ponytail,braid").Split(',', StringSplitOptions.RemoveEmptyEntries)) {
            await LoadGroom(ctx, groom);
            _head!.Rotation = Quat.AxisAngle((0, 1, 0), 0.0);
            ctx.Commands.Invoke("hair.sim", new { enabled = true, reset = true });
            await ctx.Frames(180);
            foreach (string state in new[] { "rest", "shake_loop" }) {
                string token = $"{groom} {state}";
                System.IO.File.WriteAllText(ready, token);
                for (long frame = 1; ; ++frame) {
                    if (state == "shake_loop") _head.Rotation = Quat.AxisAngle((0, 1, 0), 40.0 * Math.Sin(2 * Math.PI * 3.0 * frame * FrameSeconds));
                    await ctx.NextFrame();
                    try {
                        if (System.IO.File.Exists(go) && System.IO.File.ReadAllText(go).Trim() == token) break;
                    } catch (System.IO.IOException) { }
                }
                _head.Rotation = Quat.AxisAngle((0, 1, 0), 0.0);
                await ctx.Frames(60);
            }
            ctx.Commands.Invoke("hair.sim", new { enabled = false });
        }
        System.IO.File.WriteAllText(ready, "done");
        ctx.Commands.Invoke("hair.sim", new { lod_force_level = -1.0, frame_seconds = 0.0, follow_publication = false });
    }

    // A groom on the head: ponytail, ponytail_free, ponytail_slide, braid, and for the cost comparison ponytail_untied and
    // braid_untied (the same strands with the rig taken off: hair.load rig {}; the braid's then 3 guides from its strands) and
    // braid_nocross (its rods tied at the end only).
    async Task<(uint Instance, System.Text.Json.JsonElement Loaded, bool Braid)> LoadGroom(ScenarioContext ctx, string groomName)
    {
        var commands = ctx.Commands;
        commands.Invoke("hair.clear");
        // The groom in the head's mesh units (radius 0.5): the ponytail's tie 2 cm off the back of the head, its tail 28 cm.
        double u = 1.0 / HeadScale;
        object procedural;
        bool braid = groomName.StartsWith("braid");
        if (braid) {
            procedural = new {
                style = "braid", strands = 3000u, seed = 7u, radius = 0.5, root_width = 80e-6 * u, tip_width = 40e-6 * u, cap_angle_degrees = 75.0,
                tie_direction = new[] { 0.0, -0.1, 1.0 }, tie_distance = (0.09 + 0.015) * u, tie_radius = 0.015 * u, tail_direction = new[] { 0.0, -1.0, 0.15 },
                bundle_radius = 0.007 * u, braid_period = 0.05 * u, braid_length = 0.3 * u, tuft_length = 0.04 * u, bundle_fibres = 3000.0, bundle_bonding = 1.5,
                cross_ties = !groomName.Contains("nocross"),
                obstacles = new object[] { new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = 0.28 } },
            };
        } else {
            procedural = new {
                style = "ponytail", strands = 8000u, seed = 7u, radius = 0.5, points = 25u, length = 0.28 * u, length_variation = 0.15, droop = 2.5,
                root_width = 80e-6 * u, tip_width = 40e-6 * u, cap_angle_degrees = 75.0, tie_direction = new[] { 0.0, 0.35, 1.0 }, tie_distance = (0.09 + 0.02) * u,
                tie_radius = 0.012 * u, tail_direction = new[] { 0.0, -0.3, 1.0 }, guides = 32u, tie_grip = 0.02,
                tie_mode = groomName == "ponytail_slide" ? "sliding" : "locked", tie_attach = groomName == "ponytail_free" ? "free" : "transform",
                pin_scalp = groomName != "ponytail_free",
                obstacles = new object[] { new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = 0.28 } },
            };
        }
        var load = new Dictionary<string, object?> { ["procedural"] = procedural, ["max_vertex_level"] = 6u, ["rod_stiffen_scale"] = HeadScale };
        if (Solver != null) load["solver"] = Solver;
        if (!braid) load["max_guides"] = 32u;
        if (groomName.EndsWith("_untied")) {
            load["rig"] = "{}";
            if (braid) load["max_guides"] = 3u;
        }
        var loaded = commands.Invoke("hair.load", load);
        uint asset = loaded.GetProperty("asset").GetUInt32();
        uint instance = commands.Invoke("hair.attach", new { asset, entity = "ties-head", color = new[] { 0.10, 0.06, 0.03 } }).GetProperty("instance").GetUInt32();
        commands.Invoke("hair.colliders", new {
            instance, colliders = new object[] {
                new { center = new[] { 0.0, 0.0, 0.0 }, radius = 0.5 },
                new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = 0.28 } } });
        await ctx.WaitUntilStable();
        await ctx.Frames(10);
        var stats = commands.Invoke("hair.stats");
        ctx.Log($"ties: {groomName}: {stats.GetProperty("strands")} strands, {stats.GetProperty("instance_list")[0].GetProperty("guide_rows")} guide points");
        return (instance, loaded, braid);
    }

    async Task Phases(ScenarioContext ctx, string groomName, string outBase, uint instance, System.Text.Json.JsonElement loaded, bool braid)
    {
        var commands = ctx.Commands;

        var rest = await Run(ctx, "rest", 90, k => 0.0);
        PhaseStats? light = null, heavy = null;
        if (groomName == "ponytail_slide") {
            // A pull on the tail along the ring's axis (back, the way the hair leaves it): its own weight's worth (the tie
            // holds 8 mN a guide, the tail weighs about 2), then six times it.
            double[] axis = { 0.0, -0.3 / Math.Sqrt(1.09), 1.0 / Math.Sqrt(1.09) };
            commands.Invoke("hair.sim", new { gravity = new[] { 0.0, axis[1] * 9.81, axis[2] * 9.81 } });
            light = await Run(ctx, "light", 60, k => 0.0);
            commands.Invoke("hair.sim", new { gravity = new[] { 0.0, axis[1] * 6.0 * 9.81, axis[2] * 6.0 * 9.81 } });
            heavy = await Run(ctx, "heavy", 60, k => 0.0);
            commands.Invoke("hair.sim", new { gravity = new[] { 0.0, -9.81, 0.0 } });
        }
        double end = 2.25 / 3.0;
        var shake = await Run(ctx, "shake", (int)Math.Ceiling(end / FrameSeconds) + 90, k => 40.0 * Math.Sin(2 * Math.PI * 3.0 * Math.Min(k * FrameSeconds, end)));
        double shakeEnd = 40.0 * Math.Sin(2 * Math.PI * 3.0 * end);
        var turn = await Run(ctx, "turn", 120, k => shakeEnd + (90.0 - shakeEnd) * 0.5 * (1 - Math.Cos(Math.PI * Math.Min(k * FrameSeconds / 0.5, 1.0))));
        // The ponytail's tie; every tie of the braid (its rods then hang free from the nape).
        uint tieCount = braid ? (uint)loaded.GetProperty("ties").GetInt32() : 1u;
        for (uint tie = 0; tie < tieCount; ++tie) commands.Invoke("hair.tie", new { instance, tie, release = true });
        // The shape pull off for the release (HAIR_TIES_RELEASE_PULL to keep it): with it the hair is held near its groomed shape.
        // (The fast solver's pull is hair.sim shape_compliance, where 0 holds the rigid pose and a large value is none.)
        if (Environment.GetEnvironmentVariable("HAIR_TIES_RELEASE_PULL") != "1") commands.Invoke("hair.sim", new { rod_shape_compliance = 0.0, shape_compliance = 1.0e9 });
        var release = await Run(ctx, "release", 120, k => 90.0);
        commands.Invoke("hair.stats", new { continuous = false });

        System.IO.File.WriteAllText(outBase + "_frames.csv", _csv.ToString());
        System.IO.File.WriteAllText(outBase + ".json", System.Text.Json.JsonSerializer.Serialize(new Dictionary<string, object?> {
            ["groom"] = groomName, ["load"] = System.Text.Json.JsonSerializer.Deserialize<object>(loaded.ToString()), ["phases"] = _phases }));

        foreach (var (name, p) in new[] { ("rest", rest), ("shake", shake), ("turn", turn), ("release", release) }) {
            ctx.Check(!p.Nan && p.Nonfinite == 0, $"{groomName} {name}: every metric finite, no guide reset");
            ctx.Check(p.Stale == 0, $"{groomName} {name}: no stale guides");
            if (Solver != null) {
                ctx.Check(p.OtherSolver == 0, $"{groomName} {name}: every frame simulated by the {Solver} solver ({p.OtherSolver} frames not)");
            }
        }
        bool freeTie = braid || groomName == "ponytail_free";
        if (freeTie) {
            ctx.Check(shake.Containment < 0.01 && turn.Containment < 0.01, $"{groomName}: free ties keep their members within 10 mm of their radius ({shake.Containment * 1000:F2}, {turn.Containment * 1000:F2} mm)");
        } else {
            // (Step S17e: with its sag-free rest state the fast solver's tie carries the tail as the rod's does: ponytail 0.997 with the
            // pull at 0.01, 1.000 with it off; S17c-S17d2's 0.79-0.81 took a 0.3 tolerance.)
            double tolerance = 0.15;
            ctx.Check(Math.Abs(rest.LoadShare - 1.0) < tolerance, $"{groomName}: at rest the tie carries the hair past it (load share {rest.LoadShare:F3})");
        }
        // (Step S17i: a slid tie, released, gives its slide back before its pins drop (HairTieGiveBack). Let go at once, the length the slide
        // had put between the pins came back within a substep: S7 4.2 m/s, S17g 5.6 m/s on fast and 18.8 m/s on the rod's guarded substep.)
        ctx.Check(release.SpeedMax < 5.0 && release.StrainMax < 0.1, $"{groomName}: released, the hair falls without exploding (speed {release.SpeedMax:F2} m/s, strain {release.StrainMax:P1})");
        if (light != null && heavy != null) {
            ctx.Check(light.SlideMax < 5e-4, $"{groomName}: the sliding tie holds a pull of the tail's weight (slide {light.SlideMax * 1000:F2} mm)");
            ctx.Check(heavy.SlideMax > light.SlideMax + 2e-3, $"{groomName}: pulled six times as hard it slides ({heavy.SlideMax * 1000:F2} mm)");
        }
    }
}
