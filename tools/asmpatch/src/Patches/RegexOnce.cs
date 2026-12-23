// regex-once (kind Optimize, opt-in). A method that does
//   Regex r = new Regex("constant"); ... r.Match(x) ...
// parses and compiles the same pattern at every call: hundreds of objects and some tenths of a millisecond to
// milliseconds each on a handheld. Blasphemous's NewMapManager.GetZoneKeyFromBundleName does it, through
// LevelManager.SetPlayerSafePosition, each time the player's safe position is written in a level that names its own
// guilt position (its boss arenas): 0.4 MB/s, 60 % of the game's garbage there (UA_ALLOC_CENSUS, boss rush, G350).
// Patched: the first call makes the Regex and an added static field keeps it; later calls use that one.
// A Regex is immutable (a Match keeps its own state), so the methods return the same. Checked at patch time, per
// site: the pattern is a string constant, the constructor Regex(string), the object is used from
// the stack once, or stored in a local that is written once, and only as the receiver of Regex's own methods (never returned, stored, passed,
// compared or locked, no address taken): nothing can see that it is the same object. A pattern that throws throws at
// every call as before (nothing is kept).
using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

namespace AsmPatch;

sealed class RegexOnce : Patch
{
    public override string Name => "regex-once";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary =>
        "new Regex(\"constant\") used only inside its method is made once and kept, not parsed at every call (less garbage, the same matches; opt-in)";

    const string RegexT = "System.Text.RegularExpressions.Regex", HelperType = "<asmpatch>RegexOnce";

    public override Result Run(Game game, bool apply)
    {
        var r = new Result { Outcome = Outcome.Applied };
        bool done = false;
        foreach (var asm in game.GameAssemblies)
        {
            var m = asm.MainModule;
            if (m.Types.Any(t => t.Name == HelperType)) { done = true; continue; }
            var sites = new List<(MethodDefinition md, Instruction make)>();
            foreach (var t in Cecil.AllTypes(m))
                foreach (var md in t.Methods.Where(x => x.HasBody && !(x.IsConstructor && x.IsStatic)))
                    foreach (var i in md.Body.Instructions)
                        if (IsMake(i) && OnlyReceiver(md, i)) sites.Add((md, i));
            if (sites.Count == 0) continue;
            foreach (var (md, i) in sites)
                r.Details.Add($"{game.FileOf(asm)}: {md.DeclaringType.FullName}.{md.Name}: Regex \"{i.Previous.Operand}\" made once");
            if (!apply) continue;

            var ts = m.TypeSystem;
            var h = new TypeDefinition("", HelperType, TypeAttributes.NotPublic | TypeAttributes.Abstract | TypeAttributes.Sealed |
                                                       TypeAttributes.BeforeFieldInit | TypeAttributes.Class, ts.Object);
            m.Types.Add(h);
            int n = 0;
            foreach (var g in sites.GroupBy(s => s.md))
            {
                var body = g.Key.Body;
                body.SimplifyMacros();
                var il = body.GetILProcessor();
                foreach (var (_, make) in g)
                {
                    var f = new FieldDefinition("r" + n++, FieldAttributes.Assembly | FieldAttributes.Static, ((MethodReference)make.Operand).DeclaringType);
                    h.Fields.Add(f);
                    // ldstr p; newobj Regex(string); stloc r   ->   ldsfld f; brtrue have; ldstr p; newobj; stsfld f; have: ldsfld f; stloc r
                    // (the ldstr stays the first instruction's place: a branch to it lands on the added test)
                    var ldstr = make.Previous;
                    var pattern = (string)ldstr.Operand;
                    var have = il.Create(OpCodes.Ldsfld, f);
                    il.InsertAfter(make, have);
                    il.InsertAfter(make, il.Create(OpCodes.Stsfld, f));
                    il.InsertBefore(make, il.Create(OpCodes.Brtrue, have));
                    il.InsertBefore(make, il.Create(OpCodes.Ldstr, pattern));
                    ldstr.OpCode = OpCodes.Ldsfld; ldstr.Operand = f;
                }
                body.OptimizeMacros();
            }
            game.MarkChanged(asm);
        }
        if (r.Details.Count > 0) return r;
        return done ? new Result { Outcome = Outcome.AlreadyApplied, Details = { "constant patterns are made once" } }
                    : Result.NotApplicable("no method makes a Regex of a constant pattern for itself");
    }

    static bool IsMake(Instruction i) =>
        i.OpCode.Code == Code.Newobj && i.Operand is MethodReference c && c.DeclaringType.FullName == RegexT &&
        c.Parameters.Count == 1 && c.Parameters[0].ParameterType.FullName == "System.String" &&
        i.Previous?.OpCode.Code == Code.Ldstr;

    static bool OnlyReceiver(MethodDefinition md, Instruction make)
    {
        var body = md.Body;
        var ins = body.Instructions;
        // nothing may jump between the pattern and the store
        bool Target(Instruction x) => ins.Any(i => i.Operand == (object)x || i.Operand is Instruction[] a && a.Contains(x)) ||
            body.ExceptionHandlers.Any(e => e.TryStart == x || e.TryEnd == x || e.HandlerStart == x || e.HandlerEnd == x || e.FilterStart == x);
        if (Target(make)) return false;
        if (StoredLocal(make.Next) is not int v) return IsReceiver(make);   // used from the stack, once
        if (Target(make.Next)) return false;
        if (ins.Count(i => StoredLocal(i) == v) != 1) return false;
        foreach (var i in ins)
        {
            if (i.OpCode.Code is Code.Ldloca or Code.Ldloca_S && Index(i.Operand) == v) return false;
            if (LoadedLocal(i) == v && !IsReceiver(i)) return false;
        }
        return ins.Any(i => LoadedLocal(i) == v);
    }

    // the object this instruction pushes is taken by an instance call on Regex as its receiver: the stack followed
    // through straight-line code to the instruction that takes it
    static bool IsReceiver(Instruction load)
    {
        int above = 0;   // values pushed over it
        for (var i = load.Next; i != null; i = i.Next)
        {
            if (i.OpCode.FlowControl is not (FlowControl.Next or FlowControl.Call) || i.OpCode.OpCodeType == OpCodeType.Prefix) return false;
            int pop, push;
            if (i.Operand is MethodReference c && i.OpCode.Code is Code.Call or Code.Callvirt or Code.Newobj)
            {
                c = (MethodReference)i.Operand;
                bool self = c.HasThis && i.OpCode.Code != Code.Newobj;
                pop = c.Parameters.Count + (self ? 1 : 0);
                push = i.OpCode.Code == Code.Newobj || c.ReturnType.FullName != "System.Void" ? 1 : 0;
                if (pop > above) return self && pop == above + 1 && c.DeclaringType.FullName == RegexT;
            }
            else
            {
                pop = Pops(i.OpCode.StackBehaviourPop); push = Pushes(i.OpCode.StackBehaviourPush);
                if (pop < 0 || push < 0 || pop > above) return false;
            }
            above += push - pop;
        }
        return false;
    }

    static int Pops(StackBehaviour b) => b switch
    {
        StackBehaviour.Pop0 => 0,
        StackBehaviour.Pop1 or StackBehaviour.Popi or StackBehaviour.Popref => 1,
        StackBehaviour.Pop1_pop1 or StackBehaviour.Popi_pop1 or StackBehaviour.Popi_popi or StackBehaviour.Popi_popi8 or
        StackBehaviour.Popi_popr4 or StackBehaviour.Popi_popr8 or StackBehaviour.Popref_pop1 or StackBehaviour.Popref_popi => 2,
        StackBehaviour.Popi_popi_popi or StackBehaviour.Popref_popi_popi or StackBehaviour.Popref_popi_popi8 or
        StackBehaviour.Popref_popi_popr4 or StackBehaviour.Popref_popi_popr8 or StackBehaviour.Popref_popi_popref => 3,
        _ => -1,
    };
    static int Pushes(StackBehaviour b) => b switch
    {
        StackBehaviour.Push0 => 0,
        StackBehaviour.Push1 or StackBehaviour.Pushi or StackBehaviour.Pushi8 or StackBehaviour.Pushr4 or StackBehaviour.Pushr8 or StackBehaviour.Pushref => 1,
        StackBehaviour.Push1_push1 => 2,
        _ => -1,
    };

    static int Index(object o) => o is VariableDefinition v ? v.Index : -1;
    static int? StoredLocal(Instruction i) => i?.OpCode.Code switch
    {
        Code.Stloc_0 => 0, Code.Stloc_1 => 1, Code.Stloc_2 => 2, Code.Stloc_3 => 3,
        Code.Stloc or Code.Stloc_S => Index(i.Operand), _ => null,
    };
    static int? LoadedLocal(Instruction i) => i.OpCode.Code switch
    {
        Code.Ldloc_0 => 0, Code.Ldloc_1 => 1, Code.Ldloc_2 => 2, Code.Ldloc_3 => 3,
        Code.Ldloc or Code.Ldloc_S => Index(i.Operand), _ => null,
    };
}
