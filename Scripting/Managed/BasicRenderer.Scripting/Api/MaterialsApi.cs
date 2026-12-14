using System.Text.Json;

namespace BasicRenderer.Scripting;

/// <summary>The operator a decal's pixels compose with (docs/material/Materials_Overhaul_Plan.md §7).</summary>
public enum DecalOperator
{
    /// <summary>MixOver: the decal's slab replaces the surface by its coverage.</summary>
    Mix,
    /// <summary>LayerOver: the decal's slab lies over the surface, <c>thickness</c> deep.</summary>
    Layer,
}

/// <summary>
/// Material programs' run-time composition (OP7.5): decals, screen overlay layers. A decal is a MaterialX material accumulated
/// over a box projected onto the scene; its coverage, times the decal's weight, says how much of it each pixel shows. Every
/// primary pixel the box holds receives it (no opt-in); the materials module's compose pass composes it after material
/// evaluation. Reflections and the path tracer do not show decals. This wraps the host's material.decal command (Materials_Cutover.md W row of
/// OP7.5: a binding over the command, not an ABI entry).
/// </summary>
public sealed class MaterialsApi
{
    private readonly CommandsApi _commands;

    internal MaterialsApi(CommandsApi commands) => _commands = commands;

    /// <summary>
    /// Sets decal <paramref name="id"/>: material <paramref name="name"/> of the MaterialX document <paramref name="file"/> over
    /// a box centred at <paramref name="center"/>, <paramref name="size"/> along its width, height and depth, projecting along
    /// <paramref name="direction"/> (default straight down). Setting an id again replaces it. The decal shows from the frames
    /// after its program is built.
    /// </summary>
    public JsonElement Decal(uint id, string file, string name, Vec3 center, Vec3 size, Vec3? direction = null,
        DecalOperator op = DecalOperator.Mix, double weight = 1.0, double thickness = 0.0)
    {
        var d = direction ?? new Vec3(0, -1, 0);
        return _commands.Invoke("material.decal", new
        {
            id, file, name,
            center = new[] { center.X, center.Y, center.Z },
            size = new[] { size.X, size.Y, size.Z },
            direction = new[] { d.X, d.Y, d.Z },
            op = op == DecalOperator.Layer ? "layer" : "mix",
            weight, thickness,
        });
    }

    /// <summary>Removes decal <paramref name="id"/>.</summary>
    public JsonElement ClearDecal(uint id) => _commands.Invoke("material.decal", new { id, clear = true });
}
