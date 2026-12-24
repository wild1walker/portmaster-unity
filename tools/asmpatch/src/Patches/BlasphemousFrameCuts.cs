// Four small cuts in what Blasphemous's main thread does every frame of every room (kind Optimize, opt-in), found with
// UA_PROF on the G350 (2026-12-23, boss fights at 55 fps).
//
// blasphemous-frame-pace: the game's own 60 fps limiter (FpsLimiter.ForceDeltaTimeDelay, every LateUpdate while vSync
// is on) sleeps an early frame until 1/60 s after the frame before it WOKE. A 20 ms frame is therefore never made up
// for by the 14 ms ones around it, and a scene whose frames average under 16.7 ms still shows 55 fps. Patched: a frame
// is due 1/60 s after the frame before it was DUE; an early one sleeps until then, a late one moves the schedule on
// but keeps at most one frame of delay to catch up. The rate over time stays 60, as before; the clock is Stopwatch's
// (the game's float realtimeSinceStartup loses a millisecond of precision after a few hours, and a schedule kept in it
// would drift).
//
// blasphemous-gui-idle: Unity sets up its GUI pass at the end of each frame as long as one enabled script has an OnGUI.
// Three are alive for the whole game and draw nothing in play: DamagedFlash (a full-screen pixel at alpha 0 until its
// TookDamage runs), NodeCanvas's MonoManager (raises onGUI, which only its debug text action subscribes to) and Core (its
// systems' debug GUIs, off until the console turns one on). Patched: DamagedFlash disables itself at the end of its Start when its pixel
// is transparent (its Update does nothing in that state) and TookDamage enables it first; Core's and MonoManager's
// OnGUI move to a component of their own, added by SetDebug(system, true) and by onGUI's first subscriber.
//
// blasphemous-trap-planes: ElmFireTrapAudio.Update tests each fire trap against the main camera's planes, and finds the
// camera and computes its planes again for each trap (0.75 ms a frame in Sierpes's arena). Patched: both once a frame.
//
// smartcolliders-many-hits (needs smartcolliders-raycast): that patch's Cast asks again with RaycastAll when a ray has two
// or more hits. Patched: the first query fills a 32-hit buffer, and 2 - 31 hits are copied to a new array (RaycastAll's
// answer: the same query, order and length); only a full buffer asks again.
using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

namespace AsmPatch;

sealed class BlasphemousFramePace : Patch
{
    public override string Name => "blasphemous-frame-pace";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary =>
        "Blasphemous's 60 fps limiter waits until a frame is due (1/60 s after the frame before was due), so quick frames make up for a slow one; the same 60 fps cap";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var t = m?.GetType("Framework.FrameworkCore.FpsLimiter");
        var md = t?.Methods.FirstOrDefault(x => x.Name == "ForceDeltaTimeDelay" && x.Parameters.Count == 0 && x.HasBody);
        var target = t?.Fields.FirstOrDefault(f => f.Name == "TargetDeltaTime" && f.FieldType.FullName == "System.Single");
        if (md == null || target == null) return Result.NotApplicable("no Blasphemous FpsLimiter.ForceDeltaTimeDelay");
        var file = game.FileOf(asm);
        var done = new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: FpsLimiter keeps a schedule" } };
        if (t.Fields.Any(f => f.Name == "asmpatchDue")) return done;
        var calls = md.Body.Instructions.Where(i => i.Operand is MethodReference).Select(i => ((MethodReference)i.Operand).Name).ToList();
        if (!calls.SequenceEqual(new[] { "get_realtimeSinceStartup", "Sleep", "get_realtimeSinceStartup" }))
            return Result.NotApplicable($"{file}: FpsLimiter.ForceDeltaTimeDelay is not as this patch knows it ({string.Join(", ", calls)})");
        var stamp = BlasphemousCatalogs.Lib(game, m, "System.Diagnostics.Stopwatch", "GetTimestamp");
        var freq = stamp?.Resolve().DeclaringType.Fields.FirstOrDefault(f => f.Name == "Frequency" && f.IsStatic && f.IsPublic);
        var sleep = BlasphemousCatalogs.Lib(game, m, "System.Threading.Thread", "Sleep", "System.Int32");
        if (stamp == null || freq == null || sleep == null) return Result.NotApplicable("no Stopwatch.GetTimestamp/Frequency or Thread.Sleep(int)");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: FpsLimiter.ForceDeltaTimeDelay: a frame is due 1/60 s after the last was due, at most one frame late" } };
        if (!apply) return r;
        var fq = m.ImportReference(freq);
        var due = new FieldDefinition("asmpatchDue", FieldAttributes.Private | FieldAttributes.NotSerialized, m.TypeSystem.Int64);
        t.Fields.Add(due);
        var b = md.Body = new MethodBody(md) { InitLocals = true };
        VariableDefinition now = new(m.TypeSystem.Int64), step = new(m.TypeSystem.Int64), d = new(m.TypeSystem.Int64);
        b.Variables.Add(now); b.Variables.Add(step); b.Variables.Add(d);
        var il = b.GetILProcessor();
        var late = il.Create(OpCodes.Nop); var keep = il.Create(OpCodes.Nop);
        il.Emit(OpCodes.Call, stamp); il.Emit(OpCodes.Stloc, now);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, target); il.Emit(OpCodes.Conv_R8);
        il.Emit(OpCodes.Ldsfld, fq); il.Emit(OpCodes.Conv_R8); il.Emit(OpCodes.Mul); il.Emit(OpCodes.Conv_I8); il.Emit(OpCodes.Stloc, step);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, due); il.Emit(OpCodes.Ldloc, step); il.Emit(OpCodes.Add); il.Emit(OpCodes.Stloc, d);
        // now >= due: late
        il.Emit(OpCodes.Ldloc, now); il.Emit(OpCodes.Ldloc, d); il.Emit(OpCodes.Bge, late);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldloc, d); il.Emit(OpCodes.Stfld, due);
        il.Emit(OpCodes.Ldloc, d); il.Emit(OpCodes.Ldloc, now); il.Emit(OpCodes.Sub); il.Emit(OpCodes.Ldc_I4, 1000); il.Emit(OpCodes.Conv_I8); il.Emit(OpCodes.Mul);
        il.Emit(OpCodes.Ldsfld, fq); il.Emit(OpCodes.Div); il.Emit(OpCodes.Conv_I4); il.Emit(OpCodes.Call, sleep);
        il.Emit(OpCodes.Ret);
        il.Append(late);
        // due = max(due, now - step)
        il.Emit(OpCodes.Ldloc, d); il.Emit(OpCodes.Ldloc, now); il.Emit(OpCodes.Ldloc, step); il.Emit(OpCodes.Sub); il.Emit(OpCodes.Bge, keep);
        il.Emit(OpCodes.Ldloc, now); il.Emit(OpCodes.Ldloc, step); il.Emit(OpCodes.Sub); il.Emit(OpCodes.Stloc, d);
        il.Append(keep);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldloc, d); il.Emit(OpCodes.Stfld, due);
        il.Emit(OpCodes.Ret);
        b.OptimizeMacros();
        game.MarkChanged(asm);
        return r;
    }
}

sealed class BlasphemousGuiIdle : Patch
{
    const string HelperType = "AsmpatchCoreGui", Moved = "asmpatchOnGUI";
    public override string Name => "blasphemous-gui-idle";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary =>
        "Blasphemous: no script with an OnGUI is left enabled in play (the hurt flash, NodeCanvas's MonoManager and Core draw nothing there), so Unity sets up no GUI pass each frame";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var flash = m?.GetType("Gameplay.GameControllers.Effects.Player.Flash.DamagedFlash");
        var core = m?.GetType("Framework.Managers.Core");
        if (flash == null || core == null) return Result.NotApplicable("no Blasphemous (DamagedFlash, Core)");
        var file = game.FileOf(asm);
        if (m.Types.Any(x => x.Name == HelperType)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: no OnGUI in play" } };
        MethodDefinition M(TypeDefinition t, string n, int ps) => t?.Methods.FirstOrDefault(x => x.Name == n && !x.IsStatic && x.HasBody && x.Parameters.Count == ps);
        MethodDefinition fStart = M(flash, "Start", 0), fTook = M(flash, "TookDamage", 0), fUpd = M(flash, "Update", 0), cGui = M(core, "OnGUI", 0), cSet = M(core, "SetDebug", 2);
        var color = flash.Fields.FirstOrDefault(f => f.Name == "color");
        var state = flash.Fields.FirstOrDefault(f => f.Name == "state");
        if (fStart == null || fTook == null || fUpd == null || cGui == null || cSet == null || color == null || state == null || cSet.Parameters[1].ParameterType.FullName != "System.Boolean")
            return Result.NotApplicable($"{file}: DamagedFlash or Core is not as this patch knows it");
        // state leaves OFF in TookDamage only (Update moves it on from UP)
        foreach (var x in flash.Methods.Where(x => x.HasBody && x != fTook && x != fUpd))
            if (x.Body.Instructions.Any(i => i.OpCode.Code == Code.Stfld && i.Operand is FieldReference f && f.Name == "state")) return Result.NotApplicable($"{file}: DamagedFlash.{x.Name} sets its state");
        // NodeCanvas's MonoManager (its onGUI event's add method)
        MethodDefinition mGui = null, mAdd = null; AssemblyDefinition mAsm = null;
        foreach (var a in game.GameAssemblies)
        {
            var mm = a.MainModule.GetType("ParadoxNotion.Services.MonoManager");
            if (mm == null) continue;
            mAsm = a; mGui = M(mm, "OnGUI", 0); mAdd = M(mm, "add_onGUI", 1);
        }
        var setEn = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Behaviour", "set_enabled", "System.Boolean");
        var getGo = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Component", "get_gameObject");
        var isNull = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Object", "op_Equality", "UnityEngine.Object", "UnityEngine.Object");
        var goT = getGo?.Resolve()?.ReturnType.Resolve();
        var add = goT?.Methods.FirstOrDefault(x => x.Name == "AddComponent" && x.GenericParameters.Count == 1 && x.Parameters.Count == 0);
        var get = goT?.Methods.FirstOrDefault(x => x.Name == "GetComponent" && x.GenericParameters.Count == 1 && x.Parameters.Count == 0);
        var mono = setEn?.Resolve().Module.GetType("UnityEngine.MonoBehaviour");
        var ctor = mono?.Methods.FirstOrDefault(x => x.IsConstructor && !x.IsStatic && x.Parameters.Count == 0);
        var alpha = Cecil.TryResolve(color.FieldType)?.Fields.FirstOrDefault(f => f.Name == "a");
        if (setEn == null || getGo == null || isNull == null || add == null || get == null || ctor == null || alpha == null)
            return Result.NotApplicable($"{file}: an engine method this patch calls is missing");
        var res = new Result { Outcome = Outcome.Applied };
        res.Details.Add($"{file}: DamagedFlash: disabled while its pixel is transparent, until TookDamage");
        res.Details.Add($"{file}: Core.OnGUI: a component of its own, added by SetDebug(system, true)");
        if (mGui != null && mAdd != null) res.Details.Add($"{game.FileOf(mAsm)}: MonoManager.OnGUI: a component of its own, added with the first onGUI subscriber");
        if (!apply) return res;

        // DamagedFlash.Start: ...; if (color.a == 0 && state == OFF) enabled = false
        {
            var b = fStart.Body; b.SimplifyMacros(); var il = b.GetILProcessor();
            foreach (var ret in b.Instructions.Where(i => i.OpCode.Code == Code.Ret).ToList())
            {
                var end = il.Create(OpCodes.Ret); il.InsertAfter(ret, end);
                ret.OpCode = OpCodes.Ldarg_0; ret.Operand = null;
                foreach (var i in new[] { il.Create(OpCodes.Ldflda, color), il.Create(OpCodes.Ldfld, m.ImportReference(alpha)), il.Create(OpCodes.Ldc_R4, 0f), il.Create(OpCodes.Bne_Un, end),
                                          il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Ldfld, state), il.Create(OpCodes.Brtrue, end),
                                          il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Ldc_I4_0), il.Create(OpCodes.Call, setEn) }) il.InsertBefore(end, i);
            }
            b.OptimizeMacros();
        }
        {
            var b = fTook.Body; b.SimplifyMacros(); var il = b.GetILProcessor(); var f = b.Instructions[0];
            foreach (var i in new[] { il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Ldc_I4_1), il.Create(OpCodes.Call, setEn) }) il.InsertBefore(f, i);
            b.OptimizeMacros();
        }

        Move(m, core, cGui, cSet, true);
        if (mGui != null && mAdd != null) { Move(mAsm.MainModule, mGui.DeclaringType, mGui, mAdd, false); game.MarkChanged(mAsm); }

        // the type's OnGUI renamed; a component beside it whose OnGUI calls it, added at the start of `when` (if its bool argument is true)
        void Move(ModuleDefinition mod, TypeDefinition t, MethodDefinition gui, MethodDefinition when, bool ifTrue)
        {
            MethodReference Imp(MethodReference x) => mod.ImportReference(x.Resolve());
            GenericInstanceMethod G(MethodDefinition g, TypeReference a) { var x = new GenericInstanceMethod(mod.ImportReference(g)); x.GenericArguments.Add(a); return x; }
            gui.Name = Moved; gui.IsPrivate = false; gui.IsPublic = true;
            var h = new TypeDefinition("", ifTrue ? HelperType : "AsmpatchMonoGui", TypeAttributes.Public | TypeAttributes.BeforeFieldInit | TypeAttributes.Class, mod.ImportReference(mono));
            mod.Types.Add(h);
            var hc = new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.SpecialName | MethodAttributes.RTSpecialName, mod.TypeSystem.Void);
            var ci = hc.Body.GetILProcessor(); ci.Emit(OpCodes.Ldarg_0); ci.Emit(OpCodes.Call, mod.ImportReference(ctor)); ci.Emit(OpCodes.Ret);
            h.Methods.Add(hc);
            var og = new MethodDefinition("OnGUI", MethodAttributes.Private | MethodAttributes.HideBySig, mod.TypeSystem.Void);
            var oi = og.Body.GetILProcessor();
            oi.Emit(OpCodes.Ldarg_0); oi.Emit(OpCodes.Call, Imp(getGo)); oi.Emit(OpCodes.Callvirt, G(get, t)); oi.Emit(OpCodes.Callvirt, gui); oi.Emit(OpCodes.Ret);
            h.Methods.Add(og);
            var b = when.Body; b.SimplifyMacros(); var il = b.GetILProcessor(); var f = b.Instructions[0];
            void Add(Instruction i) => il.InsertBefore(f, i);
            if (ifTrue) { Add(il.Create(OpCodes.Ldarg, when.Parameters[1])); Add(il.Create(OpCodes.Brfalse, f)); }
            foreach (var i in new[] { il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Call, Imp(getGo)), il.Create(OpCodes.Callvirt, G(get, h)), il.Create(OpCodes.Ldnull), il.Create(OpCodes.Call, Imp(isNull)), il.Create(OpCodes.Brfalse, f),
                                      il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Call, Imp(getGo)), il.Create(OpCodes.Callvirt, G(add, h)), il.Create(OpCodes.Pop) }) Add(i);
            b.OptimizeMacros();
        }
        game.MarkChanged(asm);
        return res;
    }
}

sealed class BlasphemousTrapPlanes : Patch
{
    public override string Name => "blasphemous-trap-planes";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "Blasphemous's fire traps' visibility test finds the main camera and its planes once a frame instead of once per trap";

    public override Result Run(Game game, bool apply)
    {
        const string HelperType = "<asmpatch>BlasphemousTrapPlanes";
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var t = m?.GetType("Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrapAudio");
        var md = t?.Methods.FirstOrDefault(x => x.Name == "IsTrapVisible" && x.Parameters.Count == 0 && x.HasBody);
        if (md == null) return Result.NotApplicable("no Blasphemous ElmFireTrapAudio.IsTrapVisible");
        var file = game.FileOf(asm);
        if (m.Types.Any(x => x.Name == HelperType)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: the fire traps share the camera's planes" } };
        var ins = md.Body.Instructions;
        var calls = ins.Where(i => i.Operand is MethodReference).Select(i => (MethodReference)i.Operand).ToList();
        if (calls.Count != 2 || calls[0].Name != "get_main" || calls[1].Name != "IsVisibleFrom") return Result.NotApplicable($"{file}: IsTrapVisible is not as this patch knows it");
        var vis = Cecil.TryResolve(calls[1].DeclaringType)?.Methods.FirstOrDefault(x => x.Name == "IsVisibleFrom" && x.HasBody);
        var vc = vis?.Body.Instructions.Where(i => i.Operand is MethodReference).Select(i => (MethodReference)i.Operand).ToList();
        if (vc == null || !vc.Select(x => x.Name).SequenceEqual(new[] { "CalculateFrustumPlanes", "get_bounds", "TestPlanesAABB" })) return Result.NotApplicable($"{file}: RendererExtensions.IsVisibleFrom is not as this patch knows it");
        var frame = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Time", "get_frameCount");
        if (frame == null) return Result.NotApplicable("no Time.frameCount");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: ElmFireTrapAudio.IsTrapVisible: the main camera's planes once a frame" } };
        if (!apply) return r;
        var ts = m.TypeSystem;
        var planesT = m.ImportReference(vc[0].Parameters[1].ParameterType);
        var planeT = ((ArrayType)planesT).ElementType;
        var h = new TypeDefinition("", HelperType, TypeAttributes.NotPublic | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.BeforeFieldInit | TypeAttributes.Class, ts.Object);
        m.Types.Add(h);
        var fFrame = new FieldDefinition("frame", FieldAttributes.Private | FieldAttributes.Static, ts.Int32);
        var fPlanes = new FieldDefinition("planes", FieldAttributes.Private | FieldAttributes.Static, planesT);
        h.Fields.Add(fFrame); h.Fields.Add(fPlanes);
        var c = new MethodDefinition("Visible", MethodAttributes.Assembly | MethodAttributes.Static | MethodAttributes.HideBySig, ts.Boolean);
        c.Parameters.Add(new ParameterDefinition("renderer", ParameterAttributes.None, m.ImportReference(vis.Parameters[0].ParameterType)));
        h.Methods.Add(c);
        var il = c.Body.GetILProcessor();
        Instruction made = il.Create(OpCodes.Nop), test = il.Create(OpCodes.Ldsfld, fPlanes);
        il.Emit(OpCodes.Ldsfld, fPlanes); il.Emit(OpCodes.Brtrue, made);
        il.Emit(OpCodes.Ldc_I4_6); il.Emit(OpCodes.Newarr, planeT); il.Emit(OpCodes.Stsfld, fPlanes);
        il.Emit(OpCodes.Ldc_I4_M1); il.Emit(OpCodes.Stsfld, fFrame);
        il.Append(made);
        il.Emit(OpCodes.Ldsfld, fFrame); il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Beq, test);
        // the frame is marked after the call: without a main camera every trap throws, as before
        il.Emit(OpCodes.Call, calls[0]); il.Emit(OpCodes.Ldsfld, fPlanes); il.Emit(OpCodes.Call, m.ImportReference(vc[0]));
        il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Stsfld, fFrame);
        il.Append(test);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Callvirt, m.ImportReference(vc[1])); il.Emit(OpCodes.Call, m.ImportReference(vc[2])); il.Emit(OpCodes.Ret);
        // IsTrapVisible: Camera.main goes, IsVisibleFrom(renderer, camera) -> Visible(renderer)
        var mi = md.Body.GetILProcessor();
        var second = ins.First(i => i.Operand == calls[1]);
        mi.Remove(ins.First(i => i.Operand == calls[0]));
        second.Operand = c;
        game.MarkChanged(asm);
        return r;
    }
}

sealed class SmartCollidersManyHits : Patch
{
    public override string Name => "smartcolliders-many-hits";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "with smartcolliders-raycast: a ray with 2 - 31 hits is asked once, not twice (the ground distance's endless rays)";

    public override Result Run(Game game, bool apply)
    {
        foreach (var asm in game.GameAssemblies)
        {
            var m = asm.MainModule;
            var h = m.Types.FirstOrDefault(x => x.Name == "<asmpatch>SmartCollidersRaycast");
            var cast = h?.Methods.FirstOrDefault(x => x.Name == "Cast");
            if (cast == null) continue;
            var file = game.FileOf(asm);
            var buf = h.Fields.First(f => f.Name == "buf");
            if (h.Fields.Any(f => f.Name == "many")) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: rays with many hits are asked once" } };
            var b = cast.Body;
            // the buffer's size (ldc 2, newarr, stsfld buf) and the last RaycastAll (the answer for two and more)
            var st = b.Instructions.FirstOrDefault(i => i.OpCode.Code == Code.Stsfld && i.Operand == buf);
            var size = st?.Previous?.Previous;
            var all = b.Instructions.LastOrDefault(i => i.Operand is MethodReference r && r.Name == "RaycastAll");
            var arrCopy = BlasphemousCatalogs.Lib(game, m, "System.Array", "Copy", "System.Array", "System.Array", "System.Int32");
            if (size == null || Cecil.ConstInt(size) != 2 || all?.Next?.OpCode.Code != Code.Ret || arrCopy == null) return Result.Failed($"{file}: SmartCollidersRaycast.Cast is not as this patch knows it");
            var res = new Result { Outcome = Outcome.Applied, Details = { $"{file}: SmartCollider2D's rays: up to 31 hits from one query" } };
            if (!apply) return res;
            h.Fields.Add(new FieldDefinition("many", FieldAttributes.Private | FieldAttributes.Static, m.TypeSystem.Int32));
            b.SimplifyMacros();
            size.OpCode = OpCodes.Ldc_I4; size.Operand = 32;
            // before the arguments of that RaycastAll: if (n < 32) { a = new RaycastHit2D[n]; Array.Copy(buf, a, n); return a; }
            var first = all.Previous.Previous.Previous.Previous;
            var arrT = (ArrayType)buf.FieldType;
            var a = new VariableDefinition(arrT); b.Variables.Add(a);
            var il = b.GetILProcessor(); var n = b.Variables[0];
            // branches to `first` (n >= 2) must reach the new test: it takes over first's place
            var goOn = il.Create(first.OpCode, (ParameterDefinition)first.Operand);
            il.InsertAfter(first, goOn);
            first.OpCode = OpCodes.Ldloc; first.Operand = n;
            foreach (var i in new[] { il.Create(OpCodes.Ldc_I4, 32), il.Create(OpCodes.Bge, goOn), il.Create(OpCodes.Ldloc, n), il.Create(OpCodes.Newarr, arrT.ElementType), il.Create(OpCodes.Stloc, a),
                                      il.Create(OpCodes.Ldsfld, buf), il.Create(OpCodes.Ldloc, a), il.Create(OpCodes.Ldloc, n), il.Create(OpCodes.Call, arrCopy), il.Create(OpCodes.Ldloc, a), il.Create(OpCodes.Ret) }) il.InsertBefore(goOn, i);
            b.OptimizeMacros();
            game.MarkChanged(asm);
            return res;
        }
        return Result.NotApplicable("no smartcolliders-raycast helper");
    }
}
