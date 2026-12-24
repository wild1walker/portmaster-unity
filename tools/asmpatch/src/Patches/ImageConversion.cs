// image-conversion (kind Android, opt-in): for a game of Unity 5.6 whose data and code run on a 2017.4 player
// (port.toml player.unity). Unity took Texture2D's PNG, JPG and EXR methods out of the class and made them static
// methods of UnityEngine.ImageConversion that take the texture first; Unity's editor rewrites such calls when a
// project is updated. A build's compiled calls name the methods the player no longer has: MissingMethodException
// where the game saves or loads a picture. The patch does the editor's rewrite:
//   callvirt instance byte[] UnityEngine.Texture2D::EncodeToPNG()
//     ->  call byte[] UnityEngine.ImageConversion::EncodeToPNG(UnityEngine.Texture2D)
// The texture is on the stack below the arguments already, so only the call changes. UnityEngine.ImageConversion is
// named in the assembly the game's Texture2D is in (UnityEngine.dll, whose 2017.4 one forwards it to its module).
// Opt-in: asmpatch sees the game's own engine assembly, which has the old methods, not the player's.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class ImageConversion : Patch
{
    public override string Name => "image-conversion";
    public override string Summary =>
        "Texture2D's LoadImage and EncodeToPNG/JPG/EXR (Unity 5.6) call UnityEngine.ImageConversion, where a 2017.4 player has them";
    public override bool OptIn => true;

    const string Texture = "UnityEngine.Texture2D", Target = "UnityEngine.ImageConversion";

    // the instance methods of 5.6's Texture2D that moved: name, parameters, what they return
    static readonly HashSet<string> Moved = new()
    {
        "System.Boolean LoadImage(System.Byte[])", "System.Boolean LoadImage(System.Byte[],System.Boolean)",
        "System.Byte[] EncodeToPNG()", "System.Byte[] EncodeToJPG()", "System.Byte[] EncodeToJPG(System.Int32)",
        "System.Byte[] EncodeToEXR()", "System.Byte[] EncodeToEXR(UnityEngine.Texture2D/EXRFlags)",
    };

    public override Result Run(Game game, bool apply)
    {
        var r = new Result { Outcome = Outcome.Applied };
        var done = new List<string>();
        var todo = new List<(AssemblyDefinition Asm, Instruction Call, MethodReference To)>();
        foreach (var asm in game.GameAssemblies)
        {
            var file = game.FileOf(asm);
            foreach (var x in Cecil.AllTypes(asm.MainModule).SelectMany(t => t.Methods).Where(x => x.HasBody))
                foreach (var i in x.Body.Instructions)
                {
                    if (i.Operand is not MethodReference m) continue;
                    var where = $"{file}: {x.DeclaringType.FullName}.{x.Name}";
                    if (m.DeclaringType.FullName == Target) { done.Add($"{where}: calls {Target}.{m.Name}"); continue; }
                    if (m.DeclaringType.FullName != Texture || !m.HasThis || !Moved.Contains(Signature(m))) continue;
                    // (a delegate made of the method, or a tail call: not seen in a game, not rewritten blindly)
                    if (i.OpCode.Code is not (Code.Call or Code.Callvirt) || i.Previous?.OpCode.OpCodeType == OpCodeType.Prefix)
                        return Result.Failed($"{where}: {i.OpCode.Name} of {Texture}.{m.Name}, not a plain call");
                    r.Details.Add($"{where}: Texture2D.{m.Name} -> {Target}.{m.Name}");
                    todo.Add((asm, i, Static(asm.MainModule, m)));
                }
        }
        if (todo.Count == 0)
        {
            if (done.Count == 0) return Result.NotApplicable($"no code calls {Texture}'s LoadImage or EncodeTo methods");
            r.Outcome = Outcome.AlreadyApplied;
            r.Details.AddRange(done);
            return r;
        }
        if (!apply) return r;
        foreach (var (asm, call, to) in todo)
        {
            call.OpCode = OpCodes.Call;
            call.Operand = to;
            game.MarkChanged(asm);
        }
        return r;
    }

    static string Signature(MethodReference m) =>
        $"{m.ReturnType.FullName} {m.Name}({string.Join(",", m.Parameters.Select(p => p.ParameterType.FullName))})";

    static MethodReference Static(ModuleDefinition module, MethodReference m)
    {
        var owner = new TypeReference("UnityEngine", "ImageConversion", module, m.DeclaringType.Scope);
        var to = new MethodReference(m.Name, m.ReturnType, owner) { HasThis = false };
        to.Parameters.Add(new ParameterDefinition(m.DeclaringType));
        foreach (var p in m.Parameters) to.Parameters.Add(new ParameterDefinition(p.ParameterType));
        return to;
    }
}
