// Fixture for ScriptHostTests: draws a menu through the "gui" extension against the test's fake table, which answers
// predictably (see ScriptHostTests.cpp): Press is clicked, the checkbox turns on, the slider moves to 0.75, "!" is typed,
// the third combo item is chosen and the drag adds 1 to each component. Passing proves the marshalling both ways.
[Scenario("gui-round-trip")]
public sealed class GuiRoundTrip : Scenario
{
    bool _flag;
    float _value = 0.5f;
    string _text = "abc";
    int _choice;
    Vec3 _vector = (1, 2, 3);
    int _clicks;

    public override async Task Run(ScenarioContext ctx)
    {
        ctx.Require(ctx.Gui.IsAvailable, "the host offers the gui extension");
        var input = ctx.Gui.Input;
        ctx.Check(input.DisplayWidth == 800 && input.DisplayHeight == 600 && input.MouseX == 10.5f && input.MouseWheel == -1
            && input.IsDown(GuiMouseButton.Right) && !input.IsDown(GuiMouseButton.Left) && input.Clicked(GuiMouseButton.Middle)
            && input.Shift && !input.Ctrl && input.WantCaptureMouse, "the input snapshot round-trips");
        ctx.Check(ctx.Gui.IsKeyPressed(GuiKey.Q) && ctx.Gui.IsKeyDown(GuiKey.Q) && !ctx.Gui.IsKeyDown(GuiKey.E), "key state by virtual-key code");
        ctx.Gui.Add(() => ctx.Gui.Window("Round trip", () =>
        {
            if (ctx.Gui.Button("Press")) _clicks++;
            ctx.Gui.Checkbox("Flag", ref _flag);
            ctx.Gui.SliderFloat("Value", ref _value, 0, 1, "%.2f");
            ctx.Gui.InputText("Name", ref _text);
            ctx.Gui.Combo("Choice", ref _choice, new[] { "a", "b", "c" });
            ctx.Gui.DragVec3("Vector", ref _vector);
            ctx.Gui.TreeNode("Node", () => ctx.Gui.Text("héllo"));
            ctx.Gui.DrawCircle(1, 2, 3, GuiColor.Red);
        }, GuiWindowFlags.AutoResize, (10, 20, 300, 400)));
        await ctx.Until(() => _clicks > 0, TimeSpan.FromSeconds(10));
        ctx.Check(_flag && _value == 0.75f && _text == "abc!" && _choice == 2 && _vector == (2, 3, 4),
            $"widget values round-trip: {_flag} {_value} '{_text}' {_choice} {_vector}");
    }
}
