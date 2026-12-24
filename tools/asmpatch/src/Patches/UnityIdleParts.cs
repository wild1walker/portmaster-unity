// Three things Unity 2017.x's managed engine code does every frame that a port may not need (kind Optimize, opt-in):
//
// no-mouse-events: SendMouseEvents.DoSendMouseEvents, called by the engine each frame, casts a 3D and a 2D ray from the
// mouse position through every camera to send OnMouseEnter/Over/Down/... to what it hits (0.13 - 0.17 ms a frame on the
// G350). For a port without a pointer (ua_host's UA_POINTER off): patched, the method returns at once, as if there
// were no mouse. The UI's event system does not use it.
//
// no-debug-lines: Debug.DrawLine and DrawRay draw in the editor only; in a player the native side returns at once, but
// the calls and the vector maths before it are paid (SmartColliders draws one per collision ray). Patched: each returns
// at once.
//
// scrollrect-hidden: ScrollRect.LateUpdate measures its view and content every frame, also inside a menu that is active
// but hidden by a CanvasGroup at alpha 0 (Blasphemous keeps its inventory, map, options and extras that way: 0.3 ms a
// frame). Patched: while a CanvasGroup above it (up to one that ignores its parents) has alpha 0, and it is neither
// dragged nor moving, LateUpdate runs on every 8th frame only. What it does is catch up with its content's size and
// place, so a hidden one still settles; from the first frame it is shown it runs every frame, before that frame is
// drawn. The groups are looked up again whenever the ScrollRect is enabled.
using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

namespace AsmPatch;

sealed class NoMouseEvents : Patch
{
    public override string Name => "no-mouse-events";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "for a port without a pointer: Unity's OnMouse* pass (rays from the mouse position through every camera, each frame) returns at once";
    public override Result Run(Game game, bool apply) => UnityIdleParts.Empty(game, apply, "UnityEngine.SendMouseEvents", x => x.Name == "DoSendMouseEvents", "sends nothing");
}

sealed class NoDebugLines : Patch
{
    public override string Name => "no-debug-lines";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "Debug.DrawLine and Debug.DrawRay (the editor's lines, nothing in a player) return at once";
    public override Result Run(Game game, bool apply) => UnityIdleParts.Empty(game, apply, "UnityEngine.Debug", x => x.Name is "DrawLine" or "DrawRay", "returns at once");
}

static class UnityIdleParts
{
    internal static Result Empty(Game game, bool apply, string type, Func<MethodDefinition, bool> which, string what)
    {
        var asm = game.Assemblies.FirstOrDefault(a => a.MainModule.GetType(type) != null);
        var mds = asm?.MainModule.GetType(type).Methods.Where(x => which(x) && x.IsStatic && x.HasBody && x.ReturnType.MetadataType == MetadataType.Void).ToList();
        if (mds == null || mds.Count == 0) return Result.NotApplicable($"no {type} with these methods");
        var todo = mds.Where(x => x.Body.Instructions[0].OpCode.Code != Code.Ret).ToList();
        var where = $"{game.FileOf(asm)}: {type}.{string.Join("/", mds.Select(x => x.Name).Distinct())}: {what}";
        if (todo.Count == 0) return new Result { Outcome = Outcome.AlreadyApplied, Details = { where } };
        var r = new Result { Outcome = Outcome.Applied, Details = { where } };
        if (!apply) return r;
        foreach (var x in todo) { x.Body = new MethodBody(x); x.Body.Instructions.Add(Instruction.Create(OpCodes.Ret)); }
        game.MarkChanged(asm);
        return r;
    }
}

sealed class ScrollRectHidden : Patch
{
    public override string Name => "scrollrect-hidden";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "a ScrollRect hidden by a CanvasGroup at alpha 0 and at rest updates on every 8th frame only";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Assemblies.FirstOrDefault(a => a.MainModule.GetType("UnityEngine.UI.ScrollRect") != null);
        var m = asm?.MainModule;
        var t = m?.GetType("UnityEngine.UI.ScrollRect");
        MethodDefinition M(string n) => t?.Methods.FirstOrDefault(x => x.Name == n && x.Parameters.Count == 0 && x.HasBody);
        FieldDefinition F(string n) => t?.Fields.FirstOrDefault(x => x.Name == n && !x.IsStatic);
        MethodDefinition late = M("LateUpdate"), on = M("OnEnable");
        FieldDefinition drag = F("m_Dragging"), vel = F("m_Velocity");
        if (late == null || on == null || drag == null || vel == null) return Result.NotApplicable("no UnityEngine.UI.ScrollRect with LateUpdate, OnEnable, m_Dragging and m_Velocity");
        var file = game.FileOf(asm);
        if (F("asmpatchGroups") != null) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: hidden ScrollRects rest" } };
        var alpha = BlasphemousCatalogs.Lib(game, m, "UnityEngine.CanvasGroup", "get_alpha");
        var ign = BlasphemousCatalogs.Lib(game, m, "UnityEngine.CanvasGroup", "get_ignoreParentGroups");
        var frame = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Time", "get_frameCount");
        var isNull = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Object", "op_Equality", "UnityEngine.Object", "UnityEngine.Object");
        var comp = isNull?.Resolve().Module.GetType("UnityEngine.Component");
        var gets = comp?.Methods.FirstOrDefault(x => x.Name == "GetComponentsInParent" && x.GenericParameters.Count == 1 && x.Parameters.Count == 1 && x.Parameters[0].ParameterType.FullName == "System.Boolean" && x.ReturnType.IsArray);
        var v2 = Cecil.TryResolve(vel.FieldType);
        var vx = v2?.Fields.FirstOrDefault(f => f.Name == "x"); var vy = v2?.Fields.FirstOrDefault(f => f.Name == "y");
        if (alpha == null || ign == null || frame == null || isNull == null || gets == null || vx == null || vy == null) return Result.NotApplicable($"{file}: an engine method this patch calls is missing");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: ScrollRect.LateUpdate: every 8th frame while hidden by a CanvasGroup and at rest" } };
        if (!apply) return r;
        var ts = m.TypeSystem;
        var cg = alpha.DeclaringType;
        var groups = new FieldDefinition("asmpatchGroups", FieldAttributes.Private | FieldAttributes.NotSerialized, new ArrayType(cg));
        t.Fields.Add(groups);
        // bool asmpatchRests()
        var h = new MethodDefinition("asmpatchRests", MethodAttributes.Private | MethodAttributes.HideBySig, ts.Boolean);
        t.Methods.Add(h);
        var b = h.Body; b.InitLocals = true;
        var i = new VariableDefinition(ts.Int32); var g = new VariableDefinition(cg); b.Variables.Add(i); b.Variables.Add(g);
        var il = b.GetILProcessor();
        Instruction no = il.Create(OpCodes.Ldc_I4_0), have = il.Create(OpCodes.Nop), loop = il.Create(OpCodes.Nop), next = il.Create(OpCodes.Nop), shown = il.Create(OpCodes.Nop);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, drag); il.Emit(OpCodes.Brtrue, no);
        foreach (var f in new[] { vx, vy })
        { il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldflda, vel); il.Emit(OpCodes.Ldfld, m.ImportReference(f)); il.Emit(OpCodes.Ldc_R4, 0f); il.Emit(OpCodes.Bne_Un, no); }
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, groups); il.Emit(OpCodes.Brtrue, have);
        var gi = new GenericInstanceMethod(m.ImportReference(gets)); gi.GenericArguments.Add(cg);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Call, gi); il.Emit(OpCodes.Stfld, groups);
        il.Append(have);
        il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Stloc, i);
        il.Append(loop);
        il.Emit(OpCodes.Ldloc, i); il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, groups); il.Emit(OpCodes.Ldlen); il.Emit(OpCodes.Conv_I4); il.Emit(OpCodes.Bge, no);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, groups); il.Emit(OpCodes.Ldloc, i); il.Emit(OpCodes.Ldelem_Ref); il.Emit(OpCodes.Stloc, g);
        il.Emit(OpCodes.Ldloc, g); il.Emit(OpCodes.Ldnull); il.Emit(OpCodes.Call, isNull); il.Emit(OpCodes.Brtrue, next);
        il.Emit(OpCodes.Ldloc, g); il.Emit(OpCodes.Callvirt, alpha); il.Emit(OpCodes.Ldc_R4, 0f); il.Emit(OpCodes.Bne_Un, shown);
        // hidden: rest but for every 8th frame
        il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Ldc_I4_7); il.Emit(OpCodes.And); il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Cgt_Un); il.Emit(OpCodes.Ret);
        il.Append(shown);
        il.Emit(OpCodes.Ldloc, g); il.Emit(OpCodes.Callvirt, ign); il.Emit(OpCodes.Brtrue, no);
        il.Append(next);
        il.Emit(OpCodes.Ldloc, i); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Add); il.Emit(OpCodes.Stloc, i); il.Emit(OpCodes.Br, loop);
        il.Append(no); il.Emit(OpCodes.Ret);
        b.OptimizeMacros();
        {
            var lb = late.Body; lb.SimplifyMacros(); var li = lb.GetILProcessor(); var f = lb.Instructions[0];
            foreach (var x in new[] { li.Create(OpCodes.Ldarg_0), li.Create(OpCodes.Call, h), li.Create(OpCodes.Brfalse, f), li.Create(OpCodes.Ret) }) li.InsertBefore(f, x);
            lb.OptimizeMacros();
            var ob = on.Body; ob.SimplifyMacros(); var oi = ob.GetILProcessor(); f = ob.Instructions[0];
            foreach (var x in new[] { oi.Create(OpCodes.Ldarg_0), oi.Create(OpCodes.Ldnull), oi.Create(OpCodes.Stfld, groups) }) oi.InsertBefore(f, x);
            ob.OptimizeMacros();
        }
        game.MarkChanged(asm);
        return r;
    }
}
