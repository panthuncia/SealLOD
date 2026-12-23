// Providers from a module outside the materials module (docs/material/Materials_Overhaul_Plan.md §11.4, OP8.3;
// Plugins/ExampleMaterialProviders): a Function provider (example.ripple), a world-planar resource view its own compute pass
// writes (example.wetness) and a named geometry stream (example.mask), each on one diffuse channel of providers.mtlx's
// M_providers (red, green, blue). Two spheres on the floor, both bound to it: mask_sphere.glb (left, with the attribute set
// "example.mask") and mask_sphere_twin.glb (right, without it). The demo runs with BR_DEMO_EXAMPLE_PROVIDERS=late, so the
// program first links with all three unbound and the library registers mid-run (example.providers {register: true}), which
// recompiles and rebinds it (ProviderDependents). Steps:
//   before    the library unregistered: every channel its default 0 (albedo 0.1 grey)
//   fallback  registered, the wetness producer off: red the ripple, green the view's fallback (0.5) on both spheres, blue the
//             mask on the left sphere only (the right one's mesh has no such stream: its default, and one missing pair reported)
//   wet       the producer on: green the module's texture, red and blue as in fallback
//   outside   the left sphere moved to (-0.6, 0.5, -3.6), outside the view's region (x, z in [-2, 2]) and past the ripple's radius
//             (3 m): red and green their defaults per sample (the accessors return false there), blue the mask
// Per step <dir>/<mode>/<step>/: raster surface and hdr at a deterministic frame, or path traced accumulation.dds; in raster also
// raw_defaults.bin, the provider defaults debug view (output type 80, materialDebug.hlsli MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS:
// magenta where a read took its default; the ripple's declaration is `marker`, so before the registration every sample is
// marked); <dir>/providers.json the example.providers and material.programs replies after each step. SARP
// scripts/materials_gate.py (check_providers) judges them.
//
//   set BR_DEMO_EXAMPLE_PROVIDERS=late
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/Providers.cs --script-exit
//
// Environment: PROVIDERS_DIR (default captures/providers), PROVIDERS_MODES (comma list of deferred_vsm, stochastic, pathtraced;
// default deferred_vsm), PROVIDERS_PT_SPP (default 64).
using System.IO;
using System.Linq;
using System.Text.Json;

[Scenario("providers", TimeoutSeconds = 60, Description = "Materials OP8.3: a module's function, view and stream providers, registered mid-run.")]
public sealed class Providers : Scenario
{
    static readonly string[] Spheres = { "mask_sphere", "mask_sphere_twin" };
    static readonly (float x, float y, float z) OutsidePosition = (-0.6f, 0.5f, -3.6f);
    const uint ProviderDefaultsOutput = 80u; // OutputTypes.h MATERIAL_PROVIDER_DEFAULTS

    public override async Task Run(ScenarioContext ctx)
    {
        string here = ctx.ScenarioDirectory;
        string file = Path.Combine(here, "providers.mtlx");
        string root = Path.GetFullPath(Environment.GetEnvironmentVariable("PROVIDERS_DIR") ?? "captures/providers");
        string[] modes = (Environment.GetEnvironmentVariable("PROVIDERS_MODES") ?? "deferred_vsm").Split(',', StringSplitOptions.RemoveEmptyEntries);
        foreach (var m in modes) {
            if (m is not ("deferred_vsm" or "stochastic" or "pathtraced")) throw new ArgumentException($"unknown PROVIDERS_MODES entry '{m}'");
        }
        if (modes.Length != 1) throw new ArgumentException("PROVIDERS_MODES takes one mode: the library registers once per launch");
        uint spp = uint.TryParse(Environment.GetEnvironmentVariable("PROVIDERS_PT_SPP"), out var n) && n > 0 ? n : 64u;
        var initial = ctx.Commands.Invoke("example.providers");
        if (initial.GetProperty("registered").GetBoolean()) throw new InvalidOperationException("the example providers are registered already: run with BR_DEMO_EXAMPLE_PROVIDERS=late");

        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model> { scene.Instantiate(Path.Combine(here, "floor.glb")) };
        for (int i = 0; i < Spheres.Length; i++) {
            models.Add(scene.Instantiate(Path.Combine(here, Spheres[i] + ".glb"), position: ((i - 0.5) * 1.2, 0.5, 0.0), name: Spheres[i]));
        }
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        ctx.Camera.Fov(40).LookAt(eye: (0, 1.3, 3.4), target: (0, 0.45, 0.0));
        Directory.CreateDirectory(root);
        // The content path binds the loaded materials to programs of their own: let those land first.
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            if (stats.GetProperty("pending_rows").GetInt32() == 0 && stats.GetProperty("live_rows").GetInt32() >= Spheres.Length + 1) break;
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException("the content programs did not go live");
            await ctx.NextFrame();
        }

        string mode = modes[0];
        ctx.Settings.Set("enablePathTracing", mode == "pathtraced");
        ctx.Settings.Set("pathTracingAccumulate", mode == "pathtraced");
        ctx.Settings.Set("pathTracingSampleLimit", mode == "pathtraced" ? spp : 0u);
        ctx.Settings.Set("enableStochasticLighting", mode == "stochastic");
        s_pathTracedSpp = mode == "pathtraced" ? spp : 0u;
        string dir = Path.Combine(root, mode);
        var report = new Dictionary<string, object>();

        // The library unregistered: the program links with all three names unbound (their defaults).
        ctx.Commands.Invoke("example.providers", new { wetness = false, phase = 0.0 });
        foreach (var s in Spheres) ctx.Commands.Invoke("material.program", new { material = s, file, name = "M_providers" });
        await WaitLive(ctx, 0);
        await Capture(ctx, Path.Combine(dir, "before"), $"{mode}: before the library registers");
        report["before"] = Snapshot(ctx);

        // Registered mid-run: both bindings recompile and rebind; the producer stays off (the view reads its fallback).
        ctx.Commands.Invoke("example.providers", new { register = true });
        await WaitLive(ctx, Spheres.Length);
        await Capture(ctx, Path.Combine(dir, "fallback"), $"{mode}: registered, the wetness producer off");
        report["fallback"] = Snapshot(ctx);

        ctx.Commands.Invoke("example.providers", new { wetness = true });
        await ctx.Frames(5);
        await Capture(ctx, Path.Combine(dir, "wet"), $"{mode}: the wetness producer on");
        report["wet"] = Snapshot(ctx);

        // A sample outside the view's region and past the ripple's radius: both read their defaults there.
        models[1].At(OutsidePosition.x, OutsidePosition.y, OutsidePosition.z);
        await ctx.Frames(5);
        await Capture(ctx, Path.Combine(dir, "outside"), $"{mode}: the left sphere outside the view's region");
        report["outside"] = Snapshot(ctx);
        File.WriteAllText(Path.Combine(root, "providers.json"), JsonSerializer.Serialize(report));
        ctx.Log($"providers: captured ({mode}); {JsonSerializer.Serialize(report)}");
    }

    static Dictionary<string, object> Snapshot(ScenarioContext ctx) => new()
    {
        ["providers"] = JsonSerializer.Deserialize<JsonElement>(ctx.Commands.Invoke("example.providers").GetRawText()),
        ["programs"] = JsonSerializer.Deserialize<JsonElement>(ctx.Commands.Invoke("material.programs").GetRawText()),
    };

    // The bindings go live when their bins do; after a registration, once the listener has rebound `rebinds` of them.
    static async Task WaitLive(ScenarioContext ctx, int rebinds)
    {
        await ctx.Frames(10);
        double waitStart = ctx.TimeoutTime;
        while (true) {
            var stats = ctx.Commands.Invoke("material.programs");
            var providers = ctx.Commands.Invoke("example.providers");
            int pending = stats.GetProperty("pending_rows").GetInt32();
            ulong rebound = providers.GetProperty("script_rebinds").GetUInt64();
            if (pending == 0 && rebound >= (ulong)rebinds) { ctx.Log($"providers: live ({stats.GetProperty("live_rows").GetInt32()} rows, {rebound} rebinds)"); break; }
            if (ctx.TimeoutTime - waitStart > 20.0) throw new TimeoutException($"the programs did not go live: {pending} pending, {rebound} rebinds");
            await ctx.NextFrame();
        }
    }

    static uint s_pathTracedSpp;

    // The frames the averaged hdr_pre_upscale capture takes (CS3d; MATERIALS_PRE_UPSCALE_FRAMES overrides it), at most the 30 the
    // deterministic mode runs before the capture frame.
    static uint PreUpscaleFrames() =>
        Math.Min(uint.TryParse(Environment.GetEnvironmentVariable("MATERIALS_PRE_UPSCALE_FRAMES"), out var frames) && frames > 0 ? frames : 16u, 30u);

    static async Task Capture(ScenarioContext ctx, string directory, string what)
    {
        await ctx.Frames(10);
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        if (s_pathTracedSpp != 0u) {
            // A fresh accumulation of the step's scene (see ProgramInstance.cs).
            ctx.Settings.Set("pathTracingAccumulate", false);
            await WaitForAccumulating(ctx, false);
            ctx.Settings.Set("pathTracingAccumulate", true);
            await WaitForAccumulating(ctx, true);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "accumulation.dds"), target = "accumulation",
                spp = s_pathTracedSpp }, TimeSpan.FromSeconds(30));
        } else {
            var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
            ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + 63) / 64 * 64;
            // The HDR before the upscaler, which the gate judges against path tracing, is the mean of PreUpscaleFrames()
            // consecutive frames ending at the same one, all in deterministic mode: the per-frame noise the upscaler's history would
            // hide averages out (CS3d). Ending there keeps the mode's window as it was (a longer one delays the next step's shadows).
            var main = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "{target}.bin"), targets = new[] { "surface", "hdr" },
                at_frame = atFrame, timeout_seconds = 20.0 });
            var preUpscale = ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "hdr_pre_upscale.bin"), target = "hdr_pre_upscale",
                frames = PreUpscaleFrames(), average = true, at_frame = atFrame + 1 - PreUpscaleFrames(), timeout_seconds = 20.0 });
            await Task.WhenAll(main, preUpscale);
            ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
            // The provider defaults view: the evaluation's debug variant writes it (raster only).
            ctx.Settings.Set("outputType", ProviderDefaultsOutput);
            await ctx.Frames(10);
            await ctx.WaitUntilStable();
            await ctx.Frames(10);
            await ctx.Commands.RunJob("capture.hdr", new { path = Path.Combine(directory, "raw_defaults.bin"), target = "raw:Builtin::DebugVisualization",
                timeout_seconds = 20.0 });
            ctx.Settings.Set("outputType", 0u);
            await ctx.Frames(5);
        }
        ctx.Log($"providers: {what} captured to {directory}");
    }

    static async Task WaitForAccumulating(ScenarioContext ctx, bool accumulating)
    {
        for (int frame = 0; frame < 600; frame++) {
            await ctx.NextFrame();
            var state = ctx.Commands.Invoke("pathtracing.get");
            if (state.GetProperty("accumulating").GetBoolean() == accumulating
                && (!accumulating || state.GetProperty("accumulated_frames").GetUInt64() < 16)) return;
        }
        throw new TimeoutException($"path tracing accumulation did not become {(accumulating ? "active" : "inactive")}");
    }
}
