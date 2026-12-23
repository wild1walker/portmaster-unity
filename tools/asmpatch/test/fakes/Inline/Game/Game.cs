// A stand-in game assembly for the inline test (written for the test): hot callers that use InlineLib's
// small methods in loops, a throwing index, and a call on a null receiver.
using InlineLib;

public static class Hot
{
    public static float Walk(Bag<Obj> objs, Bag<float> xs, float t)
    {
        float s = 0f;
        for (int i = 0; i < objs.Count; i++)
        {
            Obj o = objs[i];
            if (!o) continue;
            float x = xs[i % xs.Count];
            V v = new V(x, t * 3f) - new V(t, x * 0.5f);
            s += M.Clamp(v.Sqr - 1f, -50f, 50f) + M.Abs(x - t) + M.Lerp(s, x, t);
            s += M.Floor(x * 7.25f) + v.Scaled(t * x).y;
            s += o.GetValue();
        }
        return s;
    }
    public static float At(Bag<float> xs, int i) { return xs[i]; }
    public static int Value(Obj o) { return o.GetValue(); }
}

// regex-once: methods that make a Regex of a constant pattern (Zone, Two, Bad: for themselves; the others let it out)
public static class RegexUser
{
    public static System.Text.RegularExpressions.Regex kept;
    public static string Zone(string s)
    {
        var regex = new System.Text.RegularExpressions.Regex("^D(?<d>[0-9]{2})Z(?<z>[0-9]{2})S(?<s>[0-9]{2})$");
        var m = regex.Match(s);
        return m.Success ? m.Groups["d"].Value + "/" + m.Groups["z"].Value + "/" + m.Groups["s"].Value : null;
    }
    public static string Two(string s, bool first)
    {
        if (first) { var a = new System.Text.RegularExpressions.Regex("[0-9]+"); var r = a.Replace(s, "#"); if (a.IsMatch(r)) return "left"; return r; }
        var b = new System.Text.RegularExpressions.Regex("[a-z]"); var n = 0;
        for (var m = b.Match(s); m.Success; m = m.NextMatch()) n++;
        return n + (b.IsMatch(s) ? "y" : "n");
    }
    public static bool Bad(string s) { var r = new System.Text.RegularExpressions.Regex("(["); return r.IsMatch(s) || r.IsMatch(s + s); }
    public static object Out(string s) { var r = new System.Text.RegularExpressions.Regex("x"); return r.IsMatch(s) ? r : null; }
    public static bool Field(string s) { var r = new System.Text.RegularExpressions.Regex("y"); kept = r; return r.IsMatch(s); }
    public static bool Param(string s, string p) { var r = new System.Text.RegularExpressions.Regex(p); return r.IsMatch(s) && r.IsMatch(s + s); }
}
