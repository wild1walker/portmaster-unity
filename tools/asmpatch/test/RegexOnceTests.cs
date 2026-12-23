// regex-once on the stand-in RegexUser (test/fakes/Inline/Game): the methods that keep their Regex to themselves are
// patched and give the same results call after call; those that let it out (returned, stored) or take the pattern as a
// parameter are left alone.
using System.Reflection;
using System.Runtime.Loader;

namespace AsmPatch.Tests;

static partial class TestMain
{
    static List<string> CallRegex(string dir)
    {
        var ctx = new AssemblyLoadContext("r" + Guid.NewGuid(), isCollectible: true);
        var o = new List<string>();
        try
        {
            ctx.Resolving += (c, n) => File.Exists(Path.Combine(dir, n.Name + ".dll")) ? c.LoadFromStream(new MemoryStream(File.ReadAllBytes(Path.Combine(dir, n.Name + ".dll")))) : null;
            var t = ctx.LoadFromAssemblyName(new AssemblyName("Assembly-CSharp")).GetType("RegexUser", true);
            void Call(string m, params object[] a)
            {
                try { o.Add($"{m}({string.Join(",", a)}) = {t.GetMethod(m).Invoke(null, a) ?? "null"}"); }
                catch (TargetInvocationException e) { o.Add($"{m}: {e.InnerException.GetType().Name}"); }
            }
            for (int k = 0; k < 3; k++)
                foreach (var s in new[] { "D22Z01S05", "D22Z01S16", "D1Z01S05", "", "xD22Z01S05", "ab12cd3", "x", "y" })
                {
                    Call("Zone", s); Call("Two", s, true); Call("Two", s, false); Call("Bad", s);
                    Call("Out", s); Call("Field", s); Call("Param", s, "b+");
                }
            Call("Zone", new object[] { null });
        }
        finally { ctx.Unload(); }
        return o;
    }

    static void RegexOnceTests()
    {
        var src = Path.Combine(tmp, "inline-src");   // InlineTests made it
        var outDir = Path.Combine(tmp, "regex-once");
        var stdout = Console.Out; var sw = new StringWriter(); int status;
        Console.SetOut(sw);
        using (var game = new Game(src))
            try { status = Program.Run(game, outDir, new[] { "regex-once" }, Array.Empty<string>()); } finally { Console.SetOut(stdout); }
        var log = sw.ToString();
        int Count(string s) => log.Split('\n').Count(l => l.Contains(s) && l.Contains("made once"));
        bool ok = status == 0 && Count("RegexUser.Zone") == 1 && Count("RegexUser.Two") == 1 && Count("RegexUser.Bad") == 1 && Count("RegexUser.") == 3;
        if (!ok) Console.WriteLine(log);
        Check(ok, "regex-once: patches the three patterns nothing else can see, and only those");
        foreach (var f in new[] { "InlineLib.dll", "Assembly-CSharp.dll" }) if (!File.Exists(Path.Combine(outDir, f))) File.Copy(Path.Combine(src, f), Path.Combine(outDir, f));
        var a = CallRegex(src); var b = CallRegex(outDir);
        Check(a.Count == 169 && a.SequenceEqual(b), $"regex-once: the same {b.Count} results, exceptions included");
        sw = new StringWriter(); Console.SetOut(sw);
        using (var game = new Game(outDir))
            try { Program.Run(game, null, new[] { "regex-once" }, Array.Empty<string>()); } finally { Console.SetOut(stdout); }
        Check(sw.ToString().Contains("done regex-once:"), "regex-once: a second run finds it done");
    }
}
