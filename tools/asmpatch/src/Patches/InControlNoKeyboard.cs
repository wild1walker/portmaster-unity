// incontrol-no-keyboard (opt-in): disables InControl's UnityKeyboardProvider polling
// (GetKeyIsPressed / AnyKeyIsPressed return false). Unity's Android player reports some gamepad
// buttons as keyboard keys as well as joystick buttons (L1 -> LeftShift, R1 -> RightShift,
// L2 -> LeftAlt, R2 -> RightAlt, Start -> Return). InControl's UnityKeyboardProvider polls
// UnityEngine.Input.GetKey, so a game that switches glyphs or input mode on LastInputType
// flickers to keyboard prompts whenever those buttons are pressed, and keyboard bindings fire
// alongside gamepad actions.
//
// Opt-in for the same reason as rewired-no-keyboard: ua_host's UA_KEYMAP, UA_KEYBOARD and the
// on-screen keyboard deliver Android key events, which InControl will then ignore too.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class InControlNoKeyboard : Patch
{
    public override string Name => "incontrol-no-keyboard";
    public override bool OptIn => true;
    public override string Summary =>
        "disable InControl.UnityKeyboardProvider: the pad's shoulder, trigger and Start buttons (also reported as Shift, Alt and Return on Android) no longer switch input to keyboard";

    public override Result Run(Game game, bool apply)
    {
        var targets = new List<(AssemblyDefinition asm, MethodDefinition m)>();
        foreach (var asm in game.GameAssemblies)
            foreach (var t in Cecil.AllTypes(asm.MainModule))
            {
                if (t.FullName != "InControl.UnityKeyboardProvider") continue;
                foreach (var m in t.Methods)
                {
                    if (!m.HasBody || m.ReturnType.MetadataType != MetadataType.Boolean) continue;
                    if (m.Name is "GetKeyIsPressed" or "AnyKeyIsPressed") targets.Add((asm, m));
                }
            }

        if (targets.Count == 0)
            return Result.NotApplicable("no InControl.UnityKeyboardProvider.{GetKeyIsPressed,AnyKeyIsPressed}");

        var r = new Result { Outcome = Outcome.AlreadyApplied };
        foreach (var (asm, m) in targets)
        {
            var where = $"{game.FileOf(asm)}: {m.DeclaringType.FullName}.{m.Name}";
            var ins = m.Body.Instructions;
            if (ins.Count >= 2 && ins[0].OpCode.Code == Code.Ldc_I4_0 && ins[1].OpCode.Code == Code.Ret)
            {
                r.Details.Add($"{where}: already returns false");
                continue;
            }
            r.Outcome = Outcome.Applied;
            r.Details.Add($"{where}: returns false (keyboard provider disabled)");
            if (!apply) continue;
            var il = m.Body.GetILProcessor();
            var first = ins[0];
            il.InsertBefore(first, il.Create(OpCodes.Ldc_I4_0));
            il.InsertBefore(first, il.Create(OpCodes.Ret));
            game.MarkChanged(asm);
        }
        return r;
    }
}
