// Values the engine is asked for many times a frame (kind Optimize, opt-in; found with UA_PROF on the G350, 2026-12-23).
//
// camera-main-frame: Camera.main walks the objects tagged MainCamera and their components at every call (Blasphemous's
// Mother of Mothers room: 0.35 ms a frame from a dozen scripts). Patched: the game's calls go to a helper that asks once a
// frame and answers with that camera for the rest of the frame while it is still there, active and enabled; without one
// it asks every time. A second main camera switched on beside the first is seen from the next frame.
//
// blasphemous-npc-inputs: every walking enemy's NPCInputs.Update asks the engine's Input for the same buttons and axes by
// name (0.28 ms with eight). Patched: each once a frame, shared: Input's state only changes between frames.
//
// smartcolliders-prerender: a SmartRectCollider2D sets its object's position before and after every camera (to where its
// collision pass left it, and back), also when it is there already. Patched: only when the two differ (compared exactly)
// or pixel snapping is on; after the camera only what was moved is put back.
using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

namespace AsmPatch;

static class FrameValues
{
    // a static helper class in m, or null if it is there already
    internal static TypeDefinition Helper(ModuleDefinition m, string name)
    {
        if (m.Types.Any(x => x.Name == name)) return null;
        var h = new TypeDefinition("", name, TypeAttributes.NotPublic | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.BeforeFieldInit | TypeAttributes.Class, m.TypeSystem.Object);
        m.Types.Add(h);
        return h;
    }
    internal static FieldDefinition Static(TypeDefinition h, string name, TypeReference t)
    {
        var f = new FieldDefinition(name, FieldAttributes.Private | FieldAttributes.Static, t); h.Fields.Add(f); return f;
    }
}

sealed class CameraMainFrame : Patch
{
    public override string Name => "camera-main-frame";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "the game's Camera.main calls search for the camera once a frame, not at every call";
    const string HelperType = "<asmpatch>CameraMainFrame";

    public override Result Run(Game game, bool apply)
    {
        var r = new Result { Outcome = Outcome.Applied };
        bool done = false;
        foreach (var a in game.GameAssemblies)
        {
            var m = a.MainModule;
            if (m.Types.Any(x => x.Name == HelperType)) { done = true; continue; }
            var sites = m.GetTypes().SelectMany(t => t.Methods).Where(x => x.HasBody).SelectMany(x => x.Body.Instructions)
                .Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference { Name: "get_main" } c && c.DeclaringType.FullName == "UnityEngine.Camera").ToList();
            if (sites.Count == 0) continue;
            var frame = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Time", "get_frameCount");
            var alive = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Object", "op_Implicit", "UnityEngine.Object");
            var on = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Behaviour", "get_isActiveAndEnabled");
            if (frame == null || alive == null || on == null) return Result.NotApplicable("an engine method this patch calls is missing");
            r.Details.Add($"{game.FileOf(a)}: {sites.Count} Camera.main calls: one search a frame");
            if (!apply) continue;
            var main = (MethodReference)sites[0].Operand;
            var h = FrameValues.Helper(m, HelperType);
            var fF = FrameValues.Static(h, "frame", m.TypeSystem.Int32); var fC = FrameValues.Static(h, "camera", main.ReturnType);
            var g = new MethodDefinition("Main", MethodAttributes.Assembly | MethodAttributes.Static | MethodAttributes.HideBySig, main.ReturnType);
            h.Methods.Add(g);
            var il = g.Body.GetILProcessor(); var ask = il.Create(OpCodes.Call, main);
            il.Emit(OpCodes.Ldsfld, fC); il.Emit(OpCodes.Call, alive); il.Emit(OpCodes.Brfalse, ask);
            il.Emit(OpCodes.Ldsfld, fF); il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Bne_Un, ask);
            il.Emit(OpCodes.Ldsfld, fC); il.Emit(OpCodes.Callvirt, on); il.Emit(OpCodes.Brfalse, ask);
            il.Emit(OpCodes.Ldsfld, fC); il.Emit(OpCodes.Ret);
            il.Append(ask); il.Emit(OpCodes.Stsfld, fC); il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Stsfld, fF); il.Emit(OpCodes.Ldsfld, fC); il.Emit(OpCodes.Ret);
            foreach (var s in sites) s.Operand = g;
            game.MarkChanged(a);
        }
        if (r.Details.Count > 0) return r;
        return done ? new Result { Outcome = Outcome.AlreadyApplied, Details = { "Camera.main: once a frame" } } : Result.NotApplicable("no Camera.main calls");
    }
}

sealed class BlasphemousNpcInputs : Patch
{
    public override string Name => "blasphemous-npc-inputs";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "Blasphemous's enemies share the frame's Input buttons and axes instead of asking for them each";
    const string HelperType = "<asmpatch>BlasphemousNpcInputs";

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var m = asm?.MainModule;
        var t = m?.GetType("Gameplay.GameControllers.Enemies.Framework.IA.NPCInputs");
        if (t == null) return Result.NotApplicable("no Blasphemous NPCInputs");
        var file = game.FileOf(asm);
        if (m.Types.Any(x => x.Name == HelperType)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: NPCInputs: shared inputs" } };
        var sites = t.Methods.Where(x => x.HasBody).SelectMany(x => x.Body.Instructions.Select(i => (x, i)))
            .Where(p => p.i.OpCode == OpCodes.Call && p.i.Operand is MethodReference c && c.DeclaringType.FullName == "UnityEngine.Input" && c.Parameters.Count == 1 && p.i.Previous?.OpCode == OpCodes.Ldstr).ToList();
        var frame = BlasphemousCatalogs.Lib(game, m, "UnityEngine.Time", "get_frameCount");
        if (sites.Count == 0 || frame == null) return Result.NotApplicable($"{file}: NPCInputs is not as this patch knows it");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: NPCInputs: {sites.Count} Input questions, each asked once a frame for all enemies" } };
        if (!apply) return r;
        var h = FrameValues.Helper(m, HelperType);
        var made = new Dictionary<string, MethodDefinition>();
        foreach (var (md, i) in sites)
        {
            var c = (MethodReference)i.Operand; var arg = (string)i.Previous.Operand; var key = c.Name + "_" + arg;
            if (!made.TryGetValue(key, out var g))
            {
                // the frame is kept plus one: 0 = never asked
                var fF = FrameValues.Static(h, key + "Frame", m.TypeSystem.Int32); var fV = FrameValues.Static(h, key + "Value", c.ReturnType);
                g = new MethodDefinition(key, MethodAttributes.Assembly | MethodAttributes.Static | MethodAttributes.HideBySig, c.ReturnType);
                h.Methods.Add(g); made[key] = g;
                var il = g.Body.GetILProcessor(); var have = il.Create(OpCodes.Ldsfld, fV);
                il.Emit(OpCodes.Ldsfld, fF); il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Add); il.Emit(OpCodes.Beq, have);
                il.Emit(OpCodes.Ldstr, arg); il.Emit(OpCodes.Call, c); il.Emit(OpCodes.Stsfld, fV);
                il.Emit(OpCodes.Call, frame); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Add); il.Emit(OpCodes.Stsfld, fF);
                il.Append(have); il.Emit(OpCodes.Ret);
            }
            i.Previous.OpCode = OpCodes.Nop; i.Previous.Operand = null; i.Operand = g;
        }
        game.MarkChanged(asm);
        return r;
    }
}

sealed class SmartCollidersPreRender : Patch
{
    public override string Name => "smartcolliders-prerender";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary => "Smart Colliders move an object for a camera (and back) only when it is not where it has to be already";
    const string Moved = "asmpatchMoved";

    public override Result Run(Game game, bool apply)
    {
        AssemblyDefinition asm = null; TypeDefinition t = null;
        foreach (var a in game.GameAssemblies) { t = a.MainModule.GetType("CreativeSpore.SmartColliders.SmartRectCollider2D"); if (t != null) { asm = a; break; } }
        if (t == null) return Result.NotApplicable("no Smart Colliders");
        var file = game.FileOf(asm); var m = asm.MainModule;
        if (t.Fields.Any(f => f.Name == Moved)) return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{file}: SmartRectCollider2D moves only when needed" } };
        MethodDefinition pre = t.Methods.FirstOrDefault(x => x.Name == "_OnPreCull" && x.HasBody), post = t.Methods.FirstOrDefault(x => x.Name == "_OnPostRender" && x.HasBody);
        FieldDefinition F(string n) => t.Fields.FirstOrDefault(f => f.Name == n) ?? Cecil.TryResolve(t.BaseType)?.Fields.FirstOrDefault(f => f.Name == n);
        var fPre = F("m_preRenderPos"); var fSet = F("m_preRenderPosSet"); var fPrev = F("m_prevPos"); var fFix = F("m_fixPositionBeforeRender"); 
        // the property's field
        var fSnap = t.Methods.FirstOrDefault(x => x.Name == "get_PixelSnapEnabled" && x.HasBody)?.Body.Instructions.Select(i => i.Operand).OfType<FieldReference>().FirstOrDefault()?.Resolve();
        string[] Calls(MethodDefinition x) => x.Body.Instructions.Where(i => i.Operand is MethodReference).Select(i => ((MethodReference)i.Operand).Name).ToArray();
        if (pre == null || post == null || new[] { fPre, fSet, fPrev, fFix, fSnap }.Any(f => f == null) || Calls(pre).Take(4).SequenceEqual(new[] { "get_transform", "get_position", "get_transform", "set_position" }) == false
            || !Calls(post).SequenceEqual(new[] { "get_transform", "set_position" })) return Result.NotApplicable($"{file}: SmartRectCollider2D's camera callbacks are not as this patch knows them");
        // the write of m_prevPos: ldarg.0, get_transform, ldarg.0, ldfld m_prevPos, set_position
        var pb = pre.Body.Instructions;
        var w = pb.First(i => i.Operand is MethodReference { Name: "set_position" });
        var start = w.Previous.Previous.Previous.Previous;
        if (w.Previous.Operand is not FieldReference pf || pf.Name != "m_prevPos" || start.OpCode != OpCodes.Ldarg_0 || pb.Any(i => i.Operand == start)) return Result.NotApplicable($"{file}: _OnPreCull is not as this patch knows it");
        var r = new Result { Outcome = Outcome.Applied, Details = { $"{file}: SmartRectCollider2D: moved for a camera only when it is not at its last collision position" } };
        if (!apply) return r;
        var fMoved = new FieldDefinition(Moved, FieldAttributes.Private | FieldAttributes.NotSerialized, m.TypeSystem.Boolean);
        t.Fields.Add(fMoved);
        var v3 = fPre.FieldType; FieldReference C(string n) => new(n, m.TypeSystem.Single, v3);
        pre.Body.SimplifyMacros();
        var il = pre.Body.GetILProcessor();
        var end = pre.Body.Instructions.Last(i => i.OpCode == OpCodes.Ret);
        void Add(params Instruction[] x) { foreach (var i in x) il.InsertBefore(start, i); }
        var move = il.Create(OpCodes.Ldarg, pre.Body.ThisParameter);
        // if (!PixelSnapEnabled && !moved && m_preRenderPos is m_prevPos) return; moved = true;
        Add(il.Create(OpCodes.Ldarg, pre.Body.ThisParameter), il.Create(OpCodes.Ldfld, fSnap), il.Create(OpCodes.Brtrue, move));
        Add(il.Create(OpCodes.Ldarg, pre.Body.ThisParameter), il.Create(OpCodes.Ldfld, fMoved), il.Create(OpCodes.Brtrue, move));
        foreach (var n in new[] { "x", "y", "z" })
            Add(il.Create(OpCodes.Ldarg, pre.Body.ThisParameter), il.Create(OpCodes.Ldflda, fPre), il.Create(OpCodes.Ldfld, C(n)),
                il.Create(OpCodes.Ldarg, pre.Body.ThisParameter), il.Create(OpCodes.Ldflda, fPrev), il.Create(OpCodes.Ldfld, C(n)), il.Create(OpCodes.Bne_Un, move));
        Add(il.Create(OpCodes.Br, end), move, il.Create(OpCodes.Ldc_I4_1), il.Create(OpCodes.Stfld, fMoved));
        pre.Body.OptimizeMacros();
        // _OnPostRender: if (moved || !m_preRenderPosSet) { position = m_preRenderPos; moved = false; } m_preRenderPosSet = false;
        var body = post.Body.Instructions; var first = body[0]; var set = body.First(i => i.Operand is MethodReference { Name: "set_position" });
        var il2 = post.Body.GetILProcessor(); var after = set.Next;
        foreach (var i in new[] { il2.Create(OpCodes.Ldarg_0), il2.Create(OpCodes.Ldfld, fMoved), il2.Create(OpCodes.Brtrue, first), il2.Create(OpCodes.Ldarg_0), il2.Create(OpCodes.Ldfld, fSet), il2.Create(OpCodes.Brtrue, after) }) il2.InsertBefore(first, i);
        foreach (var i in new[] { il2.Create(OpCodes.Ldarg_0), il2.Create(OpCodes.Ldc_I4_0), il2.Create(OpCodes.Stfld, fMoved) }) il2.InsertBefore(after, i);
        game.MarkChanged(asm);
        return r;
    }
}
