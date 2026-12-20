// standard-bloom-light (kind Reduce, opt-in: the picture changes, never the game play). The Bloom of Unity 4 - 5's
// Standard Assets (UnityStandardAssets.ImageEffects.Bloom, and Bloom in UnityScript before it) blurs at a quarter of
// the screen. At its defaults (quality High, bloomBlurIterations 2) that is 12 passes a frame: two steps down, the
// bright pass, per iteration two blurs and an added copy, a step up and the composite. The passes are tiny, but each
// is a framebuffer of its own, and with Mesa's Panfrost each costs the render thread about 1 ms of CPU. Patched:
// OnRenderImage first sets the component's own settings to quality Cheap and one iteration (5 passes).
// The glow is the same effect with the same threshold and intensity, a little narrower.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class StandardBloom : Patch
{
    public override string Name => "standard-bloom-light";
    public override Kind Kind => Kind.Reduce;
    public override bool OptIn => true;
    public override string Summary =>
        "the Standard Assets' Bloom at its own quality Cheap with one blur iteration: 5 passes a frame, not 12 (the glow a little narrower; opt-in)";

    public override Result Run(Game game, bool apply)
    {
        var r = new Result();
        var todo = new List<(AssemblyDefinition Asm, MethodDefinition Render, FieldDefinition Quality, FieldDefinition Iterations)>();
        foreach (var a in game.GameAssemblies)
            foreach (var t in new[] { "UnityStandardAssets.ImageEffects.Bloom", "Bloom" }.Select(a.MainModule.GetType).Where(t => t != null))
            {
                var quality = t.Fields.FirstOrDefault(f => f.Name == "quality" && f.FieldType.Name == "BloomQuality");
                var iterations = t.Fields.FirstOrDefault(f => f.Name == "bloomBlurIterations" && f.FieldType.MetadataType == MetadataType.Int32);
                var render = t.Methods.FirstOrDefault(m => m.Name == "OnRenderImage" && !m.IsStatic && m.Parameters.Count == 2 && m.HasBody);
                var cheap = quality?.FieldType.Resolve()?.Fields.FirstOrDefault(f => f.Name == "Cheap");
                if (iterations == null || render == null || cheap?.Constant is not int c || c != 0) continue;   // (another Bloom)
                var il = render.Body.Instructions;
                if (il.Count > 2 && il[2].OpCode.Code == Code.Stfld && (il[2].Operand as FieldReference)?.Name == "quality")
                { r.Details.Add($"{game.FileOf(a)}: {t.FullName} already at quality Cheap"); continue; }
                todo.Add((a, render, quality, iterations));
                r.Details.Add($"{game.FileOf(a)}: {t.FullName}.OnRenderImage: quality Cheap, one blur iteration");
            }
        if (r.Details.Count == 0) return Result.NotApplicable("no Standard Assets Bloom");
        r.Outcome = todo.Count == 0 ? Outcome.AlreadyApplied : Outcome.Applied;
        if (!apply) return r;
        foreach (var (a, render, quality, iterations) in todo)
        {
            var il = render.Body.GetILProcessor();
            var first = render.Body.Instructions[0];
            foreach (var i in new[]
            {
                il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Ldc_I4_0), il.Create(OpCodes.Stfld, quality),
                il.Create(OpCodes.Ldarg_0), il.Create(OpCodes.Ldc_I4_1), il.Create(OpCodes.Stfld, iterations),
            })
                il.InsertBefore(first, i);
            game.MarkChanged(a);
        }
        return r;
    }
}
