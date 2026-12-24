// Animators nobody sees (kind Optimize, opt-in). Every Animator of Blasphemous is "always animate": Sierpes's arena on
// the G350 spends 6.8 ms of UnityMain's frame on 172 of them, 48 in view (UA_PROF, 2026-12-23).
//
// blasphemous-traps-rest: the fire traps (ElmFireTrap: 85 in that arena). Their controller has two states a trap stays in,
// "Burning" (a looping flame, the collider's enabled curve constantly on) and "Hidden" (no sprite, collider off), and
// two it passes through, whose clips carry the events that switch the collider and play the sounds. Everything that
// makes a trap change goes through ElmFireTrap.Animator. Patched: a trap that has been in one of the two resting
// states for some frames gets the culling mode CullCompletely (Unity then evaluates it only while one of its renderers
// is in view); the Animator property's getter sets it back to AlwaysAnimate before its caller sets a trigger or plays a
// state, and so does the trap's OnDisable (a re-enabled Animator starts over). So a trap's collider, its events and its
// sounds come when they did; only the flame's loop, started at a random frame anyway, stands still out of view.
//
// blasphemous-flames-rest: scenery flames and lamps whose controller is one looping state of one clip that changes only
// the sprite, with no events, no parameters and no empty sprite (the game's data, all 696 controllers read): their
// Animators get CullCompletely as their scene loads. Found by the controller's name; the list is Names below. Scenery
// whose pieces have to stay in step (gears, tiled grass and fog) is not in it.
using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

namespace AsmPatch;

sealed class BlasphemousTrapsRest : Patch
{
    public override string Name => "blasphemous-traps-rest";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "Blasphemous's fire traps: a trap out of view that only burns (or is hidden) is not animated until something changes it";

    const string Ns = "Gameplay.GameControllers.Environment.Traps.FireTrap.", RestF = "asmpatchRests", WokeF = "asmpatchWoke", Tick = "asmpatchRest";
    const int Settled = 8;   // frames after the last use of the Animator before a trap may rest

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var trap = m?.GetType(Ns + "ElmFireTrap");
        var audio = m?.GetType(Ns + "ElmFireTrapAudio");
        if (trap == null || audio == null) return Result.NotApplicable("no Blasphemous ElmFireTrap");
        var file = game.FileOf(asm);
        if (trap.Fields.Any(f => f.Name == RestF)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: ElmFireTrap: rests out of view" } };
        MethodDefinition M(TypeDefinition t, string n) => t.Methods.FirstOrDefault(x => x.Name == n && x.Parameters.Count == 0 && x.HasBody);
        var get = M(trap, "get_Animator"); var up = M(audio, "Update"); var dis = M(audio, "OnDisable");
        var link = audio.Fields.FirstOrDefault(f => f.FieldType == trap || f.FieldType.FullName == trap.FullName);
        var back = get?.Body.Instructions.Select(i => i.Operand).OfType<FieldReference>().FirstOrDefault()?.Resolve();
        if (up == null || dis == null || link == null || back == null || get.Body.Instructions.Count != 3) return Result.NotApplicable($"{file}: ElmFireTrap(Audio) is not as this patch knows it");
        const string An = "UnityEngine.Animator", St = "UnityEngine.AnimatorStateInfo";
        var frame = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Time", "get_frameCount");
        var cull = BlasphemousCatalogs.Lib(game, m, An, "set_cullingMode", "UnityEngine.AnimatorCullingMode");
        var trans = BlasphemousCatalogs.Lib(game, m, An, "IsInTransition", "System.Int32");
        var state = BlasphemousCatalogs.Lib(game, m, An, "GetCurrentAnimatorStateInfo", "System.Int32");
        var isName = BlasphemousCatalogs.Lib(game, m, St, "IsName", "System.String");
        var alive = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Object", "op_Implicit", "UnityEngine.Object");
        if (new[] { frame, cull, trans, state, isName, alive }.Any(x => x == null)) return Result.NotApplicable("an engine method this patch calls is missing");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: ElmFireTrap: a burning or hidden trap out of view is not animated until its Animator is used" } };
        if (!apply) return r;
        var ts = m.TypeSystem;
        var fRest = new FieldDefinition(RestF, FieldAttributes.Assembly | FieldAttributes.NotSerialized, ts.Boolean);
        var fWoke = new FieldDefinition(WokeF, FieldAttributes.Assembly | FieldAttributes.NotSerialized, ts.Int32);
        trap.Fields.Add(fRest); trap.Fields.Add(fWoke);

        // Animator { get }: awake again, and the frame noted
        get.Body.Instructions.Clear();
        var il = get.Body.GetILProcessor();
        Instruction note = il.Create(OpCodes.Ldarg_0), ret = il.Create(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, fRest); il.Emit(OpCodes.Brfalse, note);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Stfld, fRest);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Call, alive); il.Emit(OpCodes.Brfalse, note);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Callvirt, cull);   // AlwaysAnimate
        il.Append(note); il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Stfld, fWoke);
        il.Append(ret); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Ret);

        // asmpatchRest(): called for each trap once a frame by its audio's Update
        var t = new MethodDefinition(Tick, MethodAttributes.Assembly | MethodAttributes.HideBySig, ts.Void);
        t.Body.InitLocals = true;
        var info = new VariableDefinition(m.ImportReference(isName.DeclaringType));
        t.Body.Variables.Add(info);
        trap.Methods.Add(t);
        il = t.Body.GetILProcessor();
        Instruction end = il.Create(OpCodes.Ret), rest = il.Create(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, fRest); il.Emit(OpCodes.Brtrue, end);
        il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, fWoke); il.Emit(OpCodes.Sub); il.Emit(OpCodes.Ldc_I4, Settled); il.Emit(OpCodes.Blt, end);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Call, alive); il.Emit(OpCodes.Brfalse, end);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Callvirt, trans); il.Emit(OpCodes.Brtrue, end);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Callvirt, state); il.Emit(OpCodes.Stloc, info);
        il.Emit(OpCodes.Ldloca, info); il.Emit(OpCodes.Ldstr, "Burning"); il.Emit(OpCodes.Call, isName); il.Emit(OpCodes.Brtrue, rest);
        il.Emit(OpCodes.Ldloca, info); il.Emit(OpCodes.Ldstr, "Hidden"); il.Emit(OpCodes.Call, isName); il.Emit(OpCodes.Brfalse, end);
        il.Append(rest); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Stfld, fRest);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, back); il.Emit(OpCodes.Ldc_I4_2); il.Emit(OpCodes.Callvirt, cull);   // CullCompletely
        il.Append(end);

        // ElmFireTrapAudio: Update -> trap.asmpatchRest(); OnDisable -> trap.Animator (awake)
        void First(MethodDefinition md, MethodDefinition call, bool pop)
        {
            md.Body.SimplifyMacros();
            var p = md.Body.GetILProcessor(); var f = md.Body.Instructions[0];
            p.InsertBefore(f, p.Create(OpCodes.Ldarg_0)); p.InsertBefore(f, p.Create(OpCodes.Ldfld, link)); p.InsertBefore(f, p.Create(OpCodes.Brfalse, f));
            p.InsertBefore(f, p.Create(OpCodes.Ldarg_0)); p.InsertBefore(f, p.Create(OpCodes.Ldfld, link)); p.InsertBefore(f, p.Create(OpCodes.Callvirt, call));
            if (pop) p.InsertBefore(f, p.Create(OpCodes.Pop));
            md.Body.OptimizeMacros();
        }
        First(up, t, false); First(dis, get, true);
        game.MarkChanged(asm);
        return r;
    }
}

sealed class BlasphemousFlamesRest : Patch
{
    public override string Name => "blasphemous-flames-rest";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "Blasphemous's scenery flames and lamps (one looping sprite clip, nothing else) are animated only in view";

    internal static readonly string[] Names = { "ship-flame-1", "ship-flame-2", "ship-flame-3", "DMK_staticFire", "1cCandleGroup", "2cCandleGroup", "3cCandleGroup", "4cCandleGroup",
        "lamp15", "lamp16", "lamp17", "lamp18", "lamp19", "lamp20", "lamp21", "MiriamLamp", "NavalCaveLamp", "Lantern4", "Brazier1", "Brazier2", "Brazier3", "ossary_candle_2", "merchantTentLamp" };
    const string HelperType = "<asmpatch>BlasphemousFlamesRest", CoreT = "Framework.Managers.Core";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var core = m?.GetType(CoreT);
        var awake = core?.Methods.FirstOrDefault(x => x.Name == "Awake" && x.Parameters.Count == 0 && x.HasBody);
        if (awake == null) return Result.NotApplicable("no Blasphemous Core.Awake");
        var file = game.FileOf(asm);
        if (m.Types.Any(x => x.Name == HelperType)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: scenery flames rest out of view" } };
        TypeDefinition T(string n) => game.Assemblies.Select(a => a.MainModule.GetType(n)).FirstOrDefault(x => x != null);
        var sm = T("UnityEngine.SceneManagement.SceneManager"); var go = T("UnityEngine.GameObject"); var an = T("UnityEngine.Animator"); var act = T("UnityEngine.Events.UnityAction`2");
        var add = sm?.Methods.FirstOrDefault(x => x.Name == "add_sceneLoaded");
        var kids = go?.Methods.FirstOrDefault(x => x.Name == "GetComponentsInChildren" && x.HasGenericParameters && x.Parameters.Count == 1 && x.ReturnType is ArrayType);
        var roots = BlasphemousCatalogs.Lib(game, m, "UnityEngine.SceneManagement.Scene", "GetRootGameObjects");
        var ctl = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Animator", "get_runtimeAnimatorController");
        var name = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Object", "get_name");
        var alive = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Object", "op_Implicit", "UnityEngine.Object");
        var cull = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Animator", "set_cullingMode", "UnityEngine.AnimatorCullingMode");
        var index = BlasphemousCatalogs.Lib(game, m, "System.Array", "IndexOf", "System.Array", "System.Object");
        var ctor = act?.Methods.FirstOrDefault(x => x.IsConstructor && x.Parameters.Count == 2);
        if (add == null || kids == null || ctor == null || new[] { roots, ctl, name, alive, cull, index }.Any(x => x == null)) return Result.NotApplicable("an engine method this patch calls is missing");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: {Names.Length} scenery flame and lamp controllers: animated only in view, set as their scene loads" } };
        if (!apply) return r;
        var ts = m.TypeSystem;
        var h = new TypeDefinition("", HelperType, TypeAttributes.NotPublic | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.BeforeFieldInit | TypeAttributes.Class, ts.Object);
        m.Types.Add(h);
        var fNames = new FieldDefinition("names", FieldAttributes.Private | FieldAttributes.Static, new ArrayType(ts.String));
        h.Fields.Add(fNames);
        var evT = (GenericInstanceType)add.Parameters[0].ParameterType;
        var c = new MethodDefinition("Loaded", MethodAttributes.Assembly | MethodAttributes.Static | MethodAttributes.HideBySig, ts.Void);
        c.Parameters.Add(new ParameterDefinition("scene", ParameterAttributes.None, m.ImportReference(evT.GenericArguments[0])));
        c.Parameters.Add(new ParameterDefinition("mode", ParameterAttributes.None, m.ImportReference(evT.GenericArguments[1])));
        h.Methods.Add(c);
        TypeReference goR = m.ImportReference(go), anR = m.ImportReference(an);
        c.Body.InitLocals = true;
        VariableDefinition V(TypeReference x) { var v = new VariableDefinition(x); c.Body.Variables.Add(v); return v; }
        var rs = V(new ArrayType(goR)); var i = V(ts.Int32); var ans = V(new ArrayType(anR)); var j = V(ts.Int32); var a = V(anR);
        var kidsG = new GenericInstanceMethod(m.ImportReference(kids)); kidsG.GenericArguments.Add(anR);
        var il = c.Body.GetILProcessor();
        Instruction made = il.Create(OpCodes.Ldarga, c.Parameters[0]), iTest = il.Create(OpCodes.Ldloc, i), iBody = il.Create(OpCodes.Ldloc, rs),
                    jTest = il.Create(OpCodes.Ldloc, j), jBody = il.Create(OpCodes.Ldloc, ans), jNext = il.Create(OpCodes.Ldloc, j);
        il.Emit(OpCodes.Ldsfld, fNames); il.Emit(OpCodes.Brtrue, made);
        il.Emit(OpCodes.Ldc_I4, Names.Length); il.Emit(OpCodes.Newarr, ts.String);
        for (int k = 0; k < Names.Length; k++) { il.Emit(OpCodes.Dup); il.Emit(OpCodes.Ldc_I4, k); il.Emit(OpCodes.Ldstr, Names[k]); il.Emit(OpCodes.Stelem_Ref); }
        il.Emit(OpCodes.Stsfld, fNames);
        il.Append(made); il.Emit(OpCodes.Call, roots); il.Emit(OpCodes.Stloc, rs); il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Stloc, i); il.Emit(OpCodes.Br, iTest);
        il.Append(iBody); il.Emit(OpCodes.Ldloc, i); il.Emit(OpCodes.Ldelem_Ref); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Callvirt, kidsG); il.Emit(OpCodes.Stloc, ans);
        il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Stloc, j); il.Emit(OpCodes.Br, jTest);
        il.Append(jBody); il.Emit(OpCodes.Ldloc, j); il.Emit(OpCodes.Ldelem_Ref); il.Emit(OpCodes.Stloc, a);
        il.Emit(OpCodes.Ldloc, a); il.Emit(OpCodes.Callvirt, ctl); il.Emit(OpCodes.Call, alive); il.Emit(OpCodes.Brfalse, jNext);
        il.Emit(OpCodes.Ldsfld, fNames); il.Emit(OpCodes.Ldloc, a); il.Emit(OpCodes.Callvirt, ctl); il.Emit(OpCodes.Callvirt, name); il.Emit(OpCodes.Call, index);
        il.Emit(OpCodes.Ldc_I4_0); il.Emit(OpCodes.Blt, jNext);
        il.Emit(OpCodes.Ldloc, a); il.Emit(OpCodes.Ldc_I4_2); il.Emit(OpCodes.Callvirt, cull);   // CullCompletely
        il.Append(jNext); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Add); il.Emit(OpCodes.Stloc, j);
        il.Append(jTest); il.Emit(OpCodes.Ldloc, ans); il.Emit(OpCodes.Ldlen); il.Emit(OpCodes.Conv_I4); il.Emit(OpCodes.Blt, jBody);
        il.Emit(OpCodes.Ldloc, i); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Add); il.Emit(OpCodes.Stloc, i);
        il.Append(iTest); il.Emit(OpCodes.Ldloc, rs); il.Emit(OpCodes.Ldlen); il.Emit(OpCodes.Conv_I4); il.Emit(OpCodes.Blt, iBody);
        il.Emit(OpCodes.Ret);
        c.Body.OptimizeMacros();

        // Core.Awake: SceneManager.sceneLoaded += Loaded
        var evR = m.ImportReference(evT);
        var ctorR = new MethodReference(".ctor", ts.Void, evR) { HasThis = true };
        ctorR.Parameters.Add(new ParameterDefinition(ts.Object)); ctorR.Parameters.Add(new ParameterDefinition(ts.IntPtr));
        var ai = awake.Body.GetILProcessor(); var f = awake.Body.Instructions[0];
        foreach (var x in new[] { ai.Create(OpCodes.Ldnull), ai.Create(OpCodes.Ldftn, c), ai.Create(OpCodes.Newobj, ctorR), ai.Create(OpCodes.Call, m.ImportReference(add)) }) ai.InsertBefore(f, x);
        game.MarkChanged(asm);
        return r;
    }
}

// empty-updates: Unity calls a script's Update, LateUpdate and FixedUpdate whenever the script has one, also when its
// body is empty (what a new script's template leaves behind): a call from native code a frame for each object
// (CircleAttackArea.Update in Blasphemous: 85 in Sierpes's arena). Patched: such a method (its body only `return`, not
// virtual, called or taken by nothing in the game) gets another name, so Unity does not find it.
sealed class EmptyUpdates : Patch
{
    public override string Name => "empty-updates";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "scripts' empty Update, LateUpdate and FixedUpdate methods are renamed, so Unity does not call them every frame";

    static readonly HashSet<string> Messages = new() { "Update", "LateUpdate", "FixedUpdate" };

    public override Result Run(Game game, bool apply)
    {
        var r = new Result { Outcome = Outcome.Applied };
        var found = new List<(AssemblyDefinition, MethodDefinition)>(); var used = new HashSet<string>(); int renamed = 0;
        foreach (var a in game.GameAssemblies)
            foreach (var t in a.MainModule.GetTypes())
                foreach (var x in t.Methods)
                {
                    if (x.Name.StartsWith("asmpatchEmpty")) renamed++;
                    if (!x.HasBody) continue;
                    foreach (var o in x.Body.Instructions) if (o.Operand is MethodReference mr && Messages.Contains(mr.Name)) used.Add(mr.DeclaringType.GetElementType().FullName + "." + mr.Name);
                    if (Messages.Contains(x.Name) && x.Parameters.Count == 0 && !x.IsStatic && !x.IsVirtual && x.ReturnType.MetadataType == MetadataType.Void
                        && x.Body.Instructions.All(o => o.OpCode == OpCodes.Nop || o.OpCode == OpCodes.Ret) && Behaviour(t)) found.Add((a, x));
                }
        found.RemoveAll(f => used.Contains(f.Item2.DeclaringType.FullName + "." + f.Item2.Name) || Hides(f.Item2));
        if (found.Count == 0) return renamed > 0 ? new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{renamed} empty methods renamed" } } : Result.NotApplicable("no empty Update methods");
        foreach (var g in found.GroupBy(f => f.Item1)) r.Details.Add($"{game.FileOf(g.Key)}: {g.Count()} empty Update/LateUpdate/FixedUpdate methods: renamed");
        if (!apply) return r;
        foreach (var (a, x) in found) { x.Name = "asmpatchEmpty" + x.Name; game.MarkChanged(a); }
        return r;
    }

    static bool Behaviour(TypeDefinition t)
    {
        for (int n = 0; t?.BaseType != null && n < 32; n++) { if (t.BaseType.FullName == "UnityEngine.MonoBehaviour") return true; t = Cecil.TryResolve(t.BaseType); }
        return false;
    }

    // an empty method that hides a base class's of the same name: without it Unity would call the base's
    static bool Hides(MethodDefinition x)
    {
        for (var t = x.DeclaringType.BaseType; t != null;)
        {
            var d = Cecil.TryResolve(t); if (d == null) return true;
            if (d.Methods.Any(y => y.Name == x.Name)) return true;
            t = d.BaseType;
        }
        return false;
    }
}
