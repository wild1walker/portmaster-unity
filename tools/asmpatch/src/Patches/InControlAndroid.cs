// incontrol-android: Windows builds of InControl compile Utility.GetPlatformName(bool) under
// #if UNITY_STANDALONE_WIN to call GetWindowsVersion(), which does not query Unity's runtime OS
// and never returns "ANDROID" on Unity's Android player. Every Android device profile's
// IncludePlatforms check then fails and the handheld pad falls back to an unknown controller.
// Replacing the GetWindowsVersion() call with UnityEngine.SystemInfo.get_operatingSystem()
// restores what InControl's own Android (and Linux/macOS) builds compile.
//
// InControl 1.8+'s XboxOneBluetoothAndroidUnityProfile (matched by UA_PAD_NAME="Xbox Wireless
// Controller", the profile asmpatch --survey suggests) also maps Left/Right Trigger to
// Analog(12)/Analog(11) for Android Bluetooth HID quirks, whereas Unity's Android player maps
// ua_host's AXIS_LTRIGGER/AXIS_RTRIGGER to Analog(6)/Analog(7). When that profile's Define()
// maps Left/Right Trigger to Analog(12)/Analog(11), those constants become 6 and 7.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

sealed class InControlAndroid : Patch
{
    public override string Name => "incontrol-android";
    public override string Summary =>
        "Windows-built InControl uses SystemInfo.operatingSystem (so Android device profiles match) and fixes Bluetooth Xbox One trigger axes (6/7)";

    public override Result Run(Game game, bool apply)
    {
        MethodDefinition getOsDef = null;
        var core = game.Load("UnityEngine.CoreModule") ?? game.Load("UnityEngine");
        if (core != null)
            getOsDef = core.MainModule.GetType("UnityEngine.SystemInfo")?.Methods
                .FirstOrDefault(m => m.Name == "get_operatingSystem" && m.IsStatic && !m.HasParameters &&
                                     m.ReturnType.MetadataType == MetadataType.String);

        var targets = new List<(AssemblyDefinition asm, MethodDefinition getPlat, MethodDefinition xbDefine)>();
        foreach (var asm in game.GameAssemblies)
        {
            var mod = asm.MainModule;
            var util = Cecil.AllTypes(mod).FirstOrDefault(t => t.FullName == "InControl.Utility");
            var getPlat = util?.Methods.FirstOrDefault(m => m.Name == "GetPlatformName" && m.IsStatic && m.HasBody &&
                                                            m.ReturnType.MetadataType == MetadataType.String);
            var xb = Cecil.AllTypes(mod).FirstOrDefault(t =>
                t.Name == "XboxOneBluetoothAndroidUnityProfile" &&
                (t.Namespace == "InControl.UnityDeviceProfiles" || t.Namespace == "InControl"));
            var xbDefine = xb?.Methods.FirstOrDefault(m => m.Name == "Define" && m.HasBody);
            if (getPlat != null || xbDefine != null) targets.Add((asm, getPlat, xbDefine));
        }

        if (targets.Count == 0) return Result.NotApplicable("no InControl.Utility.GetPlatformName");

        var r = new Result { Outcome = Outcome.AlreadyApplied };
        foreach (var (asm, getPlat, xbDefine) in targets)
        {
            var file = game.FileOf(asm);
            bool asmChanged = false;

            if (getPlat != null)
            {
                var where = $"{file}: {getPlat.DeclaringType.FullName}.{getPlat.Name}";
                var winCalls = getPlat.Body.Instructions
                    .Where(i => i.OpCode.Code == Code.Call && i.Operand is MethodReference mr &&
                                mr.Name == "GetWindowsVersion" && mr.Parameters.Count == 0)
                    .ToList();
                bool hasSysInfo = getPlat.Body.Instructions.Any(i =>
                    i.OpCode.Code == Code.Call && i.Operand is MethodReference mr &&
                    mr.Name == "get_operatingSystem" && mr.DeclaringType?.FullName == "UnityEngine.SystemInfo");

                if (winCalls.Count > 0)
                {
                    if (getOsDef == null)
                        return Result.Failed($"{where}: calls GetWindowsVersion() but UnityEngine.SystemInfo.get_operatingSystem was not found");
                    r.Outcome = Outcome.Applied;
                    r.Details.Add($"{where}: GetWindowsVersion() -> UnityEngine.SystemInfo.get_operatingSystem() ({winCalls.Count} site(s))");
                    if (apply)
                    {
                        var getOsRef = asm.MainModule.ImportReference(getOsDef);
                        foreach (var ins in winCalls) ins.Operand = getOsRef;
                        asmChanged = true;
                    }
                }
                else if (hasSysInfo)
                {
                    r.Details.Add($"{where}: already uses SystemInfo.operatingSystem");
                }
            }

            if (xbDefine != null)
            {
                var where = $"{file}: {xbDefine.DeclaringType.FullName}.{xbDefine.Name}";
                var instrs = xbDefine.Body.Instructions;
                var remaps = new List<(Instruction ins, int from, int to)>();
                int already = 0;

                for (int i = 0; i < instrs.Count; i++)
                {
                    if (instrs[i].OpCode.Code != Code.Ldstr || instrs[i].Operand is not string label) continue;
                    if (label != "Left Trigger" && label != "Right Trigger") continue;
                    int oldAxis = label == "Left Trigger" ? 12 : 11;
                    int newAxis = label == "Left Trigger" ? 6 : 7;

                    for (int j = i + 1; j < Math.Min(i + 12, instrs.Count - 1); j++)
                    {
                        if (instrs[j + 1].OpCode.Code != Code.Call ||
                            instrs[j + 1].Operand is not MethodReference mr ||
                            mr.Name != "Analog" || mr.Parameters.Count != 1)
                            continue;
                        if (Cecil.ConstInt(instrs[j]) is int cur)
                        {
                            if (cur == oldAxis) remaps.Add((instrs[j], cur, newAxis));
                            else if (cur == newAxis) already++;
                        }
                        break;
                    }
                }

                if (remaps.Count > 0)
                {
                    r.Outcome = Outcome.Applied;
                    r.Details.Add($"{where}: remap triggers ({string.Join(", ", remaps.Select(x => $"Analog({x.from})->Analog({x.to})"))})");
                    if (apply)
                    {
                        foreach (var (ins, _, to) in remaps)
                        {
                            ins.Operand = null;
                            ins.OpCode = to == 6 ? OpCodes.Ldc_I4_6 : OpCodes.Ldc_I4_7;
                        }
                        asmChanged = true;
                    }
                }
                else if (already > 0)
                {
                    r.Details.Add($"{where}: triggers already mapped to Analog(6)/Analog(7)");
                }
            }

            if (asmChanged) game.MarkChanged(asm);
        }

        if (r.Details.Count == 0)
            return Result.NotApplicable("InControl.Utility.GetPlatformName does not call GetWindowsVersion()");
        return r;
    }
}
