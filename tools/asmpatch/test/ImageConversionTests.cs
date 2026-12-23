// image-conversion: a game built against an engine whose Texture2D has the picture methods (as Unity 5.6's), run
// after the patch with an engine that has them in UnityEngine.ImageConversion, in a module UnityEngine.dll forwards to
// (as 2017.4's): each call arrives with its texture and arguments, and the unpatched game fails there.
using System.Reflection;
using System.Runtime.Loader;
using Mono.Cecil;
using Mono.Cecil.Cil;
using MethodAttributes = Mono.Cecil.MethodAttributes;
using TypeAttributes = Mono.Cecil.TypeAttributes;

namespace AsmPatch.Tests;

static partial class TestMain
{
    static void ImageConversionTests()
    {
        const string P = "image-conversion";
        var d = Dir("image");                   // the game's Managed: the old engine
        var old = NewModule("UnityEngine");
        var tex = FakeTexture(old);
        var flags = new TypeDefinition("", "EXRFlags", TypeAttributes.NestedPublic | TypeAttributes.Sealed, new TypeReference("System", "Enum", old, old.TypeSystem.CoreLibrary));
        flags.Fields.Add(new FieldDefinition("value__", Mono.Cecil.FieldAttributes.Public | Mono.Cecil.FieldAttributes.SpecialName | Mono.Cecil.FieldAttributes.RTSpecialName, old.TypeSystem.Int32));
        tex.NestedTypes.Add(flags);
        var ts = old.TypeSystem;
        var bytes = new ArrayType(ts.Byte);
        var methods = new List<MethodDefinition>
        {
            Picture(tex, "LoadImage", ts.Boolean, false, bytes), Picture(tex, "LoadImage", ts.Boolean, false, bytes, ts.Boolean),
            Picture(tex, "EncodeToPNG", bytes, false), Picture(tex, "EncodeToJPG", bytes, false), Picture(tex, "EncodeToJPG", bytes, false, ts.Int32),
            Picture(tex, "EncodeToEXR", bytes, false), Picture(tex, "EncodeToEXR", bytes, false, flags),
        };
        var stays = Picture(tex, "GetRawTextureData", bytes, false);
        old.Write(Path.Combine(d, "UnityEngine.dll"));

        // the game: one static method per call, its arguments handed on
        var g = NewModule("Assembly-CSharp");
        var game = new TypeDefinition("", "Photo", TypeAttributes.Public, g.TypeSystem.Object);
        g.Types.Add(game);
        for (int n = 0; n <= methods.Count; n++)
        {
            var to = g.ImportReference(n < methods.Count ? methods[n] : stays);
            var m = new MethodDefinition("Call" + n, MethodAttributes.Public | MethodAttributes.Static, to.ReturnType);
            m.Parameters.Add(new ParameterDefinition(to.DeclaringType));
            foreach (var p in to.Parameters) m.Parameters.Add(new ParameterDefinition(p.ParameterType));
            var il = m.Body.GetILProcessor();
            for (int a = 0; a < m.Parameters.Count; a++) il.Emit(OpCodes.Ldarg, m.Parameters[a]);
            il.Emit(OpCodes.Callvirt, to); il.Emit(OpCodes.Ret);
            game.Methods.Add(m);
        }
        g.Write(Path.Combine(d, "Assembly-CSharp.dll"));

        var (st, outp) = Patch(d, Path.Combine(tmp, "image-plain"));
        Check(st == 0 && NoDlls(Path.Combine(tmp, "image-plain")), P + ": not applied unless named");
        var o = Path.Combine(tmp, "image-out");
        (st, outp) = Patch(d, o, with: new[] { P });
        Check(st == 0 && File.Exists(Path.Combine(o, "Assembly-CSharp.dll")) && !File.Exists(Path.Combine(o, "UnityEngine.dll")),
              P + ": the game's assembly is written, the engine's is not");

        // the new engine: Texture2D without them, ImageConversion in its own module, forwarded
        var e = Dir("image-engine");
        var mod = NewModule("UnityEngine.ImageConversionModule");
        var facade = NewModule("UnityEngine");
        var ntex = FakeTexture(facade);
        var nflags = new TypeDefinition("", "EXRFlags", TypeAttributes.NestedPublic | TypeAttributes.Sealed, new TypeReference("System", "Enum", facade, facade.TypeSystem.CoreLibrary));
        nflags.Fields.Add(new FieldDefinition("value__", Mono.Cecil.FieldAttributes.Public | Mono.Cecil.FieldAttributes.SpecialName | Mono.Cecil.FieldAttributes.RTSpecialName, facade.TypeSystem.Int32));
        ntex.NestedTypes.Add(nflags);
        Picture(ntex, "GetRawTextureData", new ArrayType(facade.TypeSystem.Byte), false);
        var conv = new TypeDefinition("UnityEngine", "ImageConversion", TypeAttributes.Public | TypeAttributes.Abstract | TypeAttributes.Sealed, mod.TypeSystem.Object);
        mod.Types.Add(conv);
        var mt = mod.TypeSystem;
        var mb = new ArrayType(mt.Byte);
        var t2 = mod.ImportReference(ntex);
        Picture(conv, "LoadImage", mt.Boolean, true, t2, mb); Picture(conv, "LoadImage", mt.Boolean, true, t2, mb, mt.Boolean);
        Picture(conv, "EncodeToPNG", mb, true, t2); Picture(conv, "EncodeToJPG", mb, true, t2); Picture(conv, "EncodeToJPG", mb, true, t2, mt.Int32);
        Picture(conv, "EncodeToEXR", mb, true, t2); Picture(conv, "EncodeToEXR", mb, true, t2, mod.ImportReference(nflags));
        mod.Write(Path.Combine(e, "UnityEngine.ImageConversionModule.dll"));
        var scope = new AssemblyNameReference("UnityEngine.ImageConversionModule", new Version(1, 0, 0, 0));
        facade.AssemblyReferences.Add(scope);
        facade.ExportedTypes.Add(new ExportedType("UnityEngine", "ImageConversion", facade, scope) { IsForwarder = true });
        facade.Write(Path.Combine(e, "UnityEngine.dll"));

        // runs every call; the string each fake method leaves in Texture2D.log, or the exception's name
        string[] Run(string dir, string engine)
        {
            var c = new AssemblyLoadContext(null);
            c.Resolving += (x, n) => File.Exists(Path.Combine(engine, n.Name + ".dll")) ? x.LoadFromAssemblyPath(Path.Combine(engine, n.Name + ".dll")) : null;
            var photo = c.LoadFromAssemblyPath(Path.Combine(dir, "Assembly-CSharp.dll")).GetType("Photo");
            var texture = c.LoadFromAssemblyName(new System.Reflection.AssemblyName("UnityEngine")).GetType("UnityEngine.Texture2D");
            return photo.GetMethods(BindingFlags.Public | BindingFlags.Static).OrderBy(m => m.Name, StringComparer.Ordinal).Select(m =>
            {
                var t = Activator.CreateInstance(texture);
                var args = m.GetParameters().Skip(1).Select(p => p.ParameterType == typeof(byte[]) ? new byte[] { 7 } : p.ParameterType == typeof(bool) ? true
                    : p.ParameterType == typeof(int) ? 75 : (object)System.Enum.ToObject(p.ParameterType, 2)).Prepend(t).ToArray();
                try { m.Invoke(null, args); } catch (TargetInvocationException x) { return x.InnerException.GetType().Name; }
                return (string)texture.GetField("log").GetValue(t);
            }).ToArray();
        }
        var want = new[] { "LoadImage/1", "LoadImage/2", "EncodeToPNG/0", "EncodeToJPG/0", "EncodeToJPG/1", "EncodeToEXR/0", "EncodeToEXR/1", "GetRawTextureData/0" };
        Check(Run(d, d).SequenceEqual(want), P + ": the game as built, its own engine");
        Check(Run(d, e).SequenceEqual(Enumerable.Repeat("MissingMethodException", 7).Append(want[7])), P + ": unpatched, the new engine lacks the seven methods");
        var got = Run(o, e);
        Check(got.SequenceEqual(want), P + ": patched, every call reaches ImageConversion with its texture: " + string.Join(" ", got));

        var again = Dir("image-again-in");
        File.Copy(Path.Combine(d, "UnityEngine.dll"), Path.Combine(again, "UnityEngine.dll"));
        File.Copy(Path.Combine(o, "Assembly-CSharp.dll"), Path.Combine(again, "Assembly-CSharp.dll"));
        (st, outp) = Patch(again, Path.Combine(tmp, "image-again"), with: new[] { P });
        Check(st == 0 && outp.Contains("done " + P) && NoDlls(Path.Combine(tmp, "image-again")), P + ": a second run finds it done");

        // a delegate of the method: refused, nothing written
        var f = Dir("image-ftn");
        File.Copy(Path.Combine(d, "UnityEngine.dll"), Path.Combine(f, "UnityEngine.dll"));
        var fm = NewModule("Assembly-CSharp");
        var ft = new TypeDefinition("", "Photo", TypeAttributes.Public, fm.TypeSystem.Object);
        var fx = new MethodDefinition("Ftn", MethodAttributes.Public | MethodAttributes.Static, fm.TypeSystem.Void);
        var fil = fx.Body.GetILProcessor();
        fil.Emit(OpCodes.Ldftn, fm.ImportReference(methods[2])); fil.Emit(OpCodes.Pop); fil.Emit(OpCodes.Ret);
        ft.Methods.Add(fx); fm.Types.Add(ft);
        fm.Write(Path.Combine(f, "Assembly-CSharp.dll"));
        (st, outp) = Patch(f, Path.Combine(tmp, "image-ftn-out"), with: new[] { P });
        Check(st == 1 && outp.Contains("not a plain call") && NoDlls(Path.Combine(tmp, "image-ftn-out")), P + ": a delegate of the method is refused");
    }

    static TypeDefinition FakeTexture(ModuleDefinition m)
    {
        var t = new TypeDefinition("UnityEngine", "Texture2D", TypeAttributes.Public, m.TypeSystem.Object);
        t.Fields.Add(new FieldDefinition("log", Mono.Cecil.FieldAttributes.Public, m.TypeSystem.String));
        t.Methods.Add(Ctor(m, ObjectCtor(m)));
        m.Types.Add(t);
        return t;
    }

    /// <summary>A method that notes "name/number of arguments besides the texture" in its texture's log.</summary>
    static MethodDefinition Picture(TypeDefinition t, string name, TypeReference returns, bool isStatic, params TypeReference[] ps)
    {
        var x = new MethodDefinition(name, MethodAttributes.Public | MethodAttributes.HideBySig | (isStatic ? MethodAttributes.Static : 0), returns);
        foreach (var p in ps) x.Parameters.Add(new ParameterDefinition(p));
        var log = isStatic ? new FieldReference("log", t.Module.TypeSystem.String, ps[0]) : (FieldReference)t.Fields.First(f => f.Name == "log");
        var il = x.Body.GetILProcessor();
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldstr, $"{name}/{ps.Length - (isStatic ? 1 : 0)}"); il.Emit(OpCodes.Stfld, log);
        il.Emit(returns.IsArray ? OpCodes.Ldnull : OpCodes.Ldc_I4_1); il.Emit(OpCodes.Ret);
        t.Methods.Add(x);
        return x;
    }
}
