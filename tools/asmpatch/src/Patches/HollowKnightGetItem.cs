// hk-getitem (kind Optimize, opt-in). Hollow Knight's pickups show a "you got an item" message (the corner pop-up:
// its icon and name) through a PlayMaker action, CreateUIMsgGetItem. The action's Awake, which PlayMaker runs when
// the FSM holding it starts (with the room), makes the message from its prefab ahead of time (Instantiate, the icon
// set, SetActive(false)) and keeps it in the FSM variable storeObject; its OnEnter, when the pickup happens, shows
// that one, or, where storeObject is empty, makes it there and then (the same Instantiate and icon, the message
// then shown). A room with pickups thus builds every one of their messages at its load, picked up or not, and
// builds them again each time the room is entered. On a 1 GB handheld this is about a tenth of the main thread's
// time in a room change (UA_PROF over City of Tears' storerooms on an Anbernic RG SP, H700: CreateUIMsgGetItem.Awake 10 % of
// UnityMain's samples). The patch makes Awake return at once:
//   Awake():  return;   (the game's body left out)
// so the action's own OnEnter makes the message when the pickup happens, as the game does wherever storeObject is
// empty. The message, its icon and the event it registers are the game's; it is made in the frame of the pickup
// instead of at the room's load, and storeObject is empty until then. Checked before it changes anything: Awake makes
// the message (an Instantiate stored into storeObject) and OnEnter has the game's fallback (it reads storeObject and
// has its own Instantiate); any other shape leaves the game as it is. Opt-in: an FSM state that read storeObject
// before the pickup's would find it empty (none seen in the pickups tried on a handheld: a charm and a relic, their
// corner messages as without the patch; the big ability screens use other actions).
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class HollowKnightGetItem : Patch
{
    public override string Name => "hk-getitem";
    public override Kind Kind => Kind.Optimize;
    public override bool OptIn => true;
    public override string Summary =>
        "Hollow Knight's pickup messages (CreateUIMsgGetItem) made when the pickup happens by the action's own OnEnter, not at every room's load (room changes with pickups faster; the message the same)";

    public const string TypeName = "HutongGames.PlayMaker.Actions.CreateUIMsgGetItem";

    static bool IsInstantiate(Instruction i) =>
        i.OpCode.Code is Code.Call or Code.Callvirt && i.Operand is MethodReference r && r.Name == "Instantiate" &&
        r.DeclaringType.FullName == "UnityEngine.Object";

    static bool Uses(MethodDefinition md, FieldDefinition f, Code op) =>
        md.Body.Instructions.Any(i => i.OpCode.Code == op && Cecil.SameField(i.Operand, f));

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var t = asm?.MainModule.GetType(TypeName);
        if (t == null) return Result.NotApplicable("no Hollow Knight CreateUIMsgGetItem in Assembly-CSharp");
        var file = game.FileOf(asm);
        var awake = t.Methods.FirstOrDefault(x => x.Name == "Awake" && !x.IsStatic && !x.HasParameters && x.HasBody);
        var onEnter = t.Methods.FirstOrDefault(x => x.Name == "OnEnter" && !x.IsStatic && !x.HasParameters && x.HasBody);
        var store = t.Fields.FirstOrDefault(f => f.Name == "storeObject" && !f.IsStatic);
        if (awake == null || onEnter == null || store == null)
            return Result.Failed($"{file}: {TypeName} has no Awake(), OnEnter() or storeObject as this patch knows them");
        var where = $"{file}: {TypeName}.Awake";
        // OnEnter must make the message itself where storeObject is empty: the game's fallback
        if (!onEnter.Body.Instructions.Any(IsInstantiate) || !Uses(onEnter, store, Code.Ldfld))
            return Result.Failed($"{file}: {TypeName}.OnEnter has no Instantiate where storeObject is empty: not as this patch knows it");
        if (awake.Body.Instructions.Count == 1 && awake.Body.Instructions[0].OpCode.Code == Code.Ret)
            return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{where}: returns at once (the message made by OnEnter)" } };
        if (!awake.Body.Instructions.Any(IsInstantiate) || !Uses(awake, store, Code.Ldfld))
            return Result.Failed($"{where} does not make the message into storeObject: not as this patch knows it");

        var r = new Result { Outcome = Outcome.Applied };
        r.Details.Add($"{where}: returns at once; OnEnter makes the message when the pickup happens");
        if (!apply) return r;
        var body = awake.Body;
        body.Instructions.Clear();
        body.ExceptionHandlers.Clear();
        body.Variables.Clear();
        body.InitLocals = false;
        body.GetILProcessor().Append(Instruction.Create(OpCodes.Ret));
        game.MarkChanged(asm);
        return r;
    }
}
