// inputsystem-xinput (opt-in): upgrades inputsystem-android's AndroidGamepadForPlayer layout from
// "extend":"Gamepad" to "extend":"XInputController" (which inherits from Gamepad). On handhelds
// whose USB gamepad vendor id is not Microsoft's 0x045E (1118), inputsystem-android's default
// AndroidXboxGamepadForPlayer matcher does not match and the pad becomes a plain Gamepad; games
// whose Input System .inputactions bind <XInputController>/... or whose prompt code checks
// `device is XInputController` then ignore controls or miss Xbox glyphs.
//
// Registered directly after InputSystemAndroid in Patch.All, so a single run with
// --with=inputsystem-xinput applies both; also works with --only=inputsystem-xinput on a
// Unity.InputSystem.dll already patched by inputsystem-android.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class InputSystemXInput : Patch
{
    public override string Name => "inputsystem-xinput";
    public override bool OptIn => true;
    public override string Summary =>
        "every Android gamepad extends XInputController (not only Microsoft's USB vendor id): games whose Input System bindings or prompts match <XInputController> work on handhelds";

    const string AssemblyName = "Unity.InputSystem";
    const string From = "\"name\":\"" + InputSystemAndroid.GamepadLayout + "\",\"extend\":\"Gamepad\"";
    const string To = "\"name\":\"" + InputSystemAndroid.GamepadLayout + "\",\"extend\":\"XInputController\"";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load(AssemblyName);
        if (asm == null) return Result.NotApplicable("no Unity.InputSystem.dll");
        var module = asm.MainModule;
        var file = game.FileOf(asm);
        if (Cecil.AllTypes(module).Any(t => t.Namespace == "UnityEngine.InputSystem.Android"))
            return Result.NotApplicable($"{file} has the package's Android support (an Android or editor build)");
        if (module.GetType("UnityEngine.InputSystem.XInput.XInputController") == null)
            return Result.NotApplicable($"{file}: no UnityEngine.InputSystem.XInput.XInputController");
        var system = module.GetType("UnityEngine.InputSystem.InputSystem");
        var init = system?.Methods.FirstOrDefault(m => m.Name == "PerformDefaultPluginInitialization" && m.IsStatic && !m.HasParameters &&
                                                       m.HasBody && m.ReturnType.MetadataType == MetadataType.Void);
        if (init == null) return Result.Failed($"{file}: no InputSystem.PerformDefaultPluginInitialization()");

        var where = $"{file}: {system.FullName}.{init.Name}";
        var fromHits = init.Body.Instructions.Where(i => i.OpCode.Code == Code.Ldstr && ((string)i.Operand).Contains(From)).ToList();
        var toHits = init.Body.Instructions.Where(i => i.OpCode.Code == Code.Ldstr && ((string)i.Operand).Contains(To)).ToList();

        if (fromHits.Count == 0 && toHits.Count > 0)
            return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{where}: {InputSystemAndroid.GamepadLayout} already extends XInputController" } };
        if (fromHits.Count == 0)
        {
            if (!apply)
                return new Result { Outcome = Outcome.Applied, Details = { $"{where}: {InputSystemAndroid.GamepadLayout} extends XInputController (with inputsystem-android)" } };
            return Result.Failed($"{where}: no {InputSystemAndroid.GamepadLayout} layout (run with inputsystem-android)");
        }

        var r = new Result { Outcome = Outcome.Applied };
        r.Details.Add($"{where}: {InputSystemAndroid.GamepadLayout} extend Gamepad -> XInputController ({fromHits.Count} site(s))");
        if (!apply) return r;
        foreach (var ins in fromHits) ins.Operand = ((string)ins.Operand).Replace(From, To);
        game.MarkChanged(asm);
        return r;
    }
}
