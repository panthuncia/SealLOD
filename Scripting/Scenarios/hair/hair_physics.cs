// The single-strand physics suite on the GPU (docs/hair.md, "Cost and accuracy references"): straight horizontal cantilevers of
// one physical fibre at 8, 16, 32 and 64 segments, under each solver, with the shape pull off. For each it loads the
// strands with a uniform drag load (no gravity, so no sag-free rest state: wind across the strands at `damping`), lets
// them settle, then turns the wind and the drag off and lets them ring; hair.trace follows guide 0 through all of it and
// the trace is written to a file (static deflection and the first mode's frequency come from it: hair_physics.py in the
// step's tools). Then it turns the head slowly through 90 degrees with no load: the guides must end on their turned rest
// shape (rigid-motion objectivity), measured by the metrics' deviation from the rigid pose.
//
// Material (SI, as HairRodPhysicsTests.cpp): E 3.5 GPa, fibre radius 40 um, density 1300 kg/m^3, GJ / EI = 1 / (1 + 0.4),
// one fibre a guide: the rod takes it as the groom's physical material (hair.load {physical}), so its bend compliance is
// 4 rho / (E r^2) * 1e-8 = 9.286e-6 s^2; since step S17c the fast solver takes the same material (its joints' compliance rho A l^4 / EI
// at its l) and drag (hair.material {physical: {drag}}); hair.sim's damping and bend_compliance are set too, for older builds.
// The drag load per unit mass is q = wind * (1 - exp(-damping h)) / h (hairSimulate.hlsl's integration at rest), chosen
// for a theoretical tip deflection of 1 mm (q rho A L^4 / 8 EI) on the nominal 10 cm strand.
//
// Writes <HAIR_PHYSICS_OUT>.json and <HAIR_PHYSICS_OUT>_<solver>_<segments>.trace (hair.dump sim_trace). Environment:
// HAIR_PHYSICS_OUT (default hair_physics in the temporary directory), HAIR_PHYSICS_SOLVERS (rod,fast),
// HAIR_PHYSICS_SEGMENTS (8,16,32,64), HAIR_PHYSICS_SUBSTEPS (4). The cosserat solver takes its other settings from the
// runtime (BR_HAIR_COSSERAT_* in the environment).
//   BasicRenderer.exe --script scenarios/hair/hair_physics.cs --script-exit --script-fixed-dt 0.0166667

[Scenario("hair-physics", TimeoutSeconds = 3600, Description = "Single-strand physics suite on the GPU: cantilever deflection, first mode and objectivity per solver and resolution.")]
public sealed class HairPhysics : Scenario
{
    const double FrameSeconds = 1.0 / 60.0;
    // HAIR_PHYSICS_SUBSTEPS (4): substeps a frame. The trace holds 2,016 substeps of a 65-point guide: past 4 substeps the
    // 64-segment strand's ring is cut short.
    static readonly uint Substeps = uint.TryParse(Environment.GetEnvironmentVariable("HAIR_PHYSICS_SUBSTEPS"), out var s) && s > 0 ? s : 4u;
    static readonly double Substep = FrameSeconds / Substeps;
    const double Length = 0.10;
    const double E = 3.5e9, Radius = 40e-6, Density = 1300.0, Poisson = 0.4;
    static double RhoAOverEI => 4.0 * Density / (E * Radius * Radius);
    const double SettleDamping = 10.0;
    const double SettleSeconds = 4.0, RingSeconds = 3.5;
    static readonly Vec3 Anchor = (0, 1.5, 0);

    async Task<uint[]?> DumpTrace(ScenarioContext ctx, string path, uint rows)
    {
        uint written = ctx.Commands.Invoke("hair.stats").GetProperty("dumps").GetProperty("written").GetUInt32();
        ctx.Commands.Invoke("hair.dump", new { buffer = "sim_trace", path, rows });
        for (int frame = 0; frame < 600; ++frame) {
            await ctx.NextFrame();
            if (ctx.Commands.Invoke("hair.stats").GetProperty("dumps").GetProperty("written").GetUInt32() > written) break;
        }
        if (!System.IO.File.Exists(path)) return null;
        byte[] bytes = System.IO.File.ReadAllBytes(path);
        var words = new uint[8];
        for (int i = 0; i < 8 && 8 + 4 * i + 4 <= bytes.Length; ++i) words[i] = BitConverter.ToUInt32(bytes, 8 + 4 * i);
        return words;
    }

    static double DeviationMean(ScenarioContext ctx)
    {
        foreach (var row in ctx.Commands.Invoke("hair.sim").GetProperty("metrics").EnumerateArray()) {
            if (row.GetProperty("guides").GetUInt32() > 0) return row.GetProperty("deviation_mean").GetDouble();
        }
        return double.NaN;
    }

    public override async Task Run(ScenarioContext ctx)
    {
        ctx.Settings["enablePathTracing"] = false;
        var commands = ctx.Commands;
        string outBase = (Environment.GetEnvironmentVariable("HAIR_PHYSICS_OUT") ?? System.IO.Path.Combine(System.IO.Path.GetTempPath(), "hair_physics")).Replace('\\', '/');
        var solvers = (Environment.GetEnvironmentVariable("HAIR_PHYSICS_SOLVERS") ?? "rod,fast").Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var segmentsList = (Environment.GetEnvironmentVariable("HAIR_PHYSICS_SEGMENTS") ?? "8,16,32,64").Split(',', StringSplitOptions.RemoveEmptyEntries)
            .Select(int.Parse).ToList();

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.6, -0.7, -0.4), intensity: 4f);
        var anchor = scene.Instantiate("../assets/sphere.glb", position: Anchor, name: "physics-anchor");
        await anchor.WhenReady();
        // Far enough back to keep the strands in view before and after the turn (simulation follows the view).
        ctx.Camera.Fov(50).LookAt(eye: (0.3, 1.5, 1.6), target: (0.25, 1.5, -0.25));
        commands.Invoke("hair.clear");
        commands.Invoke("hair.debug", new { view = "off" });
        commands.Invoke("hair.stats", new { continuous = true }); // every frame's metrics read back

        double q = 8.0 * 1.0e-3 / (RhoAOverEI * Math.Pow(Length, 4));
        double wind = q * Substep / (1.0 - Math.Exp(-SettleDamping * Substep));
        var results = new List<Dictionary<string, object?>>();
        foreach (string solver in solvers) {
            foreach (int segments in segmentsList) {
                int level = (int)Math.Round(Math.Log2(segments));
                double l = Length / segments;
                commands.Invoke("hair.clear");
                uint asset = commands.Invoke("hair.load", new {
                    procedural = new { style = "straight", strands = 64, seed = 3, radius = 0.5, axis = new[] { 1.0, 0.0, 0.0 }, cap_angle_degrees = 0.5,
                        length = Length, droop = 0.0, root_width = 2 * Radius, tip_width = 2 * Radius, points = segments + 1 },
                    max_vertex_level = level, min_vertex_level = level,
                    guide_segments_per_turn = 0.0, // step S17d: the guides are the strands (resampled guides were 8 segments at every resolution)
                    physical = new { fibre_radius = Radius, fibre_density = Density, youngs_modulus = E, shear_ratio = 0.5 / (1.0 + Poisson),
                        fibre_count = 1.0, bonding_exponent = 1.0, drag = SettleDamping },
                }).GetProperty("asset").GetUInt32();
                commands.Invoke("hair.attach", new { asset, entity = "physics-anchor", color = new[] { 0.10, 0.06, 0.03 } });
                anchor.Rotation = Quat.AxisAngle((0, 1, 0), 0.0);
                await ctx.WaitUntilStable();
                await ctx.Frames(5);
                var reply = commands.Invoke("hair.sim", new {
                    enabled = true, solver, gravity = new[] { 0.0, 0.0, 0.0 }, damping = SettleDamping, stretch_compliance = 0.0,
                    bend_compliance = RhoAOverEI * Math.Pow(l, 4), shape_compliance = 1.0e9 /* current's 0 holds the rigid pose: this is no pull */, rod_bend_compliance = 0.0,
                    rod_shape_compliance = 0.0, cosserat_shape_compliance = 0.0, step_seconds = FrameSeconds, substeps = Substeps, max_steps = 4,
                    wind = new[] { 0.0, -wind, 0.0 }, gust_amplitude = 0.0, frame_seconds = FrameSeconds, lod_force_level = 8.0, teleport_distance = 1.0,
                    follow_publication = true, reset = true,
                });
                ctx.Require(reply.GetProperty("solver").GetString() == (solver == "current" ? "fast" : solver), $"hair.sim takes solver {solver}"); // (step S17c: current is fast)
                await ctx.Frames(2);
                commands.Invoke("hair.trace", new { mode = "guide", instance = 0u, rank = 0u });
                await ctx.Frames((int)Math.Round(SettleSeconds / FrameSeconds));
                double staticDeviation = DeviationMean(ctx);
                commands.Invoke("hair.sim", new { wind = new[] { 0.0, 0.0, 0.0 }, damping = 0.0 });
                commands.Invoke("hair.material", new { instance = 0u, physical = new { drag = 0.0 } });
                await ctx.Frames((int)Math.Round(RingSeconds / FrameSeconds));
                string tracePath = $"{outBase}_{solver}_{segments}.trace";
                var header = await DumpTrace(ctx, tracePath + ".header", 2u);
                uint traceRows = header != null ? 2u + header[4] * header[3] * 8u : 0u;
                if (header != null) {
                    System.IO.File.Delete(tracePath + ".header");
                    await DumpTrace(ctx, tracePath, traceRows);
                }
                commands.Invoke("hair.trace", new { mode = "off" }); // after the dump: "off" empties the header
                // Objectivity: still air, drag back on, the head turned slowly through 90 degrees over 3 s and held 4 s.
                commands.Invoke("hair.sim", new { damping = 3.0 });
                commands.Invoke("hair.material", new { instance = 0u, physical = new { drag = 3.0 } });
                await ctx.Frames(120);
                double before = DeviationMean(ctx);
                int turnFrames = 180;
                for (int k = 1; k <= turnFrames; ++k) {
                    anchor.Rotation = Quat.AxisAngle((0, 1, 0), 90.0 * 0.5 * (1 - Math.Cos(Math.PI * k / turnFrames)));
                    await ctx.NextFrame();
                }
                await ctx.Frames(240);
                double after = DeviationMean(ctx);
                commands.Invoke("hair.sim", new { enabled = false });
                anchor.Rotation = Quat.AxisAngle((0, 1, 0), 0.0);
                await ctx.Frames(4);
                results.Add(new Dictionary<string, object?> {
                    ["solver"] = solver, ["segments"] = segments, ["segment_m"] = l, ["wind_mps"] = wind, ["load_per_mass"] = q,
                    ["settle_damping"] = SettleDamping, ["static_deviation_mean_m"] = staticDeviation,
                    ["trace"] = header != null ? tracePath : null, ["trace_header"] = header,
                    ["turn_deviation_before_m"] = before, ["turn_deviation_after_m"] = after,
                });
                ctx.Log($"physics: {solver} {segments} segments: static mean deviation {staticDeviation * 1000:F3} mm, after the turn {after * 1000:F4} mm (before {before * 1000:F4})");
                ctx.Check(header != null && header[4] > 0, $"{solver} {segments}: the trace followed guide 0");
                ctx.Check(!double.IsNaN(after), $"{solver} {segments}: metrics stay finite");
            }
        }
        // Step S17d2: the fast solver's static deflection against the rod's at the same resolution (docs/hair.md, "The fast solver"): its
        // direct bend solve takes the material's stiffness at every resolution (S17d's sweep: 2.2x, 20x, 66x, 84x at 8, 16, 32, 64
        // segments, its floor), so each resolution is held to 0.8 to 1.25x the rod's.
        foreach (var fast in results.Where(r => (string?)r["solver"] is "fast" or "current")) {
            var rod = results.FirstOrDefault(r => (string?)r["solver"] == "rod" && (int)r["segments"]! == (int)fast["segments"]!);
            if (rod == null) continue;
            double ratio = (double)fast["static_deviation_mean_m"]! / (double)rod["static_deviation_mean_m"]!;
            ctx.Log($"physics: fast / rod static deflection at {fast["segments"]} segments: {ratio:F2}");
            ctx.Check(ratio >= 0.8 && ratio <= 1.25, $"fast {fast["segments"]} segments: static deflection {ratio:F2}x the rod's (0.8 to 1.25)");
        }
        var document = new Dictionary<string, object?> {
            ["scenario"] = "hair-physics", ["length_m"] = Length, ["E_pa"] = E, ["radius_m"] = Radius, ["density"] = Density, ["poisson"] = Poisson,
            ["rho_a_over_ei"] = RhoAOverEI, ["rod_bend_compliance"] = RhoAOverEI * 1e-8, ["substep_s"] = Substep, ["settle_s"] = SettleSeconds,
            ["ring_s"] = RingSeconds, ["results"] = results,
        };
        System.IO.File.WriteAllText(outBase + ".json",
            System.Text.Json.JsonSerializer.Serialize(document, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
        commands.Invoke("hair.sim", new { lod_force_level = -1.0, frame_seconds = 0.0, follow_publication = false });
    }
}
