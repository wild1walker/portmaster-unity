// blasphemous-timer-canvas on the stand-in (test/fakes/Blasphemous: Game.cs' BossRushTimer): patched, the timer has one
// Canvas of its own and shows the same text; a second pass finds it applied; a timer with a Start of its own is refused.
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch.Tests;

static partial class TestMain
{
    static void BlasphemousTimerTests()
    {
        if (!File.Exists(Path.Combine(FakeBl, "Assembly-CSharp.dll"))) { Check(false, $"Blasphemous stand-ins in {FakeBl} (build.sh test builds them)"); return; }
        var src = BlSrc("bltimer");
        Game.AllowForeign = true;
        try
        {
            const string N = "blasphemous-timer-canvas";
            var o = Path.Combine(tmp, "bltimer-out");
            var (st, outp) = Patch(src, o, only: Array.Empty<string>(), with: new[] { N });
            Check(st == 0 && outp.Contains($"ok   {N}: Assembly-CSharp.dll"), N + ": applied to the stand-in\n" + outp);
            if (!File.Exists(Path.Combine(o, "Assembly-CSharp.dll"))) return;
            foreach (var f in new[] { "UnityEngine.CoreModule.dll", "Assembly-CSharp-firstpass.dll" }) File.Copy(Path.Combine(src, f), Path.Combine(o, f), true);
            var (g, _) = BlCall(src, "UA_NONE", null, "RunTimer", false);
            var (p, _) = BlCall(o, "UA_NONE", null, "RunTimer", false);
            Check(g == "00 : 00 : 3, canvases 0" && p == "00 : 00 : 3, canvases 1", $"{N}: the same text, a Canvas of its own ({g} -> {p})");
            foreach (var f in Directory.GetFiles(src)) if (!File.Exists(Path.Combine(o, Path.GetFileName(f)))) File.Copy(f, Path.Combine(o, Path.GetFileName(f)));
            var (s1, out1) = Patch(o, Path.Combine(tmp, "bltimer-again"), only: Array.Empty<string>(), with: new[] { N });
            Check(s1 == 0 && !out1.Contains($"ok   {N}") && out1.Contains(N), N + ": a second pass changes nothing\n" + out1);
            var d = BlSrc("bltimer-start");
            var path = Path.Combine(d, "Assembly-CSharp.dll");
            using (var a = AssemblyDefinition.ReadAssembly(path, new ReaderParameters { InMemory = true }))
            {
                var md = new MethodDefinition("Start", MethodAttributes.Private, a.MainModule.TypeSystem.Void);
                md.Body.Instructions.Add(Instruction.Create(OpCodes.Ret));
                a.MainModule.GetType("Gameplay.UI.Others.UIGameLogic.BossRushTimer").Methods.Add(md);
                a.Write(path);
            }
            var (s2, out2) = Patch(d, Path.Combine(tmp, "bltimer-start-out"), only: Array.Empty<string>(), with: new[] { N });
            Check(s2 == 0 && out2.Contains($"n/a  {N}"), N + ": a timer with a Start of its own is refused\n" + out2);
        }
        finally { Game.AllowForeign = false; }
    }
}
