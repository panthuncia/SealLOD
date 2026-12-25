// The glTF material baselines (docs/material/Slab_Implementation_Plan.md P0.1, P0.3): the fixture rows under a sun and the
// sky, captured in each lighting path, twice each so the A/A pairs set the comparison tolerances (P0.6).
//
//   python Scripting/Scenarios/Materials/make_fixtures.py        (once: the fixtures are generated, not committed)
//   set BASICRENDERER_DEMO_DEFAULT_LIGHT=0                        (required: the demo's own sun would add to every setup)
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/MaterialBaselines.cs --script-exit
//
// Environment: SLAB_BASELINE_DIR (default captures/material_baselines), SLAB_BASELINE_LIGHTING (one of sky_sun, the default;
// furnace: the spheres alone, 3 m apart, in a uniform environment of radiance 1 with no sun; sun_only: the sky_sun layout
// under the sun with a black environment; disc: that layout without the sun, lit by make_fixtures.py's disc.hdr, a sun
// disc inside the environment map), SLAB_BASELINE_MODES (comma list, default all of deferred_noshadow, deferred_vsm,
// stochastic, pathtraced), SLAB_BASELINE_PT_SPP (default 256), SLAB_BASELINE_REFLECTIONS=1 (ray-traced reflections in the raster
// modes), SLAB_BASELINE_EXACT=1 (raster captures in renderer.deterministic at a named frame, so launches of one build give equal
// images: the bit-identity gates), SLAB_BASELINE_EXACT_ALIGN (default 64: the named frame is the next multiple of it at least 30
// frames on; the AVBOIT fit and temporal effects depend on how many frames ran, so launches compared against each other should
// capture at equal frames: 1024 puts launches whose load times differ by a few hundred frames on the same frame, which each
// capture's sidecar records), and SLAB_BR_REVISION / SLAB_SARP_REVISION, copied into
// every capture's sidecar. Per mode and repeat N the directory gets <lighting>/<mode>/<N>/{raw_sarp.surface.*.bin, hdr.bin}
// (pathtraced: accumulation.dds) and a .capture.json sidecar. The furnace and black environments are copied from
// make_fixtures.py's output into the renderer's textures/environment folder.
// Compare with scripts/material_image_compare.py.
//
// SLAB_BASELINE_SCENE picks the layout (lighting as above, captures under <scene>_<lighting>/ except the default):
//   fixtures  the default: the roughness rows, coloured sphere, emissive panel, glass pair and masked card on the floor;
//   layered   red_dielectric then the USD OpenPBR coat, textured-coat, tinted rough coat and fuzz spheres in a row (the
//             coat/fuzz paths);
//   sheets    furnace lighting only: glass_red 0.3 m in front of glass_green, half overlapping, nothing else, so every
//             pixel is background 1, one sheet over it, or both (P4.6's compositing check). Needs BR_DEMO_CLOD_ALPHA=1, or
//             BLEND draws are left out. A single sheet is 1 - C + C x its radiance; the overlap is the red sheet over the
//             green one (Porter-Duff over: AVBOIT's slices span the fitted transparent depth range, BF-24);
//   gltfcoat  red_dielectric then its glTF clearcoat twins, clear and rough (layered materials the path tracer can trace:
//             it has no assemblies, which the USD spheres are);
//   gltfext   the glTF KHR_materials_* lowering (P5.2), two rows: red_dielectric, the clear coat over a bumpy base, sheen and
//             transmission in front; ior 1, ior 2.4, specularFactor 0 and a tinted specular behind, the unlit panel at the back;
//   glint     glints (P5b.2): metal_r40, then the sparse, dense and coated glint spheres (ORG_materials_glint) in a row, close
//             enough that the sparse sphere's glints resolve; the dense one should match metal_r40;
//   kinds     a registered closure kind (P5b.5): clay_sphere, then the two ORG_materials_kind EXTERNAL_DIFFUSE spheres in a row.
//             The demo registers the kind at startup (in a host that does not, they render as clay_sphere);
//   usdpreview  UsdPreviewSurface inputs (P5.3): red_dielectric, the clearcoat, specular-workflow and ior 1 spheres, and the
//             checker panel through a UsdTransform2d (45 degrees, scale 2) behind them (raster only: USD does not trace);
//   hero      sparse hero: a 9 x 7 grid of the simple glTF spheres with the three layered USD spheres among them, the camera
//             orbiting while profiled (common-case cost);
//   stress    the fullscreen stress: stress_panel.usda (coat with a textured weight, and fuzz) filling the view (worst case);
//   skyrimpbr the fullscreen Community Shaders PBR panel (OP11.5b): skyrim_library/pbr_panel.usda, stress's place and view;
//   displacement  Reyes displacement through programs (OP6.4): displaced_panel.usda and displaced_checker_panel.usda (equal
//             displacement slices, so one displacement case) upright on the floor, seen at an angle. Reyes on, the object
//             displacement scale 1 (the default 500 is for Skyrim units), VSM raster mode Reyes. Needs BR_TEST_REYES_ANY_HEIGHT=1
//             (a displaced USD material's own height map is its object Reyes atlas) and BR_DEMO_TERRAIN_RVT=1 (Reyes reads the
//             terrain RVT's resources). Captures wait until both panels displace through their program (material.programs'
//             displacement_live_rows). USD does not path trace: raster modes only;
//   coverage  one masked card on the floor, its shadow falling in front of it (OP6.1): SLAB_COVERAGE_CARD picks the file
//             (default masked_card_uv1.glb, coverage on UV set 1; masked_card_uv1_twin.glb is the same card with those UVs as
//             set 0). The two must capture alike in every mode: raster, VSM shadows, stochastic and path-traced rays.
//             SLAB_COVERAGE_PROGRAM names a MaterialX document (a path, or a file in Plugins/Materials/fixtures/mtlx) whose
//             first material is bound to the card through material.program after load, e.g. baked_coverage.mtlx (class 2,
//             OP6.2b: the demo bakes its coverage into a mask before the bind, written to <SLAB_BASELINE_DIR>/coverage_mask.pgm)
//             or programmable_coverage.mtlx (class 3, OP6.3b: the rasterizers run its coverage; material time held at 0).
//             SLAB_COVERAGE_SOFTWARE=1 sends the card's clusters to the software rasterizer after the bind.
//             SLAB_COVERAGE_LIVE=1 waits after the bind until a material row tests coverage through its program (class 3:
//             the coverage buckets go live some frames after the bind, and the card shows its glTF coverage until then).
//             SLAB_COVERAGE_KEYS=1 waits after the bind until a material row draws with its program's raster key (OP6.5:
//             keys_card.glb, opaque and one-sided, under a masked two-sided program; the key bucket goes live some frames after
//             the bind). A build without key_live_rows (the gate's pre side) does not wait.
//             SLAB_COVERAGE_EXTRA_CASES=N binds N more programmable coverage programs to the card before the bind, so the
//             coverage dispatch has N more cases (D175's case-count cost; the gate's coverage-cN cost cases).
//             SLAB_COVERAGE_CLOSE=1 puts the camera 0.65 m in front of the card, which then fills the view's height (the
//             coverage cost runs, OP6.3d).
//             SLAB_OVERLAY_WEIGHT=<w> opts the card into the demo's overlay source demo.ground (OP7.1, material.overlay:
//             constant ramp, weight w), for the compose step's cost.
//
// SLAB_BASELINE_PROFILE=1 times the modes instead of capturing them (P0.4): per mode, one profile.run labelled
// "<lighting>/<mode>" (raster modes only), waited for to the end. Needs --sampling-config config/slab_baseline_sampling.json and
// --sampling-control-pipe <any name> (without a pipe, one experiment starts at launch and closes the demo when it ends);
// the experiments land in that config's database. The path traced mode is profiled only with SLAB_BASELINE_PROFILE_PT=1 (a config
// whose passes are all optional): it traces one sample a frame, without a sample limit.
//
// SLAB_BASELINE_HOLD=<frame> holds the first mode, settled, until that frame and ends without capturing: an NVPerf capture that
// starts late enough (BASICRENDERER_NVPERF_START_FRAME, some 60 frames before it) then reads the mode's own passes.

using System.IO;
using System.Linq;

[Scenario("material-baselines", TimeoutSeconds = 60, Description = "Slab plan P0.3: glTF fixtures captured in every lighting path, twice.")]
public sealed class MaterialBaselines : Scenario
{
    static readonly int[] Roughness = { 5, 20, 40, 60, 80, 100 };

    sealed record Mode(string Name, bool Shadows, bool Stochastic, bool PathTraced, bool OnlyWhenSelected = false);

    // deferred_vsm first, as the baselines were taken; deferred_vsm_again checks that shadows come back after the toggle (BF-15,
    // no longer reproduced 2026-12-08).
    static readonly Mode[] Modes =
    {
        new("deferred_vsm", Shadows: true, Stochastic: false, PathTraced: false),
        new("deferred_noshadow", Shadows: false, Stochastic: false, PathTraced: false),
        // Shadows back on after deferred_noshadow: must match deferred_vsm (BF-15). Only when SLAB_BASELINE_MODES names it.
        new("deferred_vsm_again", Shadows: true, Stochastic: false, PathTraced: false, OnlyWhenSelected: true),
        new("stochastic", Shadows: true, Stochastic: true, PathTraced: false),
        new("pathtraced", Shadows: true, Stochastic: false, PathTraced: true),
    };

    public override async Task Run(ScenarioContext ctx)
    {
        string root = Environment.GetEnvironmentVariable("SLAB_BASELINE_DIR") ?? "captures/material_baselines";
        var selected = (Environment.GetEnvironmentVariable("SLAB_BASELINE_MODES") ?? "")
            .Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        // SLAB_BASELINE_TARGETS="raw:<resource>,...": more capture.hdr targets beside the surface and hdr (raster modes).
        var extraTargets = (Environment.GetEnvironmentVariable("SLAB_BASELINE_TARGETS") ?? "")
            .Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        int spp = int.TryParse(Environment.GetEnvironmentVariable("SLAB_BASELINE_PT_SPP"), out var n) ? n : 256;
        bool profile = Environment.GetEnvironmentVariable("SLAB_BASELINE_PROFILE") == "1";
        bool exact = Environment.GetEnvironmentVariable("SLAB_BASELINE_EXACT") == "1";
        ulong exactAlign = ulong.TryParse(Environment.GetEnvironmentVariable("SLAB_BASELINE_EXACT_ALIGN"), out var align) && align > 0 ? align : 64;
        // The profiler's readiness counts the overlapped scene update as pending work, and with overlap on it is in flight
        // whenever readiness is sampled; scene updates are CPU work, so the GPU timings do not change without it.
        if (profile) ctx.Settings.Set("enableSceneRenderOverlap", false);

        string lighting = Environment.GetEnvironmentVariable("SLAB_BASELINE_LIGHTING") is { Length: > 0 } l ? l : "sky_sun";
        if (lighting is not ("sky_sun" or "furnace" or "sun_only" or "disc")) throw new ArgumentException($"unknown SLAB_BASELINE_LIGHTING '{lighting}'");
        string layout = Environment.GetEnvironmentVariable("SLAB_BASELINE_SCENE") is { Length: > 0 } sc ? sc : "fixtures";
        if (layout is not ("fixtures" or "layered" or "gltfcoat" or "gltfext" or "glint" or "kinds" or "usdpreview" or "sheets" or "hero" or "stress" or "skyrimpbr" or "coverage" or "displacement")) throw new ArgumentException($"unknown SLAB_BASELINE_SCENE '{layout}'");
        root = Path.Combine(root, layout == "fixtures" ? lighting : $"{layout}_{lighting}");
        bool furnace = lighting == "furnace";
        if (furnace && layout is not ("fixtures" or "sheets")) throw new ArgumentException("the furnace has its own layout: leave SLAB_BASELINE_SCENE unset (or sheets)");
        if (layout == "sheets" && !furnace) throw new ArgumentException("sheets needs SLAB_BASELINE_LIGHTING=furnace: the check needs a uniform background");

        var scene = ctx.Scene;
        // Travels toward the camera (+Z), so each sphere's shadow falls in front of it on the floor. A sun travelling away (-Z)
        // hid every shadow behind its own sphere, and shadowed and unshadowed captures matched (BF-5).
        if (lighting is "sky_sun" or "sun_only") scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        var models = new List<Model>();
        if (layout == "sheets") {
            models.Add(scene.Instantiate("glass_red.glb", position: (-0.3, 0.0, 0.0)));
            models.Add(scene.Instantiate("glass_green.glb", position: (0.3, 0.0, -0.3)));
        } else if (furnace) {
            // Spheres only, far enough apart that each sees almost the whole environment (a neighbour subtends under 0.1 sr).
            for (int i = 0; i < Roughness.Length; i++) {
                double x = (i - (Roughness.Length - 1) / 2.0) * 3.0;
                models.Add(scene.Instantiate($"dielectric_r{Roughness[i]:00}.glb", position: (x, 0.5, 0.0)));
                models.Add(scene.Instantiate($"metal_r{Roughness[i]:00}.glb", position: (x, 0.5, -3.0)));
            }
            models.Add(scene.Instantiate("red_dielectric.glb", position: (0.0, 0.5, 3.0)));
            // Its clearcoat twins (glTF, so the path tracer traces them): the path tracer integrates the slab surface the
            // deferred pass approximates in closed form.
            models.Add(scene.Instantiate("coat_sphere_gltf.glb", position: (-3.0, 0.5, 3.0)));
            models.Add(scene.Instantiate("coat_rough_sphere_gltf.glb", position: (3.0, 0.5, 3.0)));
        } else if (layout == "layered") {
            models.Add(scene.Instantiate("floor.glb"));
            string[] row = { "red_dielectric.glb", "coat_sphere.usda", "coat_textured_sphere.usda", "coat_tinted_sphere.usda", "fuzz_sphere.usda" };
            for (int i = 0; i < row.Length; i++) models.Add(scene.Instantiate(row[i], position: ((i - 0.5 * (row.Length - 1)) * 1.3, 0.5, 0.0)));
        } else if (layout == "gltfcoat") {
            models.Add(scene.Instantiate("floor.glb"));
            string[] row = { "red_dielectric.glb", "coat_sphere_gltf.glb", "coat_rough_sphere_gltf.glb" };
            for (int i = 0; i < row.Length; i++) models.Add(scene.Instantiate(row[i], position: ((i - 0.5 * (row.Length - 1)) * 1.3, 0.5, 0.0)));
        } else if (layout == "gltfext") {
            models.Add(scene.Instantiate("floor.glb"));
            string[] front = { "red_dielectric.glb", "coat_bumpy_sphere_gltf.glb", "sheen_sphere.glb", "transmission_sphere.glb" };
            string[] back = { "ior_one_sphere.glb", "ior_diamond_sphere.glb", "specular_off_sphere.glb", "specular_tint_sphere.glb" };
            for (int i = 0; i < front.Length; i++) models.Add(scene.Instantiate(front[i], position: ((i - 1.5) * 1.3, 0.5, 0.6)));
            for (int i = 0; i < back.Length; i++) models.Add(scene.Instantiate(back[i], position: ((i - 1.5) * 1.3, 0.5, -0.8)));
            models.Add(scene.Instantiate("unlit_panel.glb", position: (0.0, 0.0, -2.2)));
        } else if (layout == "glint") {
            models.Add(scene.Instantiate("floor.glb"));
            string[] row = { "metal_r40.glb", "glint_sphere.glb", "glint_dense_sphere.glb", "glint_coat_sphere.glb" };
            for (int i = 0; i < row.Length; i++) models.Add(scene.Instantiate(row[i], position: ((i - 1.5) * 1.2, 0.5, 0.0)));
        } else if (layout == "kinds") {
            models.Add(scene.Instantiate("floor.glb"));
            string[] row = { "clay_sphere.glb", "kind_clay_sphere.glb", "kind_tinted_sphere.glb" };
            for (int i = 0; i < row.Length; i++) models.Add(scene.Instantiate(row[i], position: ((i - 1.0) * 1.2, 0.5, 0.0)));
        } else if (layout == "usdpreview") {
            models.Add(scene.Instantiate("floor.glb"));
            string[] row = { "red_dielectric.glb", "preview_coat_sphere.usda", "preview_specular_sphere.usda", "preview_ior_one_sphere.usda" };
            for (int i = 0; i < row.Length; i++) models.Add(scene.Instantiate(row[i], position: ((i - 1.5) * 1.3, 0.5, 0.0)));
            models.Add(scene.Instantiate("preview_transform_panel.usda", position: (0.0, 0.0, -1.6)));
        } else if (layout == "hero") {
            models.Add(scene.Instantiate("floor.glb"));
            var simple = new List<string>();
            foreach (int r in Roughness) { simple.Add($"dielectric_r{r:00}.glb"); simple.Add($"metal_r{r:00}.glb"); }
            simple.Add("red_dielectric.glb");
            // Three layered materials among 60 simple ones: the cells (2, 3), (4, 1) and (6, 5).
            var layered = new Dictionary<(int, int), string> {
                [(2, 3)] = "coat_sphere.usda", [(4, 1)] = "coat_textured_sphere.usda", [(6, 5)] = "fuzz_sphere.usda" };
            for (int gx = 0; gx < 9; gx++) {
                for (int gz = 0; gz < 7; gz++) {
                    string file = layered.TryGetValue((gx, gz), out var f) ? f : simple[(gx * 7 + gz) % simple.Count];
                    models.Add(scene.Instantiate(file, position: ((gx - 4) * 1.1, 0.5, (gz - 3) * 1.1)));
                }
            }
        } else if (layout == "coverage") {
            models.Add(scene.Instantiate("floor.glb"));
            string card = Environment.GetEnvironmentVariable("SLAB_COVERAGE_CARD") is { Length: > 0 } c ? c : "masked_card_uv1.glb";
            if (Environment.GetEnvironmentVariable("SLAB_OVERLAY_WEIGHT") is { Length: > 0 }) models.Add(scene.Instantiate(card, position: (0.0, 0.0, 0.0), name: "overlay_card"));
            else models.Add(scene.Instantiate(card, position: (0.0, 0.0, 0.0)));
        } else if (layout == "stress") {
            models.Add(scene.Instantiate("floor.glb"));
            models.Add(scene.Instantiate("stress_panel.usda", position: (0.0, 0.0, 0.0)));
        } else if (layout == "skyrimpbr") {
            models.Add(scene.Instantiate("floor.glb"));
            models.Add(scene.Instantiate(Path.Combine("skyrim_library", "pbr_panel.usda"), position: (0.0, 0.0, 0.0)));
        } else if (layout == "displacement") {
            ctx.Settings.Set("clodDisableReyesRasterization", false);
            ctx.Settings.Set("objectReyesDisplacementScale", 1.0f);
            // clodVsmRasterMode takes an integer through settings.set (2: Reyes); ctx.Settings.Set rejects the enum.
            ctx.Commands.Invoke("settings.set", new { values = new Dictionary<string, object> { ["clodVsmRasterMode"] = 2 } });
            await ctx.Frames(10);
            models.Add(scene.Instantiate("floor.glb"));
            // SLAB_DISPLACED_NETWORK=1: the first panel's material as a UsdShade network; the images are to agree.
            string panel = Environment.GetEnvironmentVariable("SLAB_DISPLACED_NETWORK") == "1" ? "displaced_network_panel.usda" : "displaced_panel.usda";
            models.Add(scene.Instantiate(panel, position: (-0.6, 0.0, 0.0)));
            models.Add(scene.Instantiate("displaced_checker_panel.usda", position: (0.6, 0.0, 0.0)));
        } else {
            models.Add(scene.Instantiate("floor.glb"));
            for (int i = 0; i < Roughness.Length; i++) {
                double x = (i - (Roughness.Length - 1) / 2.0) * 1.3;
                models.Add(scene.Instantiate($"dielectric_r{Roughness[i]:00}.glb", position: (x, 0.5, 0.0)));
                models.Add(scene.Instantiate($"metal_r{Roughness[i]:00}.glb", position: (x, 0.5, -1.4)));
            }
            models.Add(scene.Instantiate("red_dielectric.glb", position: (-3.9, 0.5, 1.4)));
            models.Add(scene.Instantiate("emissive_panel.glb", position: (-3.6, 0.0, -3.4)));
            models.Add(scene.Instantiate("glass_red.glb", position: (-0.3, 0.0, -3.2)));
            models.Add(scene.Instantiate("glass_green.glb", position: (0.3, 0.0, -3.5)));
            models.Add(scene.Instantiate("masked_card.glb", position: (3.6, 0.0, -3.4)));
        }
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        if (layout == "coverage" && Environment.GetEnvironmentVariable("SLAB_OVERLAY_WEIGHT") is { Length: > 0 } overlayWeight) {
            var opted = ctx.Commands.Invoke("material.overlay", new
            {
                @object = "overlay_card", source = "demo.ground", ramp = "constant", weight = double.Parse(overlayWeight, System.Globalization.CultureInfo.InvariantCulture),
                source_a = new[] { 0.0, 0.8, 1.0 }, source_b = new[] { 0.35, 0.25, 0.15 },
            });
            ctx.Log($"overlay: {opted}");
        }
        if (layout == "coverage" && Environment.GetEnvironmentVariable("SLAB_COVERAGE_PROGRAM") is { Length: > 0 } program) {
            string document = File.Exists(program) ? Path.GetFullPath(program)
                : Path.GetFullPath(Path.Combine(ctx.ScenarioDirectory, "..", "..", "..", "Plugins", "Materials", "fixtures", "mtlx", program));
            string card = Environment.GetEnvironmentVariable("SLAB_COVERAGE_CARD") is { Length: > 0 } c ? c : "masked_card_uv1.glb";
            Directory.CreateDirectory(Path.GetFullPath(root));
            // SLAB_COVERAGE_EXTRA_CASES=N (D175): N more programmable coverage programs join the coverage dispatch before the bind,
            // so the dispatch's case count can be measured. Each is programmable_coverage.mtlx with its field passed through k
            // added zeros (k = 1..N; the zero is a row constant, so each is a distinct program of about the same cost), bound to the
            // card and replaced by the next; the store keeps every case.
            if (Environment.GetEnvironmentVariable("SLAB_COVERAGE_EXTRA_CASES") is { Length: > 0 } extraText && int.Parse(extraText) is > 0 and var extra) {
                string fixture = Path.GetFullPath(Path.Combine(ctx.ScenarioDirectory, "..", "..", "..", "Plugins", "Materials", "fixtures", "mtlx",
                    "programmable_coverage.mtlx"));
                string text = File.ReadAllText(fixture);
                string variants = Path.GetFullPath(Path.Combine(root, "coverage_cases"));
                Directory.CreateDirectory(variants);
                for (int k = 1; k <= extra; ++k) {
                    var chain = new System.Text.StringBuilder();
                    for (int i = 1; i <= k; ++i)
                        chain.Append($"    <add name=\"field_{i}\" type=\"float\">\n      <input name=\"in1\" type=\"float\" nodename=\"{(i == 1 ? "field" : $"field_{i - 1}")}\" />\n" +
                                     "      <input name=\"in2\" type=\"float\" value=\"0.0\" />\n    </add>\n");
                    string variant = text.Replace("    <time name=\"t\"", chain + "    <time name=\"t\"")
                        .Replace("<input name=\"value1\" type=\"float\" nodename=\"field\" />", $"<input name=\"value1\" type=\"float\" nodename=\"field_{k}\" />");
                    string file = Path.Combine(variants, $"coverage_case_{k}.mtlx");
                    File.WriteAllText(file, variant);
                    ctx.Commands.Invoke("material.program", new { material = Path.GetFileNameWithoutExtension(card), file });
                }
                ctx.Log($"coverage cases: {extra} extra programmable coverage programs bound before the measured one");
            }
            var bound = ctx.Commands.Invoke("material.program", new
            {
                material = Path.GetFileNameWithoutExtension(card), file = document, mask_out = Path.GetFullPath(Path.Combine(root, "coverage_mask.pgm")),
            });
            ctx.Log($"coverage program: {bound}");
            // A coverage that reads time (programmable_coverage.mtlx, class 3) captures at a held time: 0 puts its moving
            // threshold mid-range, so the card is part dissolved.
            ctx.Commands.Invoke("material.time", new { seconds = 0.0 });
            // SLAB_COVERAGE_SOFTWARE=1: clusters up to 1500 pixels across to the software rasterizer, the visibility buffer's
            // and the virtual shadow map's: the card's, not the floor's (all of it in software runs at a few frames a second),
            // so the capture shows the software path's coverage.
            if (Environment.GetEnvironmentVariable("SLAB_COVERAGE_SOFTWARE") == "1")
                ctx.Commands.Invoke("settings.set", new
                {
                    values = new Dictionary<string, object>
                    {
                        ["clodSoftwareRasterDiameterThreshold"] = 1500, ["clodVirtualShadowSoftwareRasterDiameterThreshold"] = 1500,
                    },
                });
            if (Environment.GetEnvironmentVariable("SLAB_COVERAGE_LIVE") == "1") await WaitForCoverageLive(ctx);
            if (Environment.GetEnvironmentVariable("SLAB_COVERAGE_KEYS") == "1") await WaitForProgramsCount(ctx, "key_live_rows", "draws with its program's raster key");
            await ctx.Frames(30);
        }

        if (layout == "sheets") ctx.Camera.Fov(55).LookAt(eye: (0, 0.6, 3.0), target: (0, 0.6, 0.0));
        else if (furnace) ctx.Camera.Fov(55).LookAt(eye: (0, 6.0, 15.0), target: (0, 0.3, -0.5));
        else if (layout == "usdpreview") ctx.Camera.Fov(55).LookAt(eye: (0, 2.0, 4.2), target: (0, 0.5, -0.6));
        else if (layout is "glint" or "kinds") ctx.Camera.Fov(55).LookAt(eye: (0, 1.3, 3.2), target: (0, 0.45, 0.0));
        else if (layout == "coverage" && Environment.GetEnvironmentVariable("SLAB_COVERAGE_CLOSE") == "1")
            ctx.Camera.Fov(55).LookAt(eye: (0.0, 0.6, 0.65), target: (0.0, 0.6, 0.0));
        else if (layout == "coverage") ctx.Camera.Fov(55).LookAt(eye: (0.3, 1.5, 2.8), target: (-0.2, 0.4, 0.4));
        else if (layout == "gltfext") ctx.Camera.Fov(55).LookAt(eye: (0, 2.4, 5.0), target: (0, 0.4, -0.6));
        else if (layout is "layered" or "gltfcoat") ctx.Camera.Fov(55).LookAt(eye: (0, 2.0, 4.0), target: (0, 0.4, 0.0));
        else if (layout == "hero") HeroCamera(ctx, 0.0);
        // The panel is 4 x 2.5 m; from 2 m at 55 degrees the view is 2.08 m tall, so the panel overfills it.
        else if (layout is "stress" or "skyrimpbr") ctx.Camera.Fov(55).LookAt(eye: (0, 1.25, 2.0), target: (0, 1.25, 0.0));
        else if (layout == "displacement") ctx.Camera.Fov(55).LookAt(eye: (1.4, 1.1, 2.0), target: (0.0, 0.45, 0.0));
        else ctx.Camera.Fov(55).LookAt(eye: (0, 4.2, 6.5), target: (0, 0.2, -1.6));
        await ctx.WaitUntilStable();
        if (lighting != "sky_sun") {
            // After the start-up builds have settled: switching during them failed a graph rebuild (2026-12-07, "Binding
            // replacement requires a structural alias edit").
            string environment = furnace ? "furnace" : lighting == "disc" ? "disc" : "black";
            string target = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "textures", "environment", environment + ".hdr");
            File.Copy(Path.Combine(ctx.ScenarioDirectory, environment + ".hdr"), target, overwrite: true);
            scene.Environment(environment);
            await ctx.Frames(30);
            await ctx.WaitUntilStable();
        }

        var revisions = new
        {
            basicrenderer = Environment.GetEnvironmentVariable("SLAB_BR_REVISION"),
            sarp = Environment.GetEnvironmentVariable("SLAB_SARP_REVISION"),
        };
        foreach (var mode in Modes) {
            if ((selected.Length > 0 || mode.OnlyWhenSelected) && !selected.Contains(mode.Name)) continue;
            // The sampling config's required passes (pixel list, material evaluation) do not run when path traced, so its
            // experiment never collects a sample; path-traced material cost is inside PathTracePass and needs its own config.
            bool profilePathTraced = Environment.GetEnvironmentVariable("SLAB_BASELINE_PROFILE_PT") == "1";
            if (profile && mode.PathTraced && !profilePathTraced) continue;
            ctx.Settings.Set("enableShadows", mode.Shadows);
            // SLAB_BASELINE_REFLECTIONS=1: ray-traced reflections on in the raster modes.
            if (Environment.GetEnvironmentVariable("SLAB_BASELINE_REFLECTIONS") == "1") ctx.Settings.Set("enableRayTracedReflections", !mode.PathTraced);
            ctx.Settings.Set("enableStochasticLighting", mode.Stochastic);
            ctx.Settings.Set("enablePathTracing", mode.PathTraced);
            ctx.Settings.Set("pathTracingAccumulate", mode.PathTraced);
            // Accumulation stops at spp, so every path-traced capture holds exactly spp samples of the same random sequence.
            ctx.Settings.Set("pathTracingSampleLimit", mode.PathTraced && !profile ? (uint)spp : 0u);
            await ctx.WaitUntilStable();
            // The demo starts path traced, where no pass displaces: wait in each raster mode for its displacing passes.
            if (layout == "displacement" && !mode.PathTraced) await WaitForDisplacementLive(ctx, 2u);
            // temporal history (TAA, stochastic accumulation) settles; the mode's settings must still hold after it.
            for (int frame = 0; frame < 120; frame++) {
                await ctx.NextFrame();
                CheckMode(ctx, mode, frame);
            }
            if (long.TryParse(Environment.GetEnvironmentVariable("SLAB_BASELINE_HOLD"), out long holdUntil)) {
                ctx.Log($"{mode.Name}: settled, holding until frame {holdUntil}");
                while (ctx.Frame < holdUntil) await ctx.NextFrame();
                return;
            }
            if (profile) {
                string label = layout == "fixtures" ? $"{lighting}/{mode.Name}" : $"{layout}/{lighting}/{mode.Name}";
                await Profile(ctx, label, layout == "hero" ? t => HeroCamera(ctx, t) : null);
                if (layout == "hero") HeroCamera(ctx, 0.0);
                continue;
            }
            for (int repeat = 1; repeat <= 2; repeat++) {
                string directory = Path.Combine(root, mode.Name, repeat.ToString());
                var meta = new { scenario = "material-baselines", lighting, mode = mode.Name, repeat, revisions };
                if (mode.PathTraced) {
                    // Each repeat is its own accumulation: toggling accumulation restarts it. The toggle rebuilds the graph
                    // off the frame, so wait until the buffer is really gone and back.
                    if (repeat > 1) {
                        ctx.Settings.Set("pathTracingAccumulate", false);
                        await WaitForAccumulating(ctx, false);
                        ctx.Settings.Set("pathTracingAccumulate", true);
                        await WaitForAccumulating(ctx, true);
                    }
                    await ctx.Commands.RunJob("capture.hdr", new
                    {
                        path = Path.GetFullPath(Path.Combine(directory, "accumulation.dds")),
                        target = "accumulation", spp, meta,
                    }, TimeSpan.FromSeconds(30));
                } else {
                    string[] targets = extraTargets.Length == 0 ? new[] { "surface", "hdr" } : new[] { "surface", "hdr" }.Concat(extraTargets).ToArray();
                    string path = Path.GetFullPath(Path.Combine(directory, "{target}.bin"));
                    if (exact) {
                        // Time held, jitter off, streaming frozen (docs/determinism.md), and a frame named ahead of the request. The
                        // frame is a multiple of 64 (or SLAB_BASELINE_EXACT_ALIGN): per-frame noise indices (frame mod 16..64) still
                        // differ between frames, and launches that capture at different phases differ in sharp highlights.
                        var det = ctx.Commands.Invoke("renderer.deterministic", new { enabled = true });
                        ulong atFrame = (det.GetProperty("frame").GetUInt64() + 30 + exactAlign - 1) / exactAlign * exactAlign;
                        ctx.Log($"{mode.Name} {repeat}: capturing at frame {atFrame}");
                        await ctx.Commands.RunJob("capture.hdr", new { path, targets, meta, at_frame = atFrame, timeout_seconds = 20.0 });
                    } else {
                        await ctx.Commands.RunJob("capture.hdr", new { path, targets, meta });
                    }
                    await ctx.Frames(60);
                    // SLAB_BASELINE_PICK="x,y;x,y": log what drew those pixels, slab storage included (plan P3.8).
                    if (repeat == 1 && Environment.GetEnvironmentVariable("SLAB_BASELINE_PICK") is { Length: > 0 } picks) {
                        foreach (var pick in picks.Split(';', StringSplitOptions.RemoveEmptyEntries)) {
                            var xy = pick.Split(',');
                            ctx.Commands.Invoke("surface.pick", new { x = uint.Parse(xy[0]), y = uint.Parse(xy[1]) });
                            await ctx.Frames(10);
                        }
                    }
                }
                ctx.Log($"{mode.Name} {repeat}: captured to {directory}");
            }
            if (exact && !mode.PathTraced) ctx.Commands.Invoke("renderer.deterministic", new { enabled = false });
            // The program table's counts.
            ctx.Log($"{mode.Name}: programs {ctx.Commands.Invoke("material.programs")}");
        }
        ctx.Settings.Set("enablePathTracing", false);
        ctx.Settings.Set("pathTracingAccumulate", false);
        ctx.Settings.Set("pathTracingSampleLimit", 0u);
    }

    // A recipe-backed setting the renderer put back would capture the wrong mode under the right name.
    static void CheckMode(ScenarioContext ctx, Mode mode, int frame)
    {
        foreach (var (name, expected) in new[] {
            ("enableShadows", mode.Shadows), ("enableStochasticLighting", mode.Stochastic), ("enablePathTracing", mode.PathTraced) }) {
            bool actual = ctx.Settings.GetBool(name);
            if (actual != expected)
                throw new InvalidOperationException($"{mode.Name}: {name} reads {actual} {frame} frames after the mode settled, not {expected}");
        }
    }

    // One sampling experiment, run to its end. The profiler waits for its own stability window before sampling.
    static async Task Profile(ScenarioContext ctx, string label, Action<double>? moveCamera = null)
    {
        ctx.Commands.Invoke("profile.run", new { label });
        double started = ctx.Time;
        while (true) {
            await ctx.NextFrame();
            moveCamera?.Invoke(ctx.Time - started);
            var status = ctx.Commands.Invoke("profile.status");
            if (!status.GetProperty("active").GetBoolean()) {
                ctx.Log($"{label}: profiled, {status.GetProperty("accepted_samples").GetInt64()} samples accepted, "
                    + $"{status.GetProperty("stopping_reason").GetString()}");
                return;
            }
            if (ctx.Time - started > 25.0) throw new TimeoutException($"profiling {label} did not finish in 25 s");
        }
    }

    // The sparse hero's camera: a slow orbit (one turn in 40 s) around the grid, looking down at its centre.
    static void HeroCamera(ScenarioContext ctx, double seconds)
    {
        double angle = seconds * (2.0 * Math.PI / 40.0);
        ctx.Camera.Fov(55).LookAt(eye: (7.5 * Math.Sin(angle), 4.0, 7.5 * Math.Cos(angle)), target: (0, 0.3, 0));
    }

    // Until `rows` material rows displace through their program: material.programs' displacement_live_rows.
    static async Task WaitForDisplacementLive(ScenarioContext ctx, uint rows)
    {
        for (int frame = 0; frame < 600; frame++) {
            var programs = ctx.Commands.Invoke("material.programs");
            if (programs.GetProperty("displacement_live_rows").GetUInt32() >= rows) {
                ctx.Log($"displacement live in {programs.GetProperty("displacement_live_rows").GetUInt32()} rows after {frame} frames");
                await ctx.Frames(30);
                return;
            }
            await ctx.NextFrame();
        }
        throw new TimeoutException($"fewer than {rows} material rows displace through their program after 600 frames");
    }

    // Until some material row tests its coverage through its program: material.programs' coverage_live_rows.
    static async Task WaitForCoverageLive(ScenarioContext ctx)
    {
        for (int frame = 0; frame < 600; frame++) {
            await ctx.NextFrame();
            var programs = ctx.Commands.Invoke("material.programs");
            // A build before OP6.3d has no such count (the gate's pre side): nothing to wait on.
            if (!programs.TryGetProperty("coverage_live_rows", out var live)) {
                ctx.Log("material.programs has no coverage_live_rows: not waiting for the coverage program");
                return;
            }
            if (live.GetUInt32() > 0) {
                ctx.Log($"coverage program live after {frame + 1} frames");
                return;
            }
        }
        throw new TimeoutException("no material row tests coverage through its program after 600 frames");
    }

    // Until material.programs' `count` is nonzero; a build without it does not wait.
    static async Task WaitForProgramsCount(ScenarioContext ctx, string count, string what)
    {
        for (int frame = 0; frame < 600; frame++) {
            await ctx.NextFrame();
            var programs = ctx.Commands.Invoke("material.programs");
            if (!programs.TryGetProperty(count, out var live)) {
                ctx.Log($"material.programs has no {count}: not waiting");
                return;
            }
            if (live.GetUInt32() > 0) {
                ctx.Log($"{count} nonzero after {frame + 1} frames");
                return;
            }
        }
        throw new TimeoutException($"no material row {what} after 600 frames");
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
