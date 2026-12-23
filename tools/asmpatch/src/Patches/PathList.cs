// The path list: what PathFlow (StreamingAssets.cs) found in a game's assemblies, written on a computer and read in the
// port's setup. Following every path through a big game's code takes a gigabyte and minutes; the answer is the same for
// the same assemblies, so a port can bring it along:
//
//   asmpatch --write-path-list=paths.txt <Managed>      adds this version of the game to the list (made if missing)
//   asmpatch [--path-list=paths.txt] ... <Managed> <out>
//
// Read from --path-list=, else $ASMPATCH_PATH_LIST, else files/paths.txt beside asmpatch (the setup's files/). It holds
// names, numbers and checksums, none of the game's code. A version is used only when every assembly PathFlow would read
// has the listed checksum, and each read is looked up in the code and must be there.
using System.Globalization;
using System.Text;
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch;

static class PathList
{
    public static string ListPath;                         // --path-list=
    internal static long? Free;                            // tests only: MB of memory taken as free
    const string Head = "asmpatch-path-list 1";

    static string File_()
    {
        var f = ListPath ?? Environment.GetEnvironmentVariable("ASMPATCH_PATH_LIST");
        if (!string.IsNullOrEmpty(f)) return File.Exists(f) ? f : throw new FileNotFoundException($"path list {f}: no such file");
        f = Path.Combine(AppContext.BaseDirectory, "files", "paths.txt");
        return File.Exists(f) ? f : null;
    }

    sealed class Version { public readonly SortedDictionary<string, string> Dlls = new(StringComparer.Ordinal); public readonly List<string[]> Reads = new(); }

    static List<Version> Read(string file)
    {
        var res = new List<Version>();
        bool head = false;
        foreach (var raw in File.ReadLines(file))
        {
            var line = raw.TrimEnd('\r');
            if (line.Length == 0 || line[0] == '#') continue;
            if (!head) { if (line != Head) throw new FormatException($"{file}: not a path list of this asmpatch ({Head})"); head = true; continue; }
            var p = line.Split('\t');
            if (p[0] == "version" && p.Length == 1) res.Add(new Version());
            else if (p[0] == "dll" && p.Length == 3 && res.Count > 0) res[^1].Dlls[p[2]] = p[1];
            else if (p[0] == "read" && p.Length >= 7 && res.Count > 0) res[^1].Reads.Add(p);
            else throw new FormatException($"{file}: {line}");
        }
        return res;
    }

    static SortedDictionary<string, string> Sums(Game game)
    {
        var d = new SortedDictionary<string, string>(StringComparer.Ordinal);
        foreach (var n in game.Names.Where(PathFlow.Analysed)) d[n] = Sum(game.PathOf(n));
        return d;
    }

    /// <summary>A file's length and a 64-bit sum of its bytes: tells versions of a game apart. (Not the class library's
    /// SHA-256: that needs the system's OpenSSL, which a handheld may lack.)</summary>
    static string Sum(string path)
    {
        using var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1);
        var b = new byte[1 << 16];
        ulong h = 0;
        for (int n; (n = f.ReadAtLeast(b, b.Length, false)) > 0;)
        {
            Array.Clear(b, n, b.Length - n);
            for (int i = 0; i < n; i += 8)
                h = (System.Numerics.BitOperations.RotateLeft(h, 5) ^ System.Buffers.Binary.BinaryPrimitives.ReadUInt64LittleEndian(b.AsSpan(i))) * 0x517cc1b727220a95;
        }
        return $"{f.Length}-{h ^ (h >> 32):x16}";
    }

    /// <summary>The reads as PathFlow found them, or null when there is no list (then PathFlow looks for itself).</summary>
    public static List<PathFlow.Site> For(Game game)
    {
        var file = File_();
        if (file == null) return null;
        var versions = Read(file);
        var sums = Sums(game);
        var v = versions.FirstOrDefault(x => x.Dlls.SequenceEqual(sums));
        if (v == null)
        {
            var near = versions.OrderBy(x => Differ(x, sums).Count).FirstOrDefault();
            var what = near == null ? "it is empty" : string.Join(", ", Differ(near, sums).Take(4).Select(n => n + ".dll"));
            long need = (sums.Keys.Sum(n => new FileInfo(game.PathOf(n)).Length) * 8 >> 20) + 170, have = Free ?? Available();
            var msg = $"path list {Path.GetFileName(file)}: not this version of the game ({what})";
            if (have >= 0 && have < need)
                throw new InvalidOperationException($"{msg}, and finding the paths here needs about {need} MB of memory ({have} MB free): " +
                                                    "add this version to the list on a computer (asmpatch --write-path-list=)");
            Console.WriteLine($"note {msg}: following the paths through the code");
            return null;
        }
        var res = new List<PathFlow.Site>();
        foreach (var p in v.Reads)
        {
            var asm = game.Load(p[1]);
            var m = asm?.MainModule.LookupToken(int.Parse(p[2], NumberStyles.HexNumber, CultureInfo.InvariantCulture)) as MethodDefinition;
            var src = Enum.Parse<PathFlow.Src>(p[3]);
            int nth = int.Parse(p[4], CultureInfo.InvariantCulture);
            var ins = m == null || !m.HasBody || Clean(m.FullName) != p[6] ? null
                : m.Body.Instructions.Where(i => PathFlow.SourceOf(i, out _) == src).ElementAtOrDefault(nth);
            if (ins == null) throw new InvalidOperationException($"path list {Path.GetFileName(file)}: {p[1]}.dll has no such read: {p[6]}");
            PathFlow.SourceOf(ins, out bool patched);
            var s = new PathFlow.Site { Id = res.Count, Source = src, Asm = asm, Method = m, Ins = ins, Patched = patched,
                                        ReachesFiles = p[5].Contains('f'), ReachesWrite = p[5].Contains('w'), ReachesUnity = p[5].Contains('u') };
            foreach (var x in p.Skip(7)) s.Sinks.Add(x);
            res.Add(s);
        }
        return res;
    }

    static List<string> Differ(Version v, SortedDictionary<string, string> sums) =>
        v.Dlls.Keys.Union(sums.Keys).Where(n => !v.Dlls.TryGetValue(n, out var a) || !sums.TryGetValue(n, out var b) || a != b).ToList();

    static long Available()
    {
        try
        {
            foreach (var l in File.ReadLines("/proc/meminfo"))
                if (l.StartsWith("MemAvailable:")) return long.Parse(l.Split(' ', StringSplitOptions.RemoveEmptyEntries)[1], CultureInfo.InvariantCulture) >> 10;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or FormatException) { }
        return -1;                                         // (not Linux)
    }

    static string Clean(string s) => string.Concat(s.Select(c => char.IsControl(c) ? '?' : c));

    /// <summary>--write-path-list=: this game's reads, added to the list unless it has them.</summary>
    public static int Write(Game game, string file)
    {
        var sums = Sums(game);
        if (File.Exists(file) && Read(file).Any(v => v.Dlls.SequenceEqual(sums)))
        { Console.WriteLine($"{file}: has this version of the game already"); return 0; }
        var flow = PathFlow.Analyse(game);
        var o = new StringBuilder();
        if (!File.Exists(file))
            o.Append("# Where the game's code reads StreamingAssets and its data folder, found on a computer (asmpatch\n" +
                     "# --write-path-list=), so that the setup need not search for it. No game code: checksums, method names.\n" + Head + "\n");
        o.Append("version\n");
        foreach (var (n, s) in sums) o.Append($"dll\t{s}\t{n}\n");
        var nth = new Dictionary<(MethodDefinition, PathFlow.Src), int>();
        int reads = 0;
        foreach (var s in flow.Sites)
        {
            int k = nth[(s.Method, s.Source)] = nth.GetValueOrDefault((s.Method, s.Source), -1) + 1;
            if (s.Source is not (PathFlow.Src.StreamingAssets or PathFlow.Src.DataPath)) continue;      // (the others: --survey only)
            var flags = (s.ReachesFiles ? "f" : "") + (s.ReachesWrite ? "w" : "") + (s.ReachesUnity ? "u" : "");
            o.Append($"read\t{s.Asm.Name.Name}\t{s.Method.MetadataToken.ToUInt32():x8}\t{s.Source}\t{k}\t{(flags == "" ? "-" : flags)}\t{Clean(s.Method.FullName)}");
            foreach (var x in s.Sinks) o.Append('\t').Append(Clean(x));
            o.Append('\n');
            reads++;
        }
        File.AppendAllText(file, o.ToString(), new UTF8Encoding(false));
        Console.WriteLine($"{file}: {reads} reads, {sums.Count} assemblies");
        return 0;
    }
}
