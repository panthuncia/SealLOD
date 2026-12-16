// Interactive strand-hair demo (docs/hair.md, "Tools and validation"): a menu (ctx.Gui) to place grooms on heads, run
// motion profiles, move heads and collider props with the mouse, and change the simulation's main controls live. It runs
// until stopped (F5 reloads it; Esc quits the demo).
//
//   BasicRenderer.exe --script scenarios\hair\hair_demo.cs
//
// Heads are the stress scenario's (hair_stress.cs): a 9 cm sphere with a neck capsule, or the test bust (bust.glb) with
// capsules fitted inside it and the groom fitted to its scalp. Grooms: straight, wavy, curly, combed, shoulder
// (procedural, as in the stress suite) and Cem Yuksel's wStraight / wCurly from HAIR_DEMO_HAIR_DIR (or HAIR_STRESS_HAIR_DIR,
// or the folder typed in the menu). Props: spheres and capsules (hair.colliders) and one cube that is every groom's mesh
// collider (hair.mesh_collider).
//
// Mouse and keys (the fly camera keeps the left button and WASD):
//   right-click         select the head or prop under the cursor (empty space: nothing selected)
//   right-drag          move it in the plane facing the camera; the wheel while dragging moves it nearer or farther
//   ctrl + right-drag   turn it (yaw left/right, pitch up/down; not shift: the fly camera moves down with shift)
//   arrows, PgUp/PgDn   move the selection across / along the view and up / down; Q / E yaw it
//   1-9                 motion profile 1-9 on the selection (0 stops)
//
// A sphere head can wear a helmet (assets/helmet.glb, a shell over the 9 cm head): "Helmet on" makes it a mesh collider and covers the
// hair with it (hair.cover: the hair under it pinned and pressed into it over 0.4 s, hidden under it), "Helmet off" releases the cover
// as the helmet is lifted away (docs/hair.md, "Covering hair (helmets, hats)").
//
// Removing a groom rebuilds the others (the hair runtime can only drop every groom at once: hair.clear).

[Scenario("hair-demo", TimeoutSeconds = 0, Description = "Interactive hair demo: place grooms, run motions, drag heads and colliders, change settings.")]
public sealed class HairDemo : Scenario
{
    // --- What can be placed ------------------------------------------------------------------------------------------

    const float HeadScale = 0.18f;          // sphere.glb (radius 0.5) as a 9 cm head; the bust has the same units
    const string BustSource = "assets/bust";
    const string CubeSource = "assets/cube";
    const string HelmetSource = "assets/helmet";
    const double HelmetInner = 0.105, HelmetOuter = 0.117, HelmetPolarDegrees = 100.0, HelmetAway = 0.3; // helmet.glb (metres)
    static readonly double[] CombDirection = { 0.0, -0.4, 1.0 };

    // hair_stress.cs's grooms. A file groom is a Yuksel .hair fitted to the head (unit scale, offset, head collider radius
    // in mesh units); on the sphere its face looks along the file's +x, so the head entity is yawed 90 degrees.
    sealed record GroomSpec(string Name, string Style, uint Points, uint MaxVertexLevel, double WaveAmplitude, double WaveCount, uint Seed,
        double Length = 0.25, double ExitDegrees = 90.0, string? File = null, double UnitScale = 0.0, double[]? Offset = null, double HeadRadius = 0.5);

    static readonly GroomSpec[] Grooms = {
        new("straight", "straight", 33, 5, 0.0, 0.0, 11),
        new("wavy", "wavy", 33, 5, 0.006, 5.0, 12),
        new("curly", "curly", 65, 6, 0.005, 8.0, 13),
        new("combed", "straight", 33, 5, 0.0, 0.0, 14, ExitDegrees: 15.0),
        new("shoulder", "straight", 33, 5, 0.0, 0.0, 15, Length: 0.40, ExitDegrees: 20.0),
        new("wstraight", "file", 0, 5, 0.0, 0.0, 0, File: "wStraight.hair", UnitScale: 0.016218, Offset: new[] { 0.184055, -0.471993, -0.006498 }, HeadRadius: 0.4253),
        new("wcurly", "file", 0, 6, 0.0, 0.0, 0, File: "wCurly.hair", UnitScale: 0.016735, Offset: new[] { 0.186672, -0.508775, 0.000462 }, HeadRadius: 0.4210),
    };
    static readonly string[] GroomNames = Grooms.Select(g => g.Name).ToArray();
    static readonly string[] HeadKinds = { "sphere head", "bust" };

    // Capsules inside the bust (mesh units, hair_stress.cs's BustCapsules): head, neck, shoulders, torso.
    static readonly (double[] A, double[] B, double Radius)[] BustCapsules = {
        (new[] { 0.0, -0.10, 0.0 }, new[] { 0.0, 0.06, 0.0 }, 0.46),
        (new[] { 0.0, -0.45, 0.0 }, new[] { 0.0, -1.05, 0.0 }, 0.30),
        (new[] { -0.72, -1.42, 0.0 }, new[] { 0.72, -1.42, 0.0 }, 0.30),
        (new[] { 0.0, -1.60, 0.0 }, new[] { 0.0, -3.00, 0.0 }, 0.57),
    };

    // --- Motion profiles (hair_stress.cs's cases, relative to where the head was when started) ------------------------

    sealed record Pose(Vec3 Offset, double YawDegrees);
    sealed record Profile(string Name, double Seconds, Func<double, Pose> At);

    static double Ramp(double t, double T) => t <= 0.0 ? 0.0 : t >= T ? 1.0 : 0.5 * (1.0 - Math.Cos(Math.PI * t / T));

    static Profile Shake(string name, double degrees, double hz) =>
        new(name, 2.25 / hz, t => new Pose(Vec3.Zero, degrees * Math.Sin(2 * Math.PI * hz * Math.Min(t, 2.25 / hz))));

    static Profile Turn(string name, double degrees, double seconds) =>
        new(name, seconds, t => new Pose(Vec3.Zero, degrees * Ramp(t, seconds)));

    static Pose Walk(double t)
    {
        const double seconds = 5.0;
        double fade = t <= seconds ? 1.0 : 1.0 - Ramp(t - seconds, 0.5);
        double surge = -0.15 / (4 * Math.PI) * Math.Sin(4 * Math.PI * t);
        return new Pose(new Vec3((float)(0.02 * Math.Sin(2 * Math.PI * t) * fade), (float)(0.02 * Math.Sin(4 * Math.PI * t) * fade), (float)(surge * fade)), 0.0);
    }

    static Pose Drop(double t)
    {
        const double g = 9.81, fall = 0.30, stop = 0.05;
        double speed = g * fall, deceleration = speed / stop, y;
        if (t <= fall) y = 0.5 * g * t * t;
        else {
            double s = Math.Min(t - fall, stop);
            y = 0.5 * g * fall * fall + speed * s - 0.5 * deceleration * s * s;
        }
        return new Pose(new Vec3(0f, (float)-y, 0f), 0.0);
    }

    static readonly Profile[] Profiles = {
        Shake("shake (20 deg, 2 Hz)", 20.0, 2.0),
        Shake("shake hard (40 deg, 3 Hz)", 40.0, 3.0),
        Turn("turn 180 (0.4 s)", 180.0, 0.4),
        Turn("sharp left (90 in 0.15 s)", 90.0, 0.15),
        Turn("sharp right", -90.0, 0.15),
        new("look 60 and back", 3.0, t => new Pose(Vec3.Zero, 60.0 * (Ramp(t, 1.0) - Ramp(t - 2.0, 1.0)))),
        new("walk in place (5 s)", 5.5, Walk),
        new("nudge (6 deg)", 0.2, t => new Pose(Vec3.Zero, 6.0 * Math.Sin(Math.PI * Math.Min(t / 0.2, 1.0)))),
        new("bob (1 cm)", 0.15, t => new Pose(new Vec3(0f, (float)(0.01 * Math.Sin(Math.PI * Math.Min(t / 0.15, 1.0))), 0f), 0.0)),
        new("drop (0.44 m, 6 g stop)", 0.35, Drop),
    };
    static readonly string[] ProfileNames = Profiles.Select(p => p.Name).ToArray();

    // Wind presets: speed (m/s, across the view: +z), gust share and rate, seconds (0: until changed).
    sealed record WindPreset(string Name, double Speed, double Gust, double GustHz, double Seconds);
    static readonly WindPreset[] WindPresets = {
        new("still", 0.0, 0.0, 0.7, 0.0),
        new("steady 6 m/s", 6.0, 0.0, 0.7, 0.0),
        new("gusting 12 m/s", 12.0, 0.6, 1.0, 0.0),
        new("puff (3 m/s, 0.1 s)", 3.0, 0.0, 0.7, 0.1),
        new("gust (8 m/s, 0.3 s)", 8.0, 0.0, 0.7, 0.3),
        new("gale (19 m/s, 0.2 s)", 19.0, 0.0, 0.7, 0.2),
    };
    static readonly string[] WindPresetNames = WindPresets.Select(w => w.Name).ToArray();

    // --- Scene state ---------------------------------------------------------------------------------------------------

    sealed class Placement
    {
        public int Id;
        public GroomSpec Groom = Grooms[0];
        public bool Bust;
        public string Name = "";
        public Model? Head;
        public Vec3 Position;
        public double Yaw, Pitch;          // degrees, the user's; a file groom on the sphere adds 90 of yaw
        public uint? Instance;
        public string LastColliders = "";
        public string LastMesh = "";
        // Step S11e: its helmet (sphere heads only): the entity, whether it is on (or going on), how far above its seat it is, the
        // tight one (scale 0.93: 7.7 mm over the scalp instead of 15).
        public Model? Helmet;
        public bool HelmetOn, HelmetTight;
        public double HelmetLift = HelmetAway;
        // A running motion profile: which, since when, and the pose it is relative to.
        public Profile? Motion;
        public double MotionTime;
        public Vec3 MotionPosition;
        public double MotionYaw;
        public double BaseYaw => Groom.File != null && !Bust ? 90.0 : 0.0;
        // Yaw about the vertical, then pitch about the world's x (Quat's * applies its left operand first).
        public Quat Rotation => Quat.AxisAngle(Vec3.UnitY, Yaw + BaseYaw) * Quat.AxisAngle(Vec3.UnitX, Pitch);
    }

    enum PropKind { Sphere, Capsule, Cube }

    sealed class Prop
    {
        public int Id;
        public PropKind Kind;
        public string Name = "";
        public Model? Root;
        public List<Model> Parts = new();
        public Vec3 Position;
        public double Yaw, Pitch;
        public float Radius;               // metres; the cube's half size
        public float Scale => Radius / 0.5f;
        public float HalfLength => Kind == PropKind.Capsule ? 3f * Radius : 0f;   // the capsule's axis, either side of its centre
        public Quat Rotation => Quat.AxisAngle(Vec3.UnitX, Pitch) * Quat.AxisAngle(Vec3.UnitY, Yaw);   // pitch first, then yaw
    }

    readonly List<Placement> _placements = new();
    readonly List<Prop> _props = new();
    readonly Queue<Func<Task>> _jobs = new();
    ScenarioContext? _context;
    ScenarioContext Ctx => _context!;
    int _nextId = 1;

    // Selection: a placement or a prop (by id; 0 none).
    // The body prop: the first sphere or capsule added (or the one picked with "Per substep"), a body collider following its
    // entity. (Switching it hung the GPU once; step S10e fixed the cause, and the tour switches it.)
    int _selectedPlacement, _selectedProp, _activeProp;
    int _hoverPlacement, _hoverProp;
    // Dragging with the right button.
    bool _dragging, _rotating;
    Vec3 _dragOffset, _dragPlanePoint;

    // Menu state.
    int _newGroom, _newHead, _newProfile, _windPreset;
    int _strands = 20000;
    float _widthScale = 1f;
    Vec3 _newPosition = (0.6, 1.6, 0);
    string _hairDir = Environment.GetEnvironmentVariable("HAIR_DEMO_HAIR_DIR") ?? Environment.GetEnvironmentVariable("HAIR_STRESS_HAIR_DIR") ?? "";
    float _propRadius = 0.05f;
    bool _loop, _allHeads;
    string _status = "";

    // Simulation controls, read from the runtime at start.
    bool _simEnabled = true, _pull = true, _physicalAir, _guideContacts, _guarded = true, _grid = true, _stick;
    float _pullCompliance = 0.005f;
    int _substeps = 2;
    float _windSpeed, _windDirection, _gust, _gustHz = 0.7f;
    double _windSecondsLeft;
    int _debugView;
    static readonly string[] DebugViews = { "off", "guide speed", "guide strain", "guide contact" };

    // Live metrics, polled every few frames.
    sealed record InstanceMetrics(uint Instance, double SpeedMax, double SpeedMean, double StrainP95, double StretchMax, double Deviation,
        uint Guides, uint Sleeping, uint Tier, double Coverage);
    List<InstanceMetrics> _metrics = new();
    double _hairGpuMs, _simulateGpuMs;
    readonly float[] _historyMs = new float[120];
    readonly float[] _historySpeed = new float[120];
    int _historyAt;
    ulong _steps;
    // Scenario time of the last disturbance (a motion running, a drag, wind): hair still moving 3 s later lingers.
    double _disturbedAt;

    // --- Run -----------------------------------------------------------------------------------------------------------

    public override async Task Run(ScenarioContext ctx)
    {
        _context = ctx;
        var commands = ctx.Commands;
        ctx.Settings["enablePathTracing"] = false;   // hair draws in raster mode only
        // The bust's and the cube's meshes keep collision proxies (scalp fitting, the mesh collider); asked before they load.
        commands.Invoke("hair.mesh_proxy", new { source = BustSource, triangles = 4096u });
        commands.Invoke("hair.mesh_proxy", new { source = CubeSource, triangles = 4096u });
        commands.Invoke("hair.mesh_proxy", new { source = HelmetSource, triangles = 4096u });
        ctx.Scene.DirectionalLight(direction: (-0.6, -0.7, -0.4), intensity: 4f);
        ctx.Scene.Instantiate("../assets/plane.glb", position: (0, 0, 0), name: "demo-floor");
        commands.Invoke("hair.clear");
        commands.Invoke("hair.debug", new { view = "off" });
        commands.Invoke("hair.sim", new { enabled = true, reset = true, wind = new[] { 0.0, 0.0, 0.0 }, frame_seconds = 0.0, lod_force_level = -1.0 });
        commands.Invoke("hair.stats", new { continuous = true });
        ReadControls();
        ctx.Camera.Fov(50).LookAt(eye: (0.0, 1.5, 1.4), target: (0, 1.45, 0));
        await ctx.Frames(2);
        ctx.Camera.ReleaseControl();   // the fly camera is the user's from here
        ctx.Gui.Add(DrawMenus);
        ctx.Gui.Add(HandleMouse);
        _jobs.Enqueue(() => Place(Grooms[0], bust: false, (0, 1.6, 0)));
        // HAIR_DEMO_TOUR=<folder>: a scripted pass through every feature with captures (the demo's own check).
        if (Environment.GetEnvironmentVariable("HAIR_DEMO_TOUR") is string tourFolder && tourFolder != "") _tour = Tour(tourFolder);
        try {
            while (true) {
                await ctx.NextFrame();
                if (_tour is { IsCompleted: true } done) {
                    _tour = null;
                    await done;   // rethrows a failed tour
                    if (Environment.GetEnvironmentVariable("HAIR_DEMO_TOUR_EXIT") == "1") return;
                }
                while (_jobs.Count > 0) {
                    var job = _jobs.Dequeue();
                    try {
                        await job();
                    } catch (CommandFailedException e) {
                        _status = e.Message;
                        ctx.Warn(e.Message);
                    } catch (ScriptApiException e) {
                        _status = e.Message;
                        ctx.Warn(e.Message);
                    }
                }
                double dt = ctx.DeltaTime;
                if (_dragging || _windSpeed > 0f || _placements.Any(p => p.Motion != null)) _disturbedAt = ctx.Time;
                StepMotions(dt);
                StepKeys(dt);
                StepWind(dt);
                StepHelmets(dt);
                UpdateColliders();
                if (ctx.Frame % 10 == 0) PollMetrics();
            }
        } finally {
            commands.TryInvoke("hair.stats", new { continuous = false }, out _);
        }
    }

    // --- The tour (HAIR_DEMO_TOUR) ------------------------------------------------------------------------------------

    Task? _tour;

    // Runs beside the main loop and goes through the same code the menu and the mouse reach: placing, motions, props moved
    // through the hair, wind, settings, removal. Captures (hair.capture: the frame with the menus) go to the folder.
    async Task Tour(string folder)
    {
        var ctx = Ctx;
        var commands = ctx.Commands;
        int shot = 0;
        async Task Capture(string name)
        {
            commands.Invoke("hair.capture", new { path = $"{folder.Replace('\\', '/')}/{++shot:00}_{name}.bmp" });
            for (int frame = 0; frame < 600; ++frame) {
                await ctx.NextFrame();
                if (commands.Invoke("hair.stats").GetProperty("capture").GetProperty("state").GetString() != "pending") break;
            }
            PollMetrics();
            foreach (var m in _metrics) {
                ctx.Log($"tour {name}: instance {m.Instance} fastest {m.SpeedMax:0.000} m/s strain p95 {m.StrainP95:0.0000} guides {m.Guides} tier {m.Tier}");
            }
            ctx.Log($"tour {name}: hair {_hairGpuMs:0.00} ms GPU, simulate {_simulateGpuMs:0.00} ms, status '{_status}'");
        }
        async Task Seconds(double s) => await ctx.Seconds(s);
        async Task Sweep(Prop q, Vec3 from, Vec3 to, double seconds)
        {
            double t0 = ctx.Time;
            while (ctx.Time - t0 < seconds) {
                float u = (float)Math.Clamp((ctx.Time - t0) / seconds, 0.0, 1.0);
                q.Position = Vec3.Lerp(from, to, u);
                q.Root!.Position = q.Position;
                await ctx.NextFrame();
            }
        }

        await ctx.Until(() => _placements.Count == 1 && _placements[0].Instance != null && _jobs.Count == 0, TimeSpan.FromSeconds(120));
        await ctx.WaitUntilStable(timeout: TimeSpan.FromSeconds(60));
        await Seconds(2.0);
        ctx.Camera.LookAt(eye: (0.0, 1.55, 2.2), target: (0, 1.45, 0));
        await Capture("start");

        // Three heads: a curly groom on the bust and a file groom (when the folder has it) or a wavy one on a sphere.
        await Place(Grooms[2], bust: true, (0.6, 1.6, 0));
        var file = Grooms.First(g => g.Name == "wstraight");
        await Place(System.IO.File.Exists(HairFile(file)) ? file : Grooms[1], bust: false, (-0.6, 1.6, 0));
        ctx.Check(_placements.Count == 3 && _placements.All(p => p.Instance != null), "three grooms placed");
        await Seconds(2.0);
        await Capture("three_heads");

        // Motions: shake hard on head 1, then a sharp turn on every head at once.
        _selectedPlacement = _placements[0].Id;
        RunProfile(Profiles[1]);
        await Seconds(0.4);
        await Capture("shake_hard");
        await Seconds(1.0);
        _allHeads = true;
        RunProfile(Profiles[3]);
        await Seconds(0.1);
        await Capture("sharp_left_all");
        await Seconds(1.5);
        _allHeads = false;
        foreach (var p in _placements) {
            p.Yaw = 0.0;
            p.Head!.Rotation = p.Rotation;
        }

        // Head 1 moved by hand (the drag's code path): up 10 cm and back, turned 45 degrees.
        var head = _placements[0];
        Vec3 home = head.Position;
        for (int k = 0; k <= 20; ++k) {
            head.Position = home + new Vec3(0f, 0.1f * MathF.Sin(MathF.PI * k / 20f), 0f);
            head.Yaw = 45.0 * k / 20.0;
            head.Head!.Position = head.Position;
            head.Head.Rotation = head.Rotation;
            await ctx.NextFrame();
        }
        await Capture("head_moved");
        head.Yaw = 0.0;
        head.Head!.Rotation = head.Rotation;

        // A sphere prop swept through head 1's hair, then a capsule, then the mesh cube.
        await AddProp(PropKind.Sphere, home + new Vec3(-0.3f, -0.08f, 0.05f));
        var ball = _props[^1];
        await Sweep(ball, ball.Position, home + new Vec3(0.3f, -0.08f, 0.05f), 1.2);
        await Capture("sphere_through");
        await Sweep(ball, ball.Position, home + new Vec3(0.3f, -0.25f, 0.4f), 0.5);
        await AddProp(PropKind.Capsule, home + new Vec3(0f, -0.1f, 0.35f));
        var capsule = _props[^1];
        await Sweep(capsule, capsule.Position, home + new Vec3(0f, -0.12f, -0.3f), 1.5);
        await Capture("capsule_through");
        // Step S10e: the body prop (hair.colliders body_entity) switched from the ball to the capsule, the capsule put into the
        // bust's hair in the same frame while every head shakes hard, then the body switched back and the capsule taken out:
        // switching the body hung the GPU once (three grooms, the 4,096-guide curly on the bust). The frames must go on, every
        // groom stay finite, and the worst frame and Hair::Simulate stay bounded (a collider that appears inside hair costs
        // the guarded substep its whole part budget, not unbounded halving).
        var bust = _placements.First(p => p.Bust);
        Vec3 parked = capsule.Position;
        ulong stepsBefore = commands.Invoke("hair.sim").GetProperty("steps").GetUInt64();
        double worstSimulateMs = 0.0, worstFrameSeconds = 0.0;
        async Task Watch(int frames)
        {
            for (int frame = 0; frame < frames; ++frame) {
                await ctx.NextFrame();
                worstFrameSeconds = Math.Max(worstFrameSeconds, ctx.DeltaTime);
                if (frame % 3 == 0) {
                    PollMetrics();
                    worstSimulateMs = Math.Max(worstSimulateMs, _simulateGpuMs);
                    if (Environment.GetEnvironmentVariable("HAIR_DEMO_DIAG") == "1") {
                        foreach (var row in commands.Invoke("hair.sim").GetProperty("metrics").EnumerateArray()) {
                            string Get(string k) => row.TryGetProperty(k, out var v) ? v.ToString() : "-";
                            ctx.Log($"diag f{ctx.Frame} i{Get("instance")} sim {_simulateGpuMs:0.0} ms substeps_max {Get("substeps_max")} parts {Get("guard_substeps")} splits {Get("guard_splits")} retries {Get("guard_retries")} capped {Get("guard_capped")} extra {Get("guard_extra_passes")} resolves {Get("contact_resolves")} admissions {Get("contact_admissions")} twist {Get("twist_iterations")} steps {Get("steps")} guides {Get("guides")} speed {Get("speed_max")}");
                        }
                    }
                }
            }
        }
        _allHeads = true;
        RunProfile(Profiles[1]);
        await Watch(10);
        capsule.Position = bust.Position + new Vec3(0f, 0.03f, 0.02f);
        capsule.Root!.Position = capsule.Position;
        _activeProp = capsule.Id;
        await Watch(40);
        _activeProp = ball.Id;
        capsule.Position = parked;
        capsule.Root!.Position = parked;
        await Watch(40);
        StopMotions();
        _allHeads = false;
        foreach (var p in _placements) {
            p.Yaw = 0.0;
            p.Head!.Rotation = p.Rotation;
        }
        PollMetrics();
        ulong stepsAfter = commands.Invoke("hair.sim").GetProperty("steps").GetUInt64();
        ctx.Log($"tour body_switch: steps {stepsBefore} -> {stepsAfter}, worst Hair::Simulate {worstSimulateMs:0.00} ms, worst frame " +
            $"{worstFrameSeconds * 1e3:0.0} ms, fastest " + string.Join(", ", _metrics.Select(m => $"{m.Instance}: {m.SpeedMax:0.000} m/s")));
        ctx.Check(stepsAfter > stepsBefore + 60 && _metrics.Count == 3 && _metrics.All(m => double.IsFinite(m.SpeedMax) && m.SpeedMax < 20.0),
            "switching the body prop keeps every groom simulated and finite");
        ctx.Check(worstSimulateMs < 100.0 && worstFrameSeconds < 0.5,
            $"switching the body prop keeps Hair::Simulate and the frame bounded ({worstSimulateMs:0.00} ms, {worstFrameSeconds * 1e3:0.0} ms)");
        await Capture("body_switched");
        await Sweep(capsule, capsule.Position, home + new Vec3(0f, -0.3f, -0.6f), 0.5);
        await AddProp(PropKind.Cube, home + new Vec3(-0.3f, -0.1f, 0.06f));
        var cube = _props[^1];
        await ctx.Until(() => commands.Invoke("hair.mesh_collider", new { instance = head.Instance!.Value }).GetProperty("state").GetString() == "ready",
            TimeSpan.FromSeconds(30));
        await Sweep(cube, cube.Position, home + new Vec3(0.3f, -0.1f, 0.06f), 1.5);
        await Capture("cube_through");
        ctx.Check(_props.Count == 3, "three props");

        // Wind: a gusting preset, then still.
        _windPreset = 2;
        _windSpeed = 12f;
        _gust = 0.6f;
        _gustHz = 1f;
        SendWind();
        await Seconds(1.5);
        await Capture("wind_gust");
        _windSpeed = 0f;
        _gust = 0f;
        SendWind();

        // Settings: shape pull off, physical air, guide contacts, 8 substeps, the guide speed view; then back.
        var reply = commands.Invoke("hair.sim", new { rod_shape_compliance = 0.0, guide_contacts = true, substeps = 8u });
        ctx.Check(reply.GetProperty("rod_shape_compliance").GetDouble() == 0.0 && reply.GetProperty("guide_contacts").GetBoolean()
            && reply.GetProperty("substeps").GetInt32() == 8, "settings take");
        commands.Invoke("hair.medium", new { drag = "physical" });
        commands.Invoke("hair.debug", new { view = "guides", metric = "speed", scale = 0.5 });
        _selectedPlacement = head.Id;
        RunProfile(Profiles[0]);
        await Seconds(0.5);
        await Capture("pull_off_physical_speed_view");
        await Seconds(2.0);
        commands.Invoke("hair.debug", new { view = "off" });
        commands.Invoke("hair.medium", new { drag = "rate" });
        commands.Invoke("hair.sim", new { rod_shape_compliance = (double)_pullCompliance, guide_contacts = false, substeps = 2u }); // (step S19e: the default)
        ReadControls();

        // Step S11e: the helmet on head 1 (hair.cover), a shake under it, and off again.
        await HelmetOn(head);
        await Seconds(1.0);
        var helmet = commands.Invoke("hair.cover", new { instance = head.Instance!.Value });
        ctx.Check(helmet.GetProperty("phase").GetString() == "held", $"the helmet covers head 1 ({helmet})");
        _selectedPlacement = head.Id;
        RunProfile(Profiles[0]);
        await Seconds(0.5);
        await Capture("helmet_on_shake");
        await Seconds(1.5);
        HelmetOff(head);
        await Seconds(1.5);
        helmet = commands.Invoke("hair.cover", new { instance = head.Instance!.Value });
        ctx.Check(head.Helmet == null && helmet.GetProperty("phase").GetString() == "none", $"the helmet is off ({helmet})");
        await Capture("helmet_off");

        // Remove the middle groom: the others are rebuilt.
        await Remove(_placements[1]);
        ctx.Check(_placements.Count == 2 && _placements.All(p => p.Instance != null), "two grooms after removing one");
        foreach (var q in _props.ToList()) RemoveProp(q);
        await Seconds(2.0);
        await Capture("after_remove");
        ctx.Log("tour: done");
    }

    // --- Placing and removing -----------------------------------------------------------------------------------------

    async Task Place(GroomSpec groom, bool bust, Vec3 position)
    {
        var p = new Placement { Id = _nextId++, Groom = groom, Bust = bust, Position = position };
        p.Name = $"demo-head-{p.Id}";
        if (groom.File != null && !System.IO.File.Exists(HairFile(groom))) {
            _status = $"{groom.File} is not in '{_hairDir}' (set the hair folder)";
            return;
        }
        p.Head = Ctx.Scene.Instantiate(bust ? "../assets/bust.glb" : "../assets/sphere.glb", position: position, name: p.Name).Scaled(HeadScale);
        p.Head.Rotation = p.Rotation;
        await p.Head.WhenReady();
        _placements.Add(p);
        _selectedPlacement = p.Id;
        _selectedProp = 0;
        await LoadHair(p);
    }

    string HairFile(GroomSpec groom) => System.IO.Path.Combine(_hairDir, groom.File ?? "");

    async Task LoadHair(Placement p)
    {
        var commands = Ctx.Commands;
        var groom = p.Groom;
        double s = HeadScale / Math.Max(_widthScale, 0.05);
        var load = new Dictionary<string, object?> { ["max_vertex_level"] = groom.MaxVertexLevel };
        if (groom.File != null) {
            load["path"] = HairFile(groom).Replace('\\', '/');
            load["unit_scale"] = groom.UnitScale;
            load["offset"] = groom.Offset;
            load["up_axis"] = "z";
            if (p.Bust) load["yaw_degrees"] = 90.0;
        } else {
            // On the sphere the neck lies under the hair; on the bust its capsules (the groom is laid over them).
            object[] obstacles = p.Bust
                ? BustCapsules.Select(c => (object)new { a = c.A, b = c.B, radius = c.Radius }).ToArray()
                : new object[] { new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = 0.28 } };
            load["procedural"] = new {
                style = groom.Style, strands = (uint)_strands, seed = groom.Seed, radius = 0.5, length = groom.Length / HeadScale, droop = 6.0,
                wave_amplitude = groom.WaveAmplitude / HeadScale, wave_count = groom.WaveCount, root_width = 80e-6 / s, tip_width = 40e-6 / s,
                points = groom.Points, exit_degrees = groom.ExitDegrees, comb = CombDirection, obstacles,
            };
        }
        if (p.Bust) load["scalp"] = new { source = BustSource, center = new[] { 0.0, 0.0, 0.0 }, shell = 0.15 };
        _status = $"building {groom.Name}...";
        var loaded = commands.Invoke("hair.load", load);
        uint asset = loaded.GetProperty("asset").GetUInt32();
        p.Instance = commands.Invoke("hair.attach", new { asset, entity = p.Name, color = new[] { 0.10, 0.06, 0.03 } }).GetProperty("instance").GetUInt32();
        p.LastColliders = p.LastMesh = "";
        if (p.Helmet != null) {
            // (Rebuilt with its helmet: it goes at once, so that "Helmet on" covers the new instance.)
            p.Helmet.Destroy();
            p.Helmet = null;
            p.HelmetOn = false;
        }
        _status = $"placed {groom.Name} on {(p.Bust ? "the bust" : "a sphere head")} (instance {p.Instance})";
        await Ctx.NextFrame();
    }

    // hair.clear drops every groom: reload the ones that stay.
    async Task Remove(Placement p)
    {
        _placements.Remove(p);
        if (_selectedPlacement == p.Id) _selectedPlacement = 0;
        p.Head?.Destroy();
        p.Helmet?.Destroy();
        p.Helmet = null;
        Ctx.Commands.Invoke("hair.clear");
        foreach (var other in _placements) other.Instance = null;
        foreach (var other in _placements.ToList()) await LoadHair(other);
        _status = $"removed; {_placements.Count} groom(s) rebuilt";
    }

    async Task Rebuild()
    {
        Ctx.Commands.Invoke("hair.clear");
        foreach (var p in _placements) p.Instance = null;
        foreach (var p in _placements.ToList()) await LoadHair(p);
    }

    async Task AddProp(PropKind kind, Vec3 position)
    {
        if (kind == PropKind.Cube && _props.Any(q => q.Kind == PropKind.Cube)) {
            _status = "there is one mesh collider (the cube) at most";
            return;
        }
        if (kind != PropKind.Cube && _props.Count(q => q.Kind != PropKind.Cube) >= 3) {
            _status = "three sphere/capsule props at most (a bust takes 4 of an instance's 8 collider slots, the cube 1)";
            return;
        }
        var q = new Prop { Id = _nextId++, Kind = kind, Position = position, Radius = kind == PropKind.Cube ? 0.06f : _propRadius };
        q.Name = $"demo-prop-{q.Id}";
        if (kind == PropKind.Capsule) q.Pitch = q.Yaw = 90.0;   // its axis (local y) along x: lying across the view
        string model = kind == PropKind.Cube ? "../assets/cube.glb" : "../assets/sphere.glb";
        float scale = kind == PropKind.Cube ? q.Radius * 2f : q.Scale;   // cube.glb is 1 across
        q.Root = Ctx.Scene.Instantiate(model, position: position, name: q.Name).Scaled(scale);
        q.Root.Rotation = q.Rotation;
        if (kind == PropKind.Capsule) {
            // Drawn as a chain of balls along the root's local y; the collider is the capsule through them.
            float half = q.HalfLength / scale;
            foreach (float y in new[] { -half, -half / 2, half / 2, half }) {
                var part = Ctx.Scene.Instantiate(model, name: $"{q.Name}-part");
                part.ChildOf(q.Root);
                part.Position = (0f, y, 0f);
                q.Parts.Add(part);
            }
        }
        await q.Root.WhenReady();
        _props.Add(q);
        _selectedProp = q.Id;
        if (kind != PropKind.Cube && _activeProp == 0) _activeProp = q.Id;
        _selectedPlacement = 0;
        if (kind == PropKind.Cube) {
            foreach (var p in _placements) p.LastMesh = "";
        }
        _status = $"added a {kind.ToString().ToLowerInvariant()} prop";
    }

    void RemoveProp(Prop q)
    {
        _props.Remove(q);
        foreach (var part in q.Parts) part.Destroy();
        q.Root?.Destroy();
        if (_selectedProp == q.Id) _selectedProp = 0;
        if (_activeProp == q.Id) _activeProp = 0;
        foreach (var p in _placements) p.LastMesh = "";
    }

    // --- Per frame ----------------------------------------------------------------------------------------------------

    void StartMotion(Placement p, Profile profile)
    {
        // A profile is relative to where the head is now (an earlier one stops where it was).
        p.Motion = profile;
        p.MotionTime = 0.0;
        p.MotionPosition = p.Position;
        p.MotionYaw = p.Yaw;
    }

    void StepMotions(double dt)
    {
        foreach (var p in _placements) {
            if (p.Motion == null || p.Head == null) continue;
            p.MotionTime += dt;
            var pose = p.Motion.At(Math.Min(p.MotionTime, p.Motion.Seconds));
            // Offsets turn with the head (a walk surges along the way it faces).
            p.Position = p.MotionPosition + Quat.AxisAngle(Vec3.UnitY, p.MotionYaw).Rotate(pose.Offset);
            p.Yaw = p.MotionYaw + pose.YawDegrees;
            p.Head.Position = p.Position;
            p.Head.Rotation = p.Rotation;
            if (p.MotionTime >= p.Motion.Seconds) {
                if (_loop && p.MotionTime >= p.Motion.Seconds + 1.0) StartMotion(p, p.Motion);
                else if (!_loop) p.Motion = null;
            }
        }
    }

    void StepKeys(double dt)
    {
        var gui = Ctx.Gui;
        if (!gui.IsAvailable || gui.Input.WantCaptureKeyboard) return;
        for (int k = 1; k <= 9 && k <= Profiles.Length; ++k) {
            if (gui.IsKeyPressed(GuiKey.D0 + k)) RunProfile(Profiles[k - 1]);
        }
        if (gui.IsKeyPressed(GuiKey.D0)) StopMotions();
        var (right, forward) = FlatAxes();
        Vec3 move = Vec3.Zero;
        if (gui.IsKeyDown(GuiKey.Left)) move -= right;
        if (gui.IsKeyDown(GuiKey.Right)) move += right;
        if (gui.IsKeyDown(GuiKey.Up)) move += forward;
        if (gui.IsKeyDown(GuiKey.Down)) move -= forward;
        if (gui.IsKeyDown(GuiKey.PageUp)) move += Vec3.UnitY;
        if (gui.IsKeyDown(GuiKey.PageDown)) move -= Vec3.UnitY;
        double yaw = (gui.IsKeyDown(GuiKey.Q) ? 1 : 0) - (gui.IsKeyDown(GuiKey.E) ? 1 : 0);
        if (move == Vec3.Zero && yaw == 0) return;
        float step = (float)(0.5 * dt);   // 0.5 m/s, 90 degrees/s
        if (Selected() is Placement p) {
            p.Motion = null;
            p.Position += move * step;
            p.Yaw += yaw * 90.0 * dt;
            p.Head!.Position = p.Position;
            p.Head.Rotation = p.Rotation;
        } else if (SelectedProp() is Prop q) {
            q.Position += move * step;
            q.Yaw += yaw * 90.0 * dt;
            q.Root!.Position = q.Position;
            q.Root.Rotation = q.Rotation;
        }
    }

    void StepWind(double dt)
    {
        if (_windSecondsLeft <= 0) return;
        _windSecondsLeft -= dt;
        if (_windSecondsLeft <= 0) {
            _windSpeed = 0f;
            _gust = 0f;
            SendWind();
        }
    }

    void RunProfile(Profile profile)
    {
        foreach (var p in _allHeads ? _placements : _placements.Where(h => h.Id == _selectedPlacement)) StartMotion(p, profile);
        if (!_allHeads && Selected() == null) _status = "select a head first (right-click it)";
        else Ctx.Log($"motion '{profile.Name}' on {(_allHeads ? "every head" : $"head {_selectedPlacement}")}");
    }

    void StopMotions()
    {
        foreach (var p in _placements) p.Motion = null;
    }

    // Every groom's colliders: its head's own, then the props. The body prop (_activeProp) is a body collider
    // following its entity, so its motion is seen per substep; the others are written into each head's mesh space when
    // they or the head move.
    void UpdateColliders()
    {
        var commands = Ctx.Commands;
        var cube = _props.FirstOrDefault(q => q.Kind == PropKind.Cube);
        var active = _props.FirstOrDefault(q => q.Id == _activeProp && q.Kind != PropKind.Cube);
        foreach (var p in _placements) {
            if (p.Instance is not uint instance) continue;
            var list = new List<object>();
            if (p.Bust) {
                foreach (var c in BustCapsules) list.Add(new { a = c.A, b = c.B, radius = c.Radius });
            } else {
                list.Add(new { center = new[] { 0.0, 0.0, 0.0 }, radius = p.Groom.HeadRadius });
                list.Add(new { a = new[] { 0.0, -0.45, 0.0 }, b = new[] { 0.0, -1.6, 0.0 }, radius = p.Groom.File != null ? 0.25 : 0.28 });
            }
            Quat back = p.Rotation.Inverse;
            double[] Local(Vec3 world)
            {
                Vec3 v = back.Rotate(world - p.Position) / HeadScale;
                return new[] { Math.Round(v.X, 5), Math.Round(v.Y, 5), Math.Round(v.Z, 5) };
            }
            foreach (var q in _props) {
                if (q.Kind == PropKind.Cube || list.Count >= (cube != null ? 7 : 8)) continue;
                if (q == active) {
                    if (q.Kind == PropKind.Sphere) list.Add(new { center = new[] { 0.0, 0.0, 0.0 }, radius = 0.5, body = true });
                    else list.Add(new { a = new[] { 0.0, -q.HalfLength / q.Scale, 0.0 }, b = new[] { 0.0, q.HalfLength / q.Scale, 0.0 }, radius = 0.5, body = true });
                } else if (q.Kind == PropKind.Sphere) {
                    list.Add(new { center = Local(q.Position), radius = q.Radius / HeadScale });
                } else {
                    Vec3 axis = q.Rotation.Rotate(Vec3.UnitY) * q.HalfLength;
                    list.Add(new { a = Local(q.Position - axis), b = Local(q.Position + axis), radius = q.Radius / HeadScale });
                }
            }
            var request = new { instance, colliders = list.ToArray(), body_entity = active?.Name ?? "" };
            string key = System.Text.Json.JsonSerializer.Serialize(request);
            if (key != p.LastColliders) {
                commands.Invoke("hair.colliders", request);
                p.LastColliders = key;
            }
            // Its mesh colliders: the cube, and its helmet while it has one (step S11e).
            string mesh = cube == null && p.Helmet == null ? "" : (cube?.Name ?? "") + "|" + (p.Helmet?.Name ?? "");
            if (mesh != p.LastMesh) {
                if (p.LastMesh != "") commands.Invoke("hair.mesh_collider", new { instance, entity = "" });
                if (cube != null) commands.Invoke("hair.mesh_collider", new { instance, entity = cube.Name, solve = true, add = true });
                if (p.Helmet != null) commands.Invoke("hair.mesh_collider", new { instance, entity = p.Helmet.Name, voxel = 0.004, solve = true, add = true });
                p.LastMesh = mesh;
            }
        }
    }

    // --- The helmet (step S11e) ---------------------------------------------------------------------------------------

    // Puts a sphere head's helmet on: made above the head, a mesh collider and the cover asked at once (the cover's equip places it and
    // pins the hair it lands on), lowered onto its seat while the cover presses the hair in.
    async Task HelmetOn(Placement p)
    {
        if (p.Bust || p.Instance is not uint instance) {
            _status = "the helmet fits the sphere head only";
            return;
        }
        p.HelmetOn = true; // (first: StepHelmets takes away a helmet that is off and up)
        if (p.Helmet == null) {
            p.HelmetLift = HelmetAway;
            p.Helmet = Ctx.Scene.Instantiate("../assets/helmet.glb", position: p.Position + new Vec3(0f, (float)HelmetAway, 0f), name: $"demo-helmet-{p.Id}");
            await p.Helmet.WhenReady();
        }
        float scale = p.HelmetTight ? 0.93f : 1f;
        p.Helmet.Scale = (scale, scale, scale);
        UpdateColliders();
        Ctx.Commands.Invoke("hair.cover", new { instance, entity = p.Helmet.Name, center = new[] { 0.0, 0.0, 0.0 }, radius = HelmetInner,
            axis = new[] { 0.0, 1.0, 0.0 }, rim = HelmetInner * Math.Cos(HelmetPolarDegrees * Math.PI / 180.0), shell = HelmetOuter - HelmetInner,
            margin = 0.002, blend_seconds = 0.4, release_seconds = 0.5, cull = true });
        _status = $"helmet on {p.Id} ({(p.HelmetTight ? "tight" : "loose")})";
    }

    // Takes it off: the cover's release (the hair back to its groomed pose over 0.5 s) as it is lifted away; then it goes.
    void HelmetOff(Placement p)
    {
        if (p.Helmet == null || p.Instance is not uint instance) return;
        p.HelmetOn = false;
        Ctx.Commands.TryInvoke("hair.cover", new { instance, release = true }, out _);
        _status = $"helmet off {p.Id}";
    }

    // Each frame: helmets follow their heads, going down to their seat (0.3 s) or up and away (0.5 s), and go when away.
    void StepHelmets(double dt)
    {
        foreach (var p in _placements) {
            if (p.Helmet == null) continue;
            p.HelmetLift = p.HelmetOn ? Math.Max(0.0, p.HelmetLift - dt * HelmetAway / 0.3) : Math.Min(HelmetAway, p.HelmetLift + dt * HelmetAway / 0.5);
            p.Helmet.Rotation = p.Rotation;
            p.Helmet.Position = p.Position + p.Rotation.Rotate(new Vec3(0f, (float)p.HelmetLift, 0f));
            if (!p.HelmetOn && p.HelmetLift >= HelmetAway) {
                p.Helmet.Destroy();
                p.Helmet = null;
            }
        }
    }

    void PollMetrics()
    {
        var commands = Ctx.Commands;
        var sim = commands.Invoke("hair.sim");
        _steps = sim.GetProperty("steps").GetUInt64();
        var list = new List<InstanceMetrics>();
        foreach (var row in sim.GetProperty("metrics").EnumerateArray()) {
            static double D(System.Text.Json.JsonElement e, string name) =>
                e.TryGetProperty(name, out var v) && v.ValueKind == System.Text.Json.JsonValueKind.Number ? v.GetDouble() : double.NaN;
            static uint U(System.Text.Json.JsonElement e, string name) =>
                e.TryGetProperty(name, out var v) && v.ValueKind == System.Text.Json.JsonValueKind.Number ? v.GetUInt32() : 0u;
            list.Add(new InstanceMetrics(U(row, "instance"), D(row, "speed_max"), D(row, "speed_mean"), D(row, "strain_p95"), D(row, "stretch_max"),
                D(row, "deviation_mean"), U(row, "guides"), U(row, "sleeping_guides"), U(row, "tier"), D(row, "coverage")));
        }
        _metrics = list;
        // GPU times of the hair passes (the demo's passes.timing; absent in other hosts).
        if (commands.TryInvoke("passes.timing", new { prefix = "Hair::" }, out var timing)) {
            _hairGpuMs = timing.GetProperty("gpu_ms").GetDouble();
            _simulateGpuMs = 0.0;
            foreach (var pass in timing.GetProperty("passes").EnumerateArray()) {
                if (pass.GetProperty("name").GetString() == "Hair::Simulate") _simulateGpuMs = pass.GetProperty("gpu_ms").GetDouble();
            }
        }
        _historyMs[_historyAt] = (float)_simulateGpuMs;
        _historySpeed[_historyAt] = (float)(_metrics.Count > 0 ? _metrics.Max(m => double.IsNaN(m.SpeedMax) ? 0.0 : m.SpeedMax) : 0.0);
        _historyAt = (_historyAt + 1) % _historyMs.Length;
    }

    void ReadControls()
    {
        var sim = Ctx.Commands.Invoke("hair.sim");
        _simEnabled = sim.GetProperty("enabled").GetBoolean();
        float compliance = (float)sim.GetProperty("rod_shape_compliance").GetDouble();
        _pull = compliance > 0f;
        if (_pull) _pullCompliance = compliance;
        _substeps = sim.GetProperty("substeps").GetInt32();
        _guarded = sim.GetProperty("rod_guarded").GetBoolean();
        _guideContacts = sim.GetProperty("guide_contacts").GetBoolean();
        _grid = sim.GetProperty("grid").GetBoolean();
        _stick = sim.GetProperty("rod_stick").GetBoolean();
        _physicalAir = sim.GetProperty("medium").GetProperty("drag").GetString() == "physical";
    }

    void SendWind()
    {
        double angle = _windDirection * Math.PI / 180.0;
        Ctx.Commands.Invoke("hair.sim", new {
            wind = new[] { _windSpeed * Math.Sin(angle), 0.0, _windSpeed * Math.Cos(angle) }, gust_amplitude = (double)_gust, gust_frequency = (double)_gustHz,
        });
    }

    // --- Picking and dragging (in the UI frame, once per frame) -------------------------------------------------------

    // The camera's pose as the renderer last used it, and the ray through a pixel.
    bool CameraFrame(out Vec3 eye, out Vec3 right, out Vec3 up, out Vec3 back)
    {
        eye = right = up = back = Vec3.Zero;
        if (Ctx.Camera.WorldMatrix is not System.Numerics.Matrix4x4 m) return false;
        right = new Vec3(m.M11, m.M12, m.M13).Normalized;
        up = new Vec3(m.M21, m.M22, m.M23).Normalized;
        back = new Vec3(m.M31, m.M32, m.M33).Normalized;
        eye = new Vec3(m.M41, m.M42, m.M43);
        return true;
    }

    bool Ray(float x, float y, GuiInput input, out Vec3 origin, out Vec3 direction)
    {
        direction = Vec3.Zero;
        if (!CameraFrame(out origin, out var right, out var up, out var back) || input.DisplayWidth <= 0 || input.DisplayHeight <= 0) return false;
        float t = (float)Math.Tan(Ctx.Camera.FieldOfView * Math.PI / 360.0);
        float aspect = input.DisplayWidth / input.DisplayHeight;
        float nx = 2f * x / input.DisplayWidth - 1f, ny = 1f - 2f * y / input.DisplayHeight;
        direction = (right * (nx * t * aspect) + up * (ny * t) - back).Normalized;
        return true;
    }

    bool ToScreen(Vec3 world, GuiInput input, out float x, out float y, out float pixelsPerMetre)
    {
        x = y = pixelsPerMetre = 0f;
        if (!CameraFrame(out var eye, out var right, out var up, out var back)) return false;
        Vec3 d = world - eye;
        float depth = -Vec3.Dot(d, back);
        if (depth < 0.05f) return false;
        float t = (float)Math.Tan(Ctx.Camera.FieldOfView * Math.PI / 360.0);
        float aspect = input.DisplayWidth / Math.Max(input.DisplayHeight, 1f);
        x = (Vec3.Dot(d, right) / (depth * t * aspect) + 1f) * 0.5f * input.DisplayWidth;
        y = (1f - Vec3.Dot(d, up) / (depth * t)) * 0.5f * input.DisplayHeight;
        pixelsPerMetre = input.DisplayHeight / (2f * depth * t);
        return true;
    }

    static float RaySphere(Vec3 origin, Vec3 direction, Vec3 center, float radius)
    {
        Vec3 oc = origin - center;
        float b = Vec3.Dot(oc, direction), c = Vec3.Dot(oc, oc) - radius * radius;
        float h = b * b - c;
        if (h < 0) return float.PositiveInfinity;
        float t = -b - MathF.Sqrt(h);
        return t > 0 ? t : float.PositiveInfinity;
    }

    // The nearest head or prop along the ray (a head is picked by a 12 cm ball; a capsule by balls along its axis).
    (Placement? Head, Prop? Prop, float Distance) Pick(Vec3 origin, Vec3 direction)
    {
        (Placement? Head, Prop? Prop, float Distance) best = (null, null, float.PositiveInfinity);
        foreach (var p in _placements) {
            float t = RaySphere(origin, direction, p.Position, 0.12f);
            if (t < best.Distance) best = (p, null, t);
        }
        foreach (var q in _props) {
            Vec3 axis = q.Rotation.Rotate(Vec3.UnitY);
            for (int k = -2; k <= 2; ++k) {
                if (k != 0 && q.Kind != PropKind.Capsule) continue;
                float t = RaySphere(origin, direction, q.Position + axis * (q.HalfLength * k / 2f), q.Radius * (q.Kind == PropKind.Cube ? 1.5f : 1.1f));
                if (t < best.Distance) best = (null, q, t);
            }
        }
        return best;
    }

    Placement? Selected() => _placements.FirstOrDefault(p => p.Id == _selectedPlacement);
    Prop? SelectedProp() => _props.FirstOrDefault(q => q.Id == _selectedProp);

    (Vec3 Right, Vec3 Forward) FlatAxes()
    {
        if (!CameraFrame(out _, out var right, out _, out var back)) return (Vec3.UnitX, -Vec3.UnitZ);
        Vec3 r = new Vec3(right.X, 0f, right.Z), f = new Vec3(-back.X, 0f, -back.Z);
        return (r.LengthSquared > 1e-6f ? r.Normalized : Vec3.UnitX, f.LengthSquared > 1e-6f ? f.Normalized : -Vec3.UnitZ);
    }

    void HandleMouse()
    {
        var gui = Ctx.Gui;
        var input = gui.Input;
        _hoverPlacement = _hoverProp = 0;
        if (!input.HasMouse || !Ray(input.MouseX, input.MouseY, input, out var origin, out var direction)) return;
        if (!_dragging && !input.WantCaptureMouse) {
            var hover = Pick(origin, direction);
            _hoverPlacement = hover.Head?.Id ?? 0;
            _hoverProp = hover.Prop?.Id ?? 0;
            if (input.Clicked(GuiMouseButton.Right)) {
                _selectedPlacement = _hoverPlacement;
                _selectedProp = _hoverProp;
                if (hover.Head != null || hover.Prop != null) {
                    Vec3 grabbed = origin + direction * hover.Distance;
                    Vec3 center = hover.Head?.Position ?? hover.Prop!.Position;
                    _dragging = true;
                    _rotating = input.Ctrl;
                    _dragPlanePoint = grabbed;
                    _dragOffset = center - grabbed;
                    if (hover.Head != null) hover.Head.Motion = null;
                    Ctx.Log($"picked {(hover.Head != null ? $"head {hover.Head.Id}" : $"prop {hover.Prop!.Id}")} at ({input.MouseX:0}, {input.MouseY:0}){(_rotating ? ", turning" : "")}");
                }
            }
        }
        if (!_dragging) return;
        if (!input.IsDown(GuiMouseButton.Right)) {
            _dragging = false;
            if (Selected() is Placement moved) Ctx.Log($"head {moved.Id} now at {moved.Position}, yaw {moved.Yaw:0.#}, pitch {moved.Pitch:0.#}");
            else if (SelectedProp() is Prop dropped) Ctx.Log($"prop {dropped.Id} now at {dropped.Position}");
            return;
        }
        var p = Selected();
        var q = SelectedProp();
        if (_rotating) {
            double yaw = input.MouseDeltaX * 0.5, pitch = input.MouseDeltaY * 0.5;
            if (p != null) {
                p.Yaw += yaw;
                p.Pitch = Math.Clamp(p.Pitch + pitch, -60.0, 60.0);
                p.Head!.Rotation = p.Rotation;
            } else if (q != null) {
                q.Yaw += yaw;
                q.Pitch += pitch;
                q.Root!.Rotation = q.Rotation;
            }
            return;
        }
        if (!CameraFrame(out var eye, out _, out _, out var back)) return;
        // The plane through the grab point facing the camera; the wheel slides it along the view.
        if (input.MouseWheel != 0) _dragPlanePoint -= back * (0.05f * input.MouseWheel);
        float denom = Vec3.Dot(direction, back);
        if (Math.Abs(denom) < 1e-5f) return;
        float t = Vec3.Dot(_dragPlanePoint - eye, back) / denom;
        if (t <= 0) return;
        Vec3 target = origin + direction * t + _dragOffset;
        if (p != null) {
            p.Position = target;
            p.Head!.Position = target;
        } else if (q != null) {
            q.Position = target;
            q.Root!.Position = target;
        }
    }

    // --- The menu ------------------------------------------------------------------------------------------------------

    void DrawOverlay(GuiInput input)
    {
        var gui = Ctx.Gui;
        foreach (var p in _placements) {
            if (!ToScreen(p.Position, input, out float x, out float y, out float scale)) continue;
            bool selected = p.Id == _selectedPlacement, hover = p.Id == _hoverPlacement;
            if (selected || hover) gui.DrawCircle(x, y, 0.13f * scale, selected ? GuiColor.Yellow : GuiColor.White, selected ? 2f : 1f);
            gui.DrawText(x - 20f, y - 0.16f * scale - 14f, selected ? GuiColor.Yellow : GuiColor.White, $"{p.Id}: {p.Groom.Name}");
        }
        foreach (var q in _props) {
            if (!ToScreen(q.Position, input, out float x, out float y, out float scale)) continue;
            bool selected = q.Id == _selectedProp, hover = q.Id == _hoverProp;
            var color = selected ? GuiColor.Yellow : q.Id == _activeProp ? GuiColor.Cyan : GuiColor.White;
            if (selected || hover || q.Id == _activeProp) gui.DrawCircle(x, y, (q.Radius + q.HalfLength) * 1.1f * scale, color, selected ? 2f : 1f);
        }
    }

    void DrawMenus()
    {
        var gui = Ctx.Gui;
        DrawOverlay(gui.Input);
        gui.Window("Hair demo", () =>
        {
            gui.Text("Right-click: select | right-drag: move (wheel: depth) | ctrl+right-drag: turn");
            gui.Text("Arrows/PgUp/PgDn: move | Q/E: yaw | 1-9: motion, 0: stop");
            if (_status != "") gui.Text(GuiColor.Cyan, _status);
            if (gui.CollapsingHeader("Grooms", defaultOpen: true)) DrawGrooms();
            if (gui.CollapsingHeader("Motion", defaultOpen: true)) DrawMotion();
            if (gui.CollapsingHeader("Collider props", defaultOpen: true)) DrawProps();
            if (gui.CollapsingHeader("Simulation", defaultOpen: true)) DrawSimulation();
            if (gui.CollapsingHeader("Metrics", defaultOpen: true)) DrawMetrics();
        }, GuiWindowFlags.None, (Math.Max(10f, gui.Input.DisplayWidth - 650f), 10f, 640f, Math.Max(300f, gui.Input.DisplayHeight - 40f)));
    }

    void DrawGrooms()
    {
        var gui = Ctx.Gui;
        gui.Combo("groom", ref _newGroom, GroomNames);
        gui.Combo("head", ref _newHead, HeadKinds);
        gui.DragVec3("position", ref _newPosition, 0.01f);
        gui.SliderInt("strands (procedural)", ref _strands, 1000, 50000);
        gui.SliderFloat("width scale", ref _widthScale, 0.5f, 4f, "%.2f");
        gui.InputText("hair folder", ref _hairDir, 512);
        if (gui.Button("Place")) {
            var spec = Grooms[_newGroom];
            bool bust = _newHead == 1;
            Vec3 at = _newPosition;
            _jobs.Enqueue(() => Place(spec, bust, at));
            _newPosition += new Vec3(0.6f, 0f, 0f);
        }
        gui.SameLine();
        if (gui.Button("Rebuild all")) _jobs.Enqueue(Rebuild);
        foreach (var p in _placements.ToList()) {
            gui.Id($"placement{p.Id}", () =>
            {
                string state = p.Instance is uint i ? $"instance {i}" : "loading";
                if (gui.Selectable($"{p.Id}: {p.Groom.Name} on {(p.Bust ? "bust" : "sphere")} ({state})", p.Id == _selectedPlacement)) {
                    _selectedPlacement = p.Id;
                    _selectedProp = 0;
                }
                if (p.Id != _selectedPlacement) return;
                Vec3 position = p.Position;
                if (gui.DragVec3("head position", ref position, 0.005f)) {
                    p.Motion = null;
                    p.Position = position;
                    p.Head!.Position = position;
                }
                float yaw = (float)(Math.IEEERemainder(p.Yaw, 360.0)), pitch = (float)p.Pitch;
                bool turned = gui.SliderFloat("yaw", ref yaw, -180f, 180f, "%.0f deg");
                turned |= gui.SliderFloat("pitch", ref pitch, -60f, 60f, "%.0f deg");
                if (turned) {
                    p.Motion = null;
                    p.Yaw = yaw;
                    p.Pitch = pitch;
                    p.Head!.Rotation = p.Rotation;
                }
                if (!p.Bust) {
                    // Step S11e: the helmet (hair.cover).
                    if (gui.Button(p.HelmetOn ? "Helmet off" : "Helmet on")) {
                        if (p.HelmetOn) HelmetOff(p);
                        else _jobs.Enqueue(() => HelmetOn(p));
                    }
                    gui.SameLine();
                    gui.Checkbox("tight", ref p.HelmetTight);
                    gui.SameLine();
                }
                if (gui.Button("Remove")) _jobs.Enqueue(() => Remove(p));
            });
        }
    }

    void DrawMotion()
    {
        var gui = Ctx.Gui;
        gui.Combo("profile", ref _newProfile, ProfileNames);
        gui.Checkbox("loop", ref _loop);
        gui.SameLine();
        gui.Checkbox("all heads", ref _allHeads);
        if (gui.Button("Run")) RunProfile(Profiles[_newProfile]);
        gui.SameLine();
        if (gui.Button("Stop")) StopMotions();
        gui.SameLine();
        if (gui.Button("Home")) {
            foreach (var p in _allHeads ? _placements : _placements.Where(h => h.Id == _selectedPlacement)) {
                p.Motion = null;
                p.Yaw = p.Pitch = 0.0;
                p.Head!.Rotation = p.Rotation;
            }
        }
        gui.SameLine();
        if (gui.Button("Reset simulation")) _jobs.Enqueue(() => { Ctx.Commands.Invoke("hair.sim", new { reset = true }); return Task.CompletedTask; });
        foreach (var p in _placements.Where(h => h.Motion != null)) {
            gui.Text($"{p.Id}: {p.Motion!.Name} {Math.Min(p.MotionTime, p.Motion.Seconds):0.00} / {p.Motion.Seconds:0.00} s");
        }
        gui.Separator();
        if (gui.Combo("wind", ref _windPreset, WindPresetNames)) {
            var preset = WindPresets[_windPreset];
            _windSpeed = (float)preset.Speed;
            _gust = (float)preset.Gust;
            _gustHz = (float)preset.GustHz;
            _windSecondsLeft = preset.Seconds;
            SendWind();
        }
        bool windChanged = gui.SliderFloat("wind speed", ref _windSpeed, 0f, 25f, "%.1f m/s");
        windChanged |= gui.SliderFloat("wind direction", ref _windDirection, -180f, 180f, "%.0f deg");
        windChanged |= gui.SliderFloat("gusts", ref _gust, 0f, 1f, "%.2f");
        windChanged |= gui.SliderFloat("gust rate", ref _gustHz, 0.1f, 4f, "%.1f Hz");
        if (windChanged) {
            _windSecondsLeft = 0;
            SendWind();
        }
    }

    void DrawProps()
    {
        var gui = Ctx.Gui;
        gui.SliderFloat("prop radius", ref _propRadius, 0.02f, 0.15f, "%.3f m");
        Vec3 at = (Selected()?.Position ?? new Vec3(0f, 1.6f, 0f)) + new Vec3(0f, -0.05f, 0.3f);
        if (gui.Button("Add sphere")) _jobs.Enqueue(() => AddProp(PropKind.Sphere, at));
        gui.SameLine();
        if (gui.Button("Add capsule")) _jobs.Enqueue(() => AddProp(PropKind.Capsule, at));
        gui.SameLine();
        if (gui.Button("Add mesh cube")) _jobs.Enqueue(() => AddProp(PropKind.Cube, at));
        foreach (var q in _props.ToList()) {
            gui.Id($"prop{q.Id}", () =>
            {
                string role = q.Kind == PropKind.Cube ? "mesh collider" : q.Id == _activeProp ? "follows per substep" : "follows per frame";
                if (gui.Selectable($"{q.Id}: {q.Kind.ToString().ToLowerInvariant()} r {q.Radius * 100:0.#} cm ({role})", q.Id == _selectedProp)) {
                    _selectedProp = q.Id;
                    _selectedPlacement = 0;
                }
                if (q.Kind != PropKind.Cube && q.Id != _activeProp) {
                    gui.SameLine();
                    if (gui.Button("Per substep")) _activeProp = q.Id;   // the body entity (step S10e: switching is safe now)
                }
                gui.SameLine();
                if (gui.Button("Remove")) RemoveProp(q);
            });
        }
        if (_props.Any(q => q.Kind == PropKind.Cube) && _placements.FirstOrDefault(p => p.Instance != null) is { Instance: uint first }) {
            if (Ctx.Commands.TryInvoke("hair.mesh_collider", new { instance = first }, out var status)) {
                gui.Text($"mesh collider: {status.GetProperty("state").GetString()}");
            }
        }
    }

    void DrawSimulation()
    {
        var gui = Ctx.Gui;
        var commands = Ctx.Commands;
        if (gui.Checkbox("simulate", ref _simEnabled)) commands.Invoke("hair.sim", new { enabled = _simEnabled });
        bool pullChanged = gui.Checkbox("shape pull", ref _pull);
        gui.SameLine();
        pullChanged |= gui.SliderFloat("##pull", ref _pullCompliance, 0.0005f, 0.05f, "%.4f s^2", logarithmic: true);
        if (pullChanged) commands.Invoke("hair.sim", new { rod_shape_compliance = _pull ? (double)_pullCompliance : 0.0 });
        if (gui.Checkbox("physical air (drag)", ref _physicalAir)) commands.Invoke("hair.medium", new { drag = _physicalAir ? "physical" : "rate" });
        if (gui.Checkbox("guide contacts", ref _guideContacts)) commands.Invoke("hair.sim", new { guide_contacts = _guideContacts });
        if (gui.Checkbox("rod_guarded", ref _guarded)) commands.Invoke("hair.sim", new { rod_guarded = _guarded });
        if (gui.Checkbox("collective grid", ref _grid)) commands.Invoke("hair.sim", new { grid = _grid });
        if (gui.Checkbox("static friction (rod_stick)", ref _stick)) commands.Invoke("hair.sim", new { rod_stick = _stick });
        if (gui.SliderInt("substeps", ref _substeps, 1, 16)) commands.Invoke("hair.sim", new { substeps = (uint)_substeps });
        if (gui.Combo("debug view", ref _debugView, DebugViews)) {
            if (_debugView == 0) commands.Invoke("hair.debug", new { view = "off" });
            else {
                string metric = _debugView == 1 ? "speed" : _debugView == 2 ? "strain" : "contact";
                commands.Invoke("hair.debug", new { view = "guides", metric, scale = metric == "speed" ? 0.5 : metric == "strain" ? 0.05 : 1.0 });
            }
        }
    }

    void DrawMetrics()
    {
        var gui = Ctx.Gui;
        gui.Text($"hair passes {_hairGpuMs:0.00} ms GPU, Hair::Simulate {_simulateGpuMs:0.00} ms; {_steps} steps");
        gui.PlotLines("simulate ms", Ordered(_historyMs), 0f, Math.Max(2f, _historyMs.Max()), 40f);
        gui.PlotLines("fastest m/s", Ordered(_historySpeed), 0f, Math.Max(0.5f, _historySpeed.Max()), 40f);
        foreach (var m in _metrics) {
            var p = _placements.FirstOrDefault(x => x.Instance == m.Instance);
            string name = p != null ? $"{p.Id}: {p.Groom.Name}" : $"instance {m.Instance}";
            // A guide faster than 5 cm/s 3 s after the last motion, drag or wind lingers (a prop resting in the hair also
            // keeps it moving).
            bool lingering = p != null && Ctx.Time - _disturbedAt > 3.0 && m.SpeedMax > 0.05;
            gui.Text(lingering ? GuiColor.Red : GuiColor.White,
                $"{name}  fastest {m.SpeedMax:0.000} m/s, mean {m.SpeedMean * 1000:0.0} mm/s, strain p95 {m.StrainP95 * 100:0.00}%, stretch max {m.StretchMax * 100:0.0}%");
            gui.Text($"    guides {m.Guides} ({m.Sleeping} asleep), tier {m.Tier}, coverage {m.Coverage:0.000}, deviation {m.Deviation * 1000:0.0} mm{(lingering ? "  LINGERING" : "")}");
        }
    }

    float[] Ordered(float[] ring)
    {
        var values = new float[ring.Length];
        for (int k = 0; k < ring.Length; ++k) values[k] = ring[(_historyAt + k) % ring.Length];
        return values;
    }
}
