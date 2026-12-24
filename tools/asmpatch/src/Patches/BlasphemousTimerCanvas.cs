// blasphemous-timer-canvas (kind Optimize, opt-in). In a boss rush the run's time (hundredths of a second) is a UI Text
// that changes every frame, on the canvas that holds the whole HUD: each change has Unity order and batch every element
// of that canvas again, on its job threads while the main thread waits for them. The patch gives the timer's object a
// Canvas of its own (Unity's advice for text that changes each frame): only the timer's few elements are batched again.
// A nested Canvas that doesn't override the sorting is drawn at the same place in the order with the parent's settings,
// so the picture is the same. Patched: BossRushTimer gets a Start with gameObject.AddComponent<Canvas>(). Checked at
// patch time: BossRushTimer derives from SerializedMonoBehaviour itself, has no Start of its own, and its Update writes
// the text.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class BlasphemousTimerCanvas : Patch
{
    const string Type = "Gameplay.UI.Others.UIGameLogic.BossRushTimer";
    public override string Name => "blasphemous-timer-canvas";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary =>
        "Blasphemous: the boss rush's running time gets a Canvas of its own, so its change each frame no longer has the whole HUD batched again";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var t = m?.GetType(Type);
        var upd = t?.Methods.FirstOrDefault(x => x.Name == "Update" && x.Parameters.Count == 0 && x.HasBody);
        if (upd == null) return Result.NotApplicable("no Blasphemous BossRushTimer.Update");
        var file = game.FileOf(asm);
        static bool Adds(MethodDefinition x) => x.HasBody && x.Body.Instructions.Any(i => i.Operand is GenericInstanceMethod g && g.Name == "AddComponent" && g.GenericArguments[0].FullName == "UnityEngine.Canvas");
        var start = t.Methods.FirstOrDefault(x => x.Name == "Start");
        if (start != null && Adds(start)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: BossRushTimer.Start adds its Canvas" } };
        if (start != null || t.BaseType?.Name != "SerializedMonoBehaviour" || !upd.Body.Instructions.Any(i => i.Operand is MethodReference r && r.Name == "set_text"))
            return Result.NotApplicable($"{file}: BossRushTimer is not as this patch knows it");
        var getGo = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Component", "get_gameObject");
        var goT = getGo?.Resolve()?.ReturnType.Resolve();
        var add = goT?.Methods.FirstOrDefault(x => x.Name == "AddComponent" && x.GenericParameters.Count == 1 && x.Parameters.Count == 0);
        var canvas = game.GameAssemblies.Select(a => a.MainModule).Append(goT?.Module).Where(x => x != null)
                         .SelectMany(x => x.GetTypeReferences()).FirstOrDefault(r => r.FullName == "UnityEngine.Canvas")?.Resolve() ?? goT?.Module.GetType("UnityEngine.Canvas");
        if (getGo == null || add == null || canvas == null) return Result.NotApplicable($"{file}: no Component.gameObject, GameObject.AddComponent<T> or Canvas");
        var r = new Result { Outcome = Outcome.Applied };
        r.Details.Add($"{file}: {Type}: a Start that gives the timer a Canvas of its own");
        if (!apply) return r;
        var s = new MethodDefinition("Start", MethodAttributes.Private | MethodAttributes.HideBySig, m.TypeSystem.Void);
        var addCanvas = new GenericInstanceMethod(m.ImportReference(add));
        addCanvas.GenericArguments.Add(m.ImportReference(canvas));
        var il = s.Body.GetILProcessor();
        il.Emit(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Call, getGo);
        il.Emit(OpCodes.Callvirt, addCanvas);
        il.Emit(OpCodes.Pop);
        il.Emit(OpCodes.Ret);
        t.Methods.Add(s);
        game.MarkChanged(asm);
        return r;
    }
}
