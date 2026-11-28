// bombrush-video-low (kind Reduce, opt-in). Bomb Rush Cyberfunk keeps its video options in its settings save
// (GameSettings.brs, compressed, with the game play, audio and input settings), and a new one is
// `new Reptile.VideoSettings()`: quality preset 0, the data's quality level 0, "Ultra" (shadows 50 m, 4 cascades,
// 4 pixel lights). The game's own lowest options are its Low preset (level 3: shadow distance 10, Low shadow
// resolution, hard shadows, 1 cascade, no pixel lights, no MSAA), but Low also sets LOD bias 1, and the game reads
// QualitySettings.lodBias for game play (StreetLifeCluster halves the distance at which pedestrians switch off below
// 2): not allowed (docs/porting.md, "The game's own options"). So the patch makes a new VideoSettings the game's
// Custom preset (its own menu entry VS_CUSTOM, the data's level 4: no pixel lights) with Low's shadow preset, no
// MSAA and no anisotropic filtering, and LOD distance kept at the constructor's 2: every value is one the game's
// Options menu offers. The stores are added at the end of the constructor, after the game's own initializers.
// Only a new settings save, or the menu's reset to defaults (SettingsData.ResetVideoSettings), gets them; a save the
// player has keeps theirs, and the player can raise each option in the menu. Checked at patch time: VideoSettings'
// fields with their types, its one constructor, and GetDefaultAvailableVideoOptions giving VS_CUSTOM the level 4.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class BombRushVideoLow : Patch
{
    public override string Name => "bombrush-video-low";
    public override Kind Kind => Kind.Reduce;
    public override bool OptIn => true;
    public override string Summary =>
        "Bomb Rush Cyberfunk's new video settings: its Custom preset with Low's shadows, no MSAA, no anisotropic filtering, LOD distance 2 kept (the game's own options; a player's save keeps theirs)";

    const string Marker = "<asmpatch>videoLow";
    const int Custom = 4;

    public override Result Run(Game game, bool apply)
    {
        var asm = game.Load("Assembly-CSharp");
        var vs = asm?.MainModule.GetType("Reptile.VideoSettings");
        var mgr = asm?.MainModule.GetType("Reptile.VideoSettingsManager");
        if (vs == null || mgr == null) return Result.NotApplicable("no Bomb Rush Cyberfunk Reptile.VideoSettings in Assembly-CSharp");
        var file = game.FileOf(asm);
        var where = $"{file}: Reptile.VideoSettings..ctor";
        if (vs.Fields.Any(f => f.Name == Marker))
            return new Result { Outcome = Outcome.AlreadyApplied, Details = { $"{where}: the low video settings" } };
        FieldDefinition F(string name, string type) =>
            vs.Fields.FirstOrDefault(f => f.Name == name && !f.IsStatic && f.IsPublic && f.FieldType.FullName == type);
        var preset = F("qualityPreset", "System.Int32");
        var aa = F("antiAliasing", "System.Int32");
        var aniso = F("anisotropicFiltering", "UnityEngine.AnisotropicFiltering");
        var dist = F("shadowDistance", "System.Single");
        var res = F("shadowResolution", "UnityEngine.ShadowResolution");
        var qual = F("shadowQuality", "UnityEngine.ShadowQuality");
        var casc = F("shadowCascades", "System.Int32");
        var lod = F("lodDistance", "System.Single");
        if (new[] { preset, aa, aniso, dist, res, qual, casc, lod }.Any(f => f == null))
            return Result.NotApplicable($"{file}: Reptile.VideoSettings lacks a field this patch knows");
        var ctors = vs.Methods.Where(m => m.IsConstructor && !m.IsStatic).ToList();
        if (ctors.Count != 1 || ctors[0].Parameters.Count != 0 || !ctors[0].HasBody)
            return Result.NotApplicable($"{where}: not one constructor without parameters");
        var ctor = ctors[0];
        if (ctor.Body.ExceptionHandlers.Count != 0 || ctor.Body.Instructions.Count(i => i.OpCode.Code == Code.Ret) != 1 ||
            ctor.Body.Instructions[^1].OpCode.Code != Code.Ret)
            return Result.NotApplicable($"{where}: not a constructor with one return at its end");
        // the constructor's LOD distance: 2 (StreetLifeCluster's game play needs at least 2)
        var lodInit = ctor.Body.Instructions.Select((x, k) => (x, k))
            .Where(p => p.x.OpCode.Code == Code.Stfld && Cecil.SameField(p.x.Operand, lod)).ToList();
        if (lodInit.Count != 1 || lodInit[0].k < 1 || ctor.Body.Instructions[lodInit[0].k - 1] is not { } ld ||
            ld.OpCode.Code != Code.Ldc_R4 || (float)ld.Operand < 2f)
            return Result.NotApplicable($"{where}: LOD distance not set to 2 or more by the constructor");
        // the Custom preset is the level 4 the game's own menu offers as VS_CUSTOM
        var opts = mgr.Methods.FirstOrDefault(m => m.Name == "GetDefaultAvailableVideoOptions" && m.IsStatic && m.HasBody);
        var ins = opts?.Body.Instructions;
        bool custom = ins != null && Enumerable.Range(1, Math.Max(0, ins.Count - 1)).Any(k =>
            ins[k].OpCode.Code == Code.Ldstr && (string)ins[k].Operand == "VS_CUSTOM" && Cecil.ConstInt(ins[k - 1]) == Custom);
        if (!custom) return Result.NotApplicable($"{file}: VideoSettingsManager.GetDefaultAvailableVideoOptions does not give VS_CUSTOM the level {Custom}");
        int? E(FieldDefinition f, string n) => Cecil.EnumValue(Cecil.TryResolve(f.FieldType), n);
        var disable = E(aniso, "Disable");
        var low = E(res, "Low");
        var hard = E(qual, "HardOnly");
        if (disable == null || low == null || hard == null)
            return Result.NotApplicable($"{file}: UnityEngine's AnisotropicFiltering.Disable, ShadowResolution.Low or ShadowQuality.HardOnly not found");

        var r = new Result { Outcome = Outcome.Applied };
        r.Details.Add($"{where}: Custom preset ({Custom}), MSAA 0, anisotropic Disable, shadows 10 m Low HardOnly 1 cascade; LOD distance kept");
        if (!apply) return r;
        vs.Fields.Add(new FieldDefinition(Marker, FieldAttributes.Private | FieldAttributes.Static | FieldAttributes.Literal, asm.MainModule.TypeSystem.Boolean) { Constant = true });
        var il = ctor.Body.GetILProcessor();
        var ret = ctor.Body.Instructions[^1];
        void Store(FieldDefinition f, Instruction value)
        {
            il.InsertBefore(ret, il.Create(OpCodes.Ldarg_0));
            il.InsertBefore(ret, value);
            il.InsertBefore(ret, il.Create(OpCodes.Stfld, f));
        }
        Store(preset, il.Create(OpCodes.Ldc_I4, Custom));
        Store(aa, il.Create(OpCodes.Ldc_I4_0));
        Store(aniso, il.Create(OpCodes.Ldc_I4, disable.Value));
        Store(dist, il.Create(OpCodes.Ldc_R4, 10f));
        Store(res, il.Create(OpCodes.Ldc_I4, low.Value));
        Store(qual, il.Create(OpCodes.Ldc_I4, hard.Value));
        Store(casc, il.Create(OpCodes.Ldc_I4_1));
        ctor.Body.MaxStackSize = Math.Max(ctor.Body.MaxStackSize, 2);
        game.MarkChanged(asm);
        return r;
    }
}
