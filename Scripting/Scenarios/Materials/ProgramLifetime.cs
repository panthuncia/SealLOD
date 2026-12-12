// Content program lifetime (docs/material/Materials_Cutover.md, stage 3a). Spheres whose glTF materials bind to content
// programs are unbound with material.unbind, the path a material's retirement takes (the demo keeps a released model's
// materials registered, so destroying the spheres would not retire them). Their instance rows are freed. Once the programs go
// unused for BR_MATERIAL_PROGRAM_RETIRE_COMMITS commits, they retire and give their bins back. A base colour edit then lands the
// rows again: they bind to new programs that take the freed instance rows, so the pool does not grow, and as many bins are
// held as before. Each step's material.programs reply is logged; a violated expectation fails the run.
//
//   python Scripting/Scenarios/Materials/make_fixtures.py        (once)
//   set BR_MATERIAL_PROGRAM_RETIRE_COMMITS=60
//   BasicRenderer.exe --script <BasicRenderer>/Scripting/Scenarios/Materials/ProgramLifetime.cs --script-exit
using System.Text.Json;

[Scenario("program-lifetime", TimeoutSeconds = 60, Description = "Materials overhaul OP5 stage 3a: unbind, instance reuse, bin release.")]
public sealed class ProgramLifetime : Scenario
{
    // Different features, so more than one program: plain dielectric and metal share one, sheen and coat add their own.
    static readonly string[] Spheres = { "dielectric_r40", "metal_r40", "sheen_sphere", "coat_sphere_gltf" };

    public override async Task Run(ScenarioContext ctx)
    {
        var scene = ctx.Scene;
        scene.DirectionalLight(direction: (-0.4, -1.0, 0.6), intensity: 6f);
        // No floor: every program the spheres bind must be theirs alone, so all of them can retire.
        ctx.Camera.Fov(55).LookAt(eye: (0, 1.6, 4.2), target: (0, 0.4, 0.0));
        await ctx.WaitUntilStable();
        await ctx.Frames(30);
        var empty = Stats(ctx, "empty scene");

        await Place(ctx);
        var first = await WaitFor(ctx, "spheres placed", s => s.Pending == 0 && s.LiveRows >= empty.LiveRows + Spheres.Length);
        if (first.Programs < empty.Programs + 2)
            throw new InvalidOperationException($"the spheres bound {first.Programs - empty.Programs} new programs, expected at least 2");

        ctx.Commands.Invoke("material.unbind", new { name = "*" });
        // A freed row is reused only after the program table's instance grace (kInstanceGraceCommits commits): wait for it too.
        var unbound = await WaitFor(ctx, "spheres unbound", s => s.LiveRows == empty.LiveRows && s.Pending == 0
            && s.FreeInstanceRows >= first.InstanceRows - empty.InstanceRows);
        if (unbound.FreeInstanceRows < first.InstanceRows - empty.InstanceRows)
            throw new InvalidOperationException($"unbinding freed {unbound.FreeInstanceRows} instance rows, expected at least {first.InstanceRows - empty.InstanceRows}");

        var retired = await WaitFor(ctx, "programs retired", s => s.Bins == empty.Bins, frames: 600);
        if (retired.Retired < first.Programs - empty.Programs || retired.Programs != empty.Programs)
            throw new InvalidOperationException($"{retired.Retired} programs retired, expected {first.Programs - empty.Programs}");

        foreach (var name in Spheres)
            ctx.Commands.Invoke("material.set", new { name, base_color = new[] { 0.5, 0.5, 0.5 } });
        var again = await WaitFor(ctx, "spheres bound again", s => s.Pending == 0 && s.LiveRows == first.LiveRows);
        if (again.InstanceRows != first.InstanceRows)
            throw new InvalidOperationException($"the instance pool grew from {first.InstanceRows} to {again.InstanceRows} rows");
        if (again.Bins != first.Bins || again.Programs != first.Programs)
            throw new InvalidOperationException($"{again.Programs} programs in {again.Bins} bins, expected {first.Programs} in {first.Bins} as before");
        // The gate: unbind returns the bin. The new programs take the released slots, so no bin lies past the first placement's.
        if (again.BinEnd > first.BinEnd)
            throw new InvalidOperationException($"the programs bound again reach bin {again.BinEnd - 1}, past the first placement's {first.BinEnd - 1}: released bins were not reused");
        ctx.Log("program-lifetime: passed");
    }

    static async Task<List<Model>> Place(ScenarioContext ctx)
    {
        var models = Spheres.Select((name, i) => ctx.Scene.Instantiate($"{name}.glb", position: (-1.8 + 1.2 * i, 0.5, 0.0))).ToList();
        await Task.WhenAll(models.Select(m => m.WhenReady()));
        await ctx.WaitUntilStable();
        return models;
    }

    sealed record ProgramStats(int Programs, int Retired, int Bins, int LiveRows, int Pending, int InstanceRows, int FreeInstanceRows, int BinEnd);

    static ProgramStats Stats(ScenarioContext ctx, string step)
    {
        JsonElement r = ctx.Commands.Invoke("material.programs");
        var s = new ProgramStats(r.GetProperty("programs").GetInt32(), r.GetProperty("retired").GetInt32(), r.GetProperty("bins").GetInt32(),
            r.GetProperty("live_rows").GetInt32(), r.GetProperty("pending_rows").GetInt32(), r.GetProperty("instance_rows").GetInt32(),
            r.GetProperty("free_instance_rows").GetInt32(), r.GetProperty("bin_end").GetInt32());
        ctx.Log($"program-lifetime: {step}: {s}");
        return s;
    }

    static async Task<ProgramStats> WaitFor(ScenarioContext ctx, string step, Func<ProgramStats, bool> done, int frames = 300)
    {
        for (int waited = 0; waited < frames; waited += 10) {
            var s = Stats(ctx, step);
            if (done(s)) return s;
            await ctx.Frames(10);
        }
        throw new InvalidOperationException($"{step}: not reached in {frames} frames");
    }
}
