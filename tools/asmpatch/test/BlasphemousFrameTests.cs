// The frame cuts of 2026-12-23 on stand-ins (test/fakes/BlasphemousFrame): each patched run gives the game's answers with
// less asked of the engine; what a patch does not know is refused; a second pass changes nothing.
using System.Reflection;
using System.Runtime.Loader;
using System.Text.RegularExpressions;
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch.Tests;

static partial class TestMain
{
    static readonly string FakeBlf = Path.Combine(AppContext.BaseDirectory, "fakes", "blf");

    static string FrameRun(string dir, string method)
    {
        var ctx = new AssemblyLoadContext("blf" + Guid.NewGuid(), isCollectible: true);
        ctx.Resolving += (c, n) => { var p = Path.Combine(dir, n.Name + ".dll"); if (!File.Exists(p)) p = Path.Combine(FakeBlf, n.Name + ".dll"); return File.Exists(p) ? c.LoadFromStream(new MemoryStream(File.ReadAllBytes(p))) : null; };
        try { return (string)ctx.LoadFromAssemblyName(new AssemblyName("Assembly-CSharp")).GetType("FrameDriver", true).GetMethod(method).Invoke(null, null); }
        catch (TargetInvocationException e) { return "EXCEPTION " + e.InnerException; }
        finally { ctx.Unload(); }
    }

    static void BlasphemousFrameTests()
    {
        if (!File.Exists(Path.Combine(FakeBlf, "Assembly-CSharp.dll"))) { Check(false, $"frame stand-ins in {FakeBlf} (build.sh test builds them)"); return; }
        string Src(string name)
        {
            var d = Dir(name); var rt = Path.GetDirectoryName(typeof(object).Assembly.Location);
            foreach (var f in new[] { "UnityEngine.CoreModule.dll", "Assembly-CSharp.dll" }) File.Copy(Path.Combine(FakeBlf, f), Path.Combine(d, f), true);
            foreach (var f in new[] { "System.Runtime.dll", "System.Private.CoreLib.dll", "System.Linq.dll", "System.Collections.dll" }) File.Copy(Path.Combine(rt, f), Path.Combine(d, f), true);
            File.Copy(Path.Combine(rt, "System.Private.CoreLib.dll"), Path.Combine(d, "mscorlib.dll"), true);
            return d;
        }
        Game.AllowForeign = true;
        try
        {
            var src = Src("blf");
            // the patched folder, applied once and refused as applied the second time
            string Out(string patch, params string[] first)
            {
                var o = Path.Combine(tmp, "blf-" + patch);
                var (st, t) = Patch(src, o, only: Array.Empty<string>(), with: first.Append(patch).ToArray());
                Check(st == 0 && t.Contains("ok   " + patch), patch + ": applied to the stand-in\n" + t);
                foreach (var f in Directory.GetFiles(src)) if (!File.Exists(Path.Combine(o, Path.GetFileName(f)))) File.Copy(f, Path.Combine(o, Path.GetFileName(f)));
                var (s2, t2) = Patch(o, o + "-again", only: Array.Empty<string>(), with: new[] { patch });
                Check(s2 == 0 && !t2.Contains("ok   " + patch) && t2.Contains(patch), patch + ": a second pass changes nothing\n" + t2);
                return o;
            }
            (string text, int n) Split(string s) { var i = s.LastIndexOf('\n'); return (i < 0 ? s : s[..i], int.Parse(Regex.Match(s, "[0-9]+$").Value)); }
            void Same(string patch, string method, Func<int, int, bool> less, params string[] first)
            {
                var g = FrameRun(src, method); var p = FrameRun(Out(patch, first), method);
                if (g.StartsWith("EXCEPTION") || p.StartsWith("EXCEPTION")) { Check(false, $"{patch}: {g}\n{p}"); return; }
                var (gt, gn) = Split(g); var (pt, pn) = Split(p);
                CheckSeen(gt == pt && gt.Length > 10 && less(gn, pn), $"{patch}: the game's answers, engine calls {gn} -> {pn}", "--- game\n" + g + "\n--- patched\n" + p);
            }
            Same("blasphemous-traps-rest", "Traps", (g, p) => p < g * 0.7);
            Same("camera-main-frame", "Main", (g, p) => p < g);
            Same("blasphemous-npc-inputs", "Inputs", (g, p) => p <= 24 && g > 100);
            Same("smartcolliders-prerender", "Smart", (g, p) => p < g * 0.7);
            Same("blasphemous-gui-idle", "Gui", (g, p) => p < g * 0.75);
            Same("blasphemous-trap-planes", "Planes", (g, p) => p == 19 && g == 190);
            Same("smartcolliders-many-hits", "Hits", (g, p) => p == 14, "smartcolliders-raycast");
            var sc = FrameRun(Out("scrollrect-hidden"), "Scroll");
            Check(sc == "80 80 10 24 80 80 10", "scrollrect-hidden: rests only while hidden and still: " + sc);
            var fl = (FrameRun(src, "Flames"), FrameRun(Out("blasphemous-flames-rest"), "Flames"));
            Check(fl == ("1 0 0 0 0 0", "1 2 0 0 2 0"), $"blasphemous-flames-rest: the listed controllers only: {fl}");
            var pace = FrameRun(Out("blasphemous-frame-pace"), "Pace").Split(' ').Select(x => double.TryParse(x, out var v) ? v : -1).ToArray();
            Check(pace.Length == 2 && pace[0] > 15.5 && pace[0] < 17.4 && pace[1] > 15 && pace[1] < 18, $"blasphemous-frame-pace: 20/10 ms frames average 1/60 s, after a long frame no rush: {string.Join(" / ", pace)} ms");

            var eo = Out("empty-updates");
            using (var a = AssemblyDefinition.ReadAssembly(Path.Combine(eo, "Assembly-CSharp.dll")))
            {
                string Left(string t) => string.Join(",", a.MainModule.GetType(t).Methods.Where(x => x.Name.EndsWith("Update")).Select(x => x.Name));
                var all = $"{Left("Empty")} {Left("Busy")} {Left("HidesBusy")} {Left("Called")} {Left("NotAScript")}";
                Check(all == "asmpatchEmptyUpdate,asmpatchEmptyLateUpdate Update Update Update Update", "empty-updates: only empty script methods nothing calls or hides: " + all);
            }
            foreach (var (patch, type, method) in new[] { ("no-debug-lines", "UnityEngine.Debug", "DrawLine"), ("no-mouse-events", "UnityEngine.SendMouseEvents", "DoSendMouseEvents") })
                using (var a = AssemblyDefinition.ReadAssembly(Path.Combine(Out(patch), "UnityEngine.CoreModule.dll")))
                    Check(a.MainModule.GetType(type).Methods.First(x => x.Name == method).Body.Instructions.Count == 1, patch + ": returns at once");
            void Refuses(string patch, string type, string method)
            {
                var d = Src("blf-no-" + patch); var path = Path.Combine(d, "Assembly-CSharp.dll");
                using (var a = AssemblyDefinition.ReadAssembly(path, new ReaderParameters { InMemory = true }))
                {
                    var b = a.MainModule.GetType(type).Methods.First(x => x.Name == method).Body;
                    b.ExceptionHandlers.Clear(); b.Instructions.Clear(); b.Instructions.Add(Instruction.Create(OpCodes.Ldnull)); b.Instructions.Add(Instruction.Create(OpCodes.Throw)); a.Write(path);
                }
                var (st, t) = Patch(d, d + "-out", only: Array.Empty<string>(), with: new[] { patch });
                Check(st == 0 && t.Contains("n/a  " + patch), $"{patch}: another {method} is refused\n" + t);
            }
            Refuses("blasphemous-frame-pace", "Framework.FrameworkCore.FpsLimiter", "ForceDeltaTimeDelay");
            Refuses("smartcolliders-prerender", "CreativeSpore.SmartColliders.SmartRectCollider2D", "_OnPreCull");
            Refuses("blasphemous-traps-rest", "Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrap", "get_Animator");
        }
        finally { Game.AllowForeign = false; }
    }
}
