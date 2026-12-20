// standard-bloom-light: a fake Bloom with the Standard Assets' fields, run before and after; one whose quality is
// something else is left alone.
using System.Runtime.Loader;
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch.Tests;

static partial class TestMain
{
    static void StandardBloomTests()
    {
        var d = Dir("bloom");
        var m = NewModule("Assembly-CSharp-firstpass");
        const string Ns = "UnityStandardAssets.ImageEffects";
        FakeBloom(m, Ns, "Bloom", Enum(m, Ns, "BloomQuality", ("Cheap", 0), ("High", 1)));
        FakeBloom(m, "", "Bloom", m.TypeSystem.Int32);             // (another effect of that name)
        m.Write(Path.Combine(d, "Assembly-CSharp-firstpass.dll"));
        File.Copy(Path.Combine(d, "Assembly-CSharp-firstpass.dll"), Path.Combine(d, "Assembly-CSharp.dll"));

        (int, int) Render(string dir, string type)
        {
            var t = new AssemblyLoadContext(null).LoadFromAssemblyPath(Path.Combine(dir, "Assembly-CSharp-firstpass.dll")).GetType(type);
            var o = Activator.CreateInstance(t);
            t.GetMethod("OnRenderImage").Invoke(o, new object[] { null, null });
            return (Convert.ToInt32(t.GetField("quality").GetValue(o)), (int)t.GetField("bloomBlurIterations").GetValue(o));
        }
        Check(Render(d, Ns + ".Bloom") == (1, 2), "standard-bloom-light: unpatched, High and two iterations");
        var plain = Path.Combine(tmp, "bloom-plain");
        var (st, outp) = Patch(d, plain);
        Check(st == 0 && NoDlls(plain), "standard-bloom-light: not applied unless named");
        var o = Path.Combine(tmp, "bloom-out");
        (st, outp) = Patch(d, o, with: new[] { "standard-bloom-light" });
        Check(st == 0 && Render(o, Ns + ".Bloom") == (0, 1), "standard-bloom-light: Cheap and one iteration");
        Check(Render(o, "Bloom") == (1, 2), "standard-bloom-light: another Bloom left alone");
        (st, outp) = Patch(o, Path.Combine(tmp, "bloom-again"), with: new[] { "standard-bloom-light" });
        Check(st == 0 && outp.Contains("already at quality Cheap"), "standard-bloom-light: a second run finds it done");
    }

    static void FakeBloom(ModuleDefinition m, string ns, string name, TypeReference quality)
    {
        var t = new TypeDefinition(ns, name, TypeAttributes.Public | TypeAttributes.Class, m.TypeSystem.Object);
        var q = new FieldDefinition("quality", FieldAttributes.Public, quality);
        var n = new FieldDefinition("bloomBlurIterations", FieldAttributes.Public, m.TypeSystem.Int32);
        t.Fields.Add(q); t.Fields.Add(n);
        var c = new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.SpecialName | MethodAttributes.RTSpecialName, m.TypeSystem.Void);
        var il = c.Body.GetILProcessor();
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Call, ObjectCtor(m));
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldc_I4_1); il.Emit(OpCodes.Stfld, q);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldc_I4_2); il.Emit(OpCodes.Stfld, n); il.Emit(OpCodes.Ret);
        var r = new MethodDefinition("OnRenderImage", MethodAttributes.Public, m.TypeSystem.Void);
        r.Parameters.Add(new ParameterDefinition(m.TypeSystem.Object)); r.Parameters.Add(new ParameterDefinition(m.TypeSystem.Object));
        r.Body.GetILProcessor().Emit(OpCodes.Ret);
        t.Methods.Add(c); t.Methods.Add(r); m.Types.Add(t);
    }
}
