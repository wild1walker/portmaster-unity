// The survey's InControl Android profiles, on fake profile classes made with Cecil: an old-style
// profile (constructor: IncludePlatforms / JoystickNames / LastResortRegex), a new-style one
// (Define(): IncludePlatforms, a matcher's NameLiteral / NamePattern) and a desktop-only one.
using System.Runtime.Loader;
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace AsmPatch.Tests;

static partial class TestMain
{
    static void FakeInControl(string dir)
    {
        var m = NewModule("Assembly-CSharp");
        var str = m.TypeSystem.String;
        TypeDefinition Class(string ns, string name, TypeReference baseType, TypeAttributes extra = 0)
        {
            var t = new TypeDefinition(ns, name, TypeAttributes.Public | TypeAttributes.BeforeFieldInit | extra, baseType);
            m.Types.Add(t);
            return t;
        }
        var mgr = Class("InControl", "InputManager", m.TypeSystem.Object);
        var baseProfile = Class("InControl", "UnityInputDeviceProfile", m.TypeSystem.Object, TypeAttributes.Abstract);
        var arr = new ArrayType(str);
        var joyNames = new FieldDefinition("JoystickNames", FieldAttributes.Public, arr);
        var lastResort = new FieldDefinition("LastResortRegex", FieldAttributes.Public, str);
        baseProfile.Fields.Add(joyNames); baseProfile.Fields.Add(lastResort);
        MethodDefinition Setter(TypeDefinition t, string name, TypeReference type)
        {
            var f = new FieldDefinition("_" + name, FieldAttributes.Private, type);
            t.Fields.Add(f);
            var s = new MethodDefinition("set_" + name, MethodAttributes.Public | MethodAttributes.SpecialName | MethodAttributes.HideBySig, m.TypeSystem.Void);
            s.Parameters.Add(new ParameterDefinition(type));
            var il = s.Body.GetILProcessor();
            il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldarg_1); il.Emit(OpCodes.Stfld, f); il.Emit(OpCodes.Ret);
            t.Methods.Add(s);
            return s;
        }
        var setName = Setter(baseProfile, "Name", str);
        var setInclude = Setter(baseProfile, "IncludePlatforms", arr);
        var baseCtor = Ctor(m, ObjectCtor(m));
        baseProfile.Methods.Add(baseCtor);
        var define = new MethodDefinition("Define", MethodAttributes.Public | MethodAttributes.Virtual | MethodAttributes.NewSlot | MethodAttributes.HideBySig, m.TypeSystem.Void);
        define.Body.GetILProcessor().Emit(OpCodes.Ret);
        baseProfile.Methods.Add(define);
        // a matcher struct with NameLiteral / NamePattern fields (new style)
        var matcher = Class("InControl", "InputDeviceMatcher", new TypeReference("System", "ValueType", m, m.TypeSystem.CoreLibrary), TypeAttributes.Sealed | TypeAttributes.SequentialLayout);
        var literal = new FieldDefinition("NameLiteral", FieldAttributes.Public, str);
        var pattern = new FieldDefinition("NamePattern", FieldAttributes.Public, str);
        matcher.Fields.Add(literal); matcher.Fields.Add(pattern);

        void StoreArray(ILProcessor il, params string[] items)
        {
            il.Emit(OpCodes.Ldc_I4, items.Length); il.Emit(OpCodes.Newarr, str);
            for (int i = 0; i < items.Length; i++) { il.Emit(OpCodes.Dup); il.Emit(OpCodes.Ldc_I4, i); il.Emit(OpCodes.Ldstr, items[i]); il.Emit(OpCodes.Stelem_Ref); }
        }
        // old style: everything in the constructor
        var old = Class("InControl", "Xbox360AndroidProfile", baseProfile);
        var c = new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.SpecialName | MethodAttributes.RTSpecialName, m.TypeSystem.Void);
        var cil = c.Body.GetILProcessor();
        cil.Emit(OpCodes.Ldarg_0); cil.Emit(OpCodes.Call, baseCtor);
        cil.Emit(OpCodes.Ldarg_0); cil.Emit(OpCodes.Ldstr, "XBox 360 Controller"); cil.Emit(OpCodes.Call, setName);
        cil.Emit(OpCodes.Ldarg_0); StoreArray(cil, "Android"); cil.Emit(OpCodes.Call, setInclude);
        cil.Emit(OpCodes.Ldarg_0); StoreArray(cil, "Microsoft X-Box 360 pad", "Generic X-Box pad"); cil.Emit(OpCodes.Stfld, joyNames);
        cil.Emit(OpCodes.Ldarg_0); cil.Emit(OpCodes.Ldstr, "360"); cil.Emit(OpCodes.Stfld, lastResort);
        cil.Emit(OpCodes.Ret);
        old.Methods.Add(c);
        // new style: Define(), a matcher
        var neu = Class("InControl", "PlayStation4AndroidProfile", baseProfile);
        neu.Methods.Add(Ctor(m, baseCtor));
        var d = new MethodDefinition("Define", MethodAttributes.Public | MethodAttributes.Virtual | MethodAttributes.HideBySig, m.TypeSystem.Void);
        var v = new VariableDefinition(matcher);
        d.Body.Variables.Add(v);
        var dil = d.Body.GetILProcessor();
        dil.Emit(OpCodes.Ldarg_0); dil.Emit(OpCodes.Ldstr, "PlayStation 4 Controller"); dil.Emit(OpCodes.Call, setName);
        dil.Emit(OpCodes.Ldarg_0); StoreArray(dil, "Android"); dil.Emit(OpCodes.Call, setInclude);
        dil.Emit(OpCodes.Ldloca, v); dil.Emit(OpCodes.Initobj, matcher);
        dil.Emit(OpCodes.Ldloca, v); dil.Emit(OpCodes.Ldstr, "Sony Interactive Entertainment Wireless Controller"); dil.Emit(OpCodes.Stfld, literal);
        dil.Emit(OpCodes.Ldloca, v); dil.Emit(OpCodes.Ldstr, "Wireless Controller$"); dil.Emit(OpCodes.Stfld, pattern);
        dil.Emit(OpCodes.Ret);
        neu.Methods.Add(d);
        // desktop only
        var win = Class("InControl", "Xbox360WinProfile", baseProfile);
        var wc = new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.SpecialName | MethodAttributes.RTSpecialName, m.TypeSystem.Void);
        var wil = wc.Body.GetILProcessor();
        wil.Emit(OpCodes.Ldarg_0); wil.Emit(OpCodes.Call, baseCtor);
        wil.Emit(OpCodes.Ldarg_0); StoreArray(wil, "Windows"); wil.Emit(OpCodes.Call, setInclude);
        wil.Emit(OpCodes.Ldarg_0); StoreArray(wil, "Controller (XBOX 360 For Windows)"); wil.Emit(OpCodes.Stfld, joyNames);
        wil.Emit(OpCodes.Ret);
        win.Methods.Add(wc);
        m.Write(Path.Combine(dir, "Assembly-CSharp.dll"));
    }

    static void InControlTests()
    {
        var d = Dir("incontrol");
        FakeInControl(d);
        var game = new Game(d);
        try
        {
            var p = Survey.InControlAndroidProfiles(game);
            Check(p.Count == 2 && p[0].type == "Xbox360AndroidProfile" && p[1].type == "PlayStation4AndroidProfile",
                  "InControl: the two Android profiles found (Xbox first), the Windows one left out");
            Check(p[0].title == "XBox 360 Controller" && p[0].names.SequenceEqual(new[] { "Microsoft X-Box 360 pad", "Generic X-Box pad" }) &&
                  p[0].regex.SequenceEqual(new[] { "360" }), "InControl: old-style profile: name, joystick names, last-resort pattern");
            Check(p[1].title == "PlayStation 4 Controller" && p[1].names.SequenceEqual(new[] { "Sony Interactive Entertainment Wireless Controller" }) &&
                  p[1].regex.SequenceEqual(new[] { "Wireless Controller$" }), "InControl: new-style profile (Define, a matcher's NameLiteral / NamePattern)");
        }
        finally { game.Dispose(); }
        var w = new StringWriter();
        var old = Console.Out;
        Console.SetOut(w);
        var g2 = new Game(d);
        try { Survey.Run(g2); } finally { g2.Dispose(); Console.SetOut(old); }
        Check(w.ToString().Contains("UA_PAD_NAME=\"Microsoft X-Box 360 pad\""), "InControl: the survey suggests the Xbox 360 profile's name for UA_PAD_NAME");
    }

    /// <summary>A game's InControl actions with default pad bindings: Left and Right on the left stick only
    /// (Right through a DeviceBindingSource), SelectLeft on the stick and the d-pad, Aim on the right stick
    /// only, and (withDpadOnly) GunUp on the d-pad only, the InputControlType enum numbered unlike
    /// InControl's; with allBound every button a handheld without sticks has is bound, and only R1's
    /// action (Fire) is also on another one (Action1).</summary>
    static void FakeBindings(string dir, bool withDpadOnly, bool allBound = false)
    {
        var m = NewModule("Assembly-CSharp-firstpass");
        var ict = Enum(m, "InControl", "InputControlType", ("None", 0), ("DPadLeft", 3), ("LeftStickLeft", 13), ("LeftStickRight", 14),
                       ("RightStickLeft", 17), ("DPadUp", 21), ("LeftStickButton", 22), ("Action1", 30), ("Action2", 31), ("Action3", 32),
                       ("Action4", 33), ("LeftBumper", 40), ("RightBumper", 41), ("LeftTrigger", 42), ("RightTrigger", 43), ("Back", 50));
        var src = new TypeDefinition("InControl", "BindingSource", TypeAttributes.Public | TypeAttributes.Abstract, m.TypeSystem.Object);
        m.Types.Add(src);
        var dev = new TypeDefinition("InControl", "DeviceBindingSource", TypeAttributes.Public, src);
        var devCtor = new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.SpecialName | MethodAttributes.RTSpecialName, m.TypeSystem.Void);
        devCtor.Parameters.Add(new ParameterDefinition(ict));
        devCtor.Body.GetILProcessor().Emit(OpCodes.Ret);
        dev.Methods.Add(devCtor);
        m.Types.Add(dev);
        var action = new TypeDefinition("InControl", "PlayerAction", TypeAttributes.Public, m.TypeSystem.Object);
        MethodDefinition Add(TypeReference p)
        {
            var a = new MethodDefinition("AddDefaultBinding", MethodAttributes.Public | MethodAttributes.HideBySig, m.TypeSystem.Void);
            a.Parameters.Add(new ParameterDefinition(p));
            a.Body.GetILProcessor().Emit(OpCodes.Ret);
            action.Methods.Add(a);
            return a;
        }
        var addControl = Add(ict);
        var addSource = Add(src);
        m.Types.Add(action);
        var set = new TypeDefinition("", "GameActions", TypeAttributes.Public, m.TypeSystem.Object);
        var fields = new Dictionary<string, FieldDefinition>();
        foreach (var n in new[] { "Left", "Right", "SelectLeft", "GunUp", "Fire", "Aim", "Jump", "Use", "Map", "Menu", "Dodge", "Item", "Shield" })
            set.Fields.Add(fields[n] = new FieldDefinition(n, FieldAttributes.Public, action));
        var c = new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.SpecialName | MethodAttributes.RTSpecialName, m.TypeSystem.Void);
        var il = c.Body.GetILProcessor();
        void Bind(string f, int control) { il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, fields[f]); il.Emit(OpCodes.Ldc_I4_S, (sbyte)control); il.Emit(OpCodes.Callvirt, addControl); }
        Bind("Left", 13);
        il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, fields["Right"]); il.Emit(OpCodes.Ldc_I4_S, (sbyte)14);
        il.Emit(OpCodes.Newobj, devCtor); il.Emit(OpCodes.Callvirt, addSource);
        Bind("SelectLeft", 13); Bind("SelectLeft", 3);
        if (withDpadOnly) Bind("GunUp", 21);
        Bind("Fire", 30);
        Bind("Aim", 17);
        if (allBound)
        {
            Bind("Jump", 31); Bind("Use", 32); Bind("Map", 33); Bind("Menu", 50); Bind("Dodge", 42); Bind("Item", 43);
            Bind("Shield", 40); Bind("Fire", 41);
        }
        il.Emit(OpCodes.Ret);
        set.Methods.Add(c);
        m.Types.Add(set);
        // InControl's own example, compiled into the game: left out of the survey
        var ex = new TypeDefinition("BindingsExample", "PlayerActions", TypeAttributes.Public, m.TypeSystem.Object);
        var exLeft = new FieldDefinition("Left", FieldAttributes.Public, action);
        ex.Fields.Add(exLeft);
        var ec = new MethodDefinition("CreateWithDefaultBindings", MethodAttributes.Public | MethodAttributes.Static | MethodAttributes.HideBySig, m.TypeSystem.Void);
        var eil = ec.Body.GetILProcessor();
        eil.Emit(OpCodes.Ldnull); eil.Emit(OpCodes.Ldfld, exLeft); eil.Emit(OpCodes.Ldc_I4_3); eil.Emit(OpCodes.Callvirt, addControl);
        eil.Emit(OpCodes.Ret);
        ex.Methods.Add(ec);
        m.Types.Add(ex);
        m.Write(Path.Combine(dir, "Assembly-CSharp-firstpass.dll"));
    }

    static void InControlBindingsTests()
    {
        foreach (var dpadOnly in new[] { true, false })
        {
            var d = Dir("incontrol-bindings-" + dpadOnly);
            FakeBindings(d, dpadOnly);
            var game = new Game(d);
            try
            {
                var b = Survey.InControlBindings(game);
                Check(b.Contains(("GameActions.Left", "LeftStickLeft")) && b.Contains(("GameActions.Right", "LeftStickRight")) &&
                      b.Contains(("GameActions.SelectLeft", "DPadLeft")) && b.Contains(("GameActions.Fire", "Action1")) &&
                      b.Contains(("GameActions.Aim", "RightStickLeft")) && b.Count == (dpadOnly ? 7 : 6),
                      $"InControl bindings: actions and controls read by name (also through a DeviceBindingSource), d-pad-only action {dpadOnly}");
            }
            finally { game.Dispose(); }
            var w = new StringWriter();
            var old = Console.Out;
            Console.SetOut(w);
            var g2 = new Game(d);
            try { Survey.Run(g2); } finally { g2.Dispose(); Console.SetOut(old); }
            var o = w.ToString();
            Check(o.Contains("the left stick alone (no d-pad binding): GameActions.Left, GameActions.Right"), "InControl bindings: the stick-only actions listed");
            Check(dpadOnly ? o.Contains("-> UA_DPAD_STICK=auto (") && o.Contains("own bindings GameActions.GunUp need a UA_DPAD_SWAP")
                           : o.Contains("-> UA_DPAD_STICK=auto,both ("),
                  dpadOnly ? "InControl bindings: a d-pad-only action -> UA_DPAD_STICK=auto and UA_DPAD_SWAP" : "InControl bindings: no d-pad-only action -> UA_DPAD_STICK=auto,both");
            Check(o.Contains("    every binding, by control:\n      DPad" + (dpadOnly ? "Up: GameActions.GunUp\n      DPad" : "") + "Left: GameActions.SelectLeft\n") &&
                  o.Contains("\n      RightStickLeft: GameActions.Aim\n      Action1: GameActions.Fire\n"),
                  "InControl bindings: every binding listed by control, in a handheld's order");
            Check(o.Contains("the right stick alone (no other binding): GameActions.Aim\n  -> a handheld without a right stick cannot do those"),
                  "InControl bindings: a right-stick-only action noted");
            Check(o.Contains("-> UA_DPAD_SWAP=select (Select: the game binds nothing to it") == dpadOnly,
                  "InControl bindings: the swap button is one the game binds nothing to (only with d-pad-only actions)");
        }
        // every button bound: the swap button is the one whose action another button also does
        var da = Dir("incontrol-bindings-all");
        FakeBindings(da, true, allBound: true);
        var w2 = new StringWriter();
        var old2 = Console.Out;
        Console.SetOut(w2);
        var g3 = new Game(da);
        try { Survey.Run(g3); } finally { g3.Dispose(); Console.SetOut(old2); }
        Check(w2.ToString().Contains("-> UA_DPAD_SWAP=r1 (R1: the game binds every button a handheld without sticks has; R1 only GameActions.Fire, which other buttons also do"),
              "InControl bindings: every button bound -> the swap button whose actions are also elsewhere");
    }

    static void FakeWindowsInControl(string dir, bool windowsBuild = true, bool withCore = true, bool withBluetooth = true)
    {
        MethodDefinition getOsDef = null;
        if (withCore)
        {
            var cm = NewModule("UnityEngine.CoreModule");
            var sysInfo = new TypeDefinition("UnityEngine", "SystemInfo", TypeAttributes.Public | TypeAttributes.BeforeFieldInit, cm.TypeSystem.Object);
            getOsDef = new MethodDefinition("get_operatingSystem", MethodAttributes.Public | MethodAttributes.Static | MethodAttributes.HideBySig | MethodAttributes.SpecialName, cm.TypeSystem.String);
            var gil = getOsDef.Body.GetILProcessor();
            gil.Emit(OpCodes.Ldstr, "Android OS 11 / API-30");
            gil.Emit(OpCodes.Ret);
            sysInfo.Methods.Add(getOsDef);
            cm.Types.Add(sysInfo);
            cm.Write(Path.Combine(dir, "UnityEngine.CoreModule.dll"));
        }

        var m = NewModule("InControl");
        var str = m.TypeSystem.String;
        var toUpper = new MethodReference("ToUpper", str, str) { HasThis = true };
        var util = new TypeDefinition("InControl", "Utility", TypeAttributes.Public | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.BeforeFieldInit, m.TypeSystem.Object);
        var getWin = new MethodDefinition("GetWindowsVersion", MethodAttributes.Private | MethodAttributes.Static | MethodAttributes.HideBySig, str);
        var wil = getWin.Body.GetILProcessor();
        wil.Emit(OpCodes.Ldstr, "Windows 10");
        wil.Emit(OpCodes.Ret);
        util.Methods.Add(getWin);

        var getPlat = new MethodDefinition("GetPlatformName", MethodAttributes.Public | MethodAttributes.Static | MethodAttributes.HideBySig, str);
        getPlat.Parameters.Add(new ParameterDefinition("uppercase", ParameterAttributes.None, m.TypeSystem.Boolean));
        var pil = getPlat.Body.GetILProcessor();
        if (windowsBuild)
            pil.Emit(OpCodes.Call, getWin);
        else
            pil.Emit(OpCodes.Call, m.ImportReference(getOsDef));
        var done = pil.Create(OpCodes.Ret);
        pil.Emit(OpCodes.Ldarg_0);
        pil.Emit(OpCodes.Brfalse_S, done);
        pil.Emit(OpCodes.Callvirt, toUpper);
        pil.Append(done);
        util.Methods.Add(getPlat);
        m.Types.Add(util);

        if (withBluetooth)
        {
            var xb = new TypeDefinition("InControl.UnityDeviceProfiles", "XboxOneBluetoothAndroidUnityProfile", TypeAttributes.Public | TypeAttributes.BeforeFieldInit, m.TypeSystem.Object);
            var ltField = new FieldDefinition("LeftTriggerAxis", FieldAttributes.Public, m.TypeSystem.Int32);
            var rtField = new FieldDefinition("RightTriggerAxis", FieldAttributes.Public, m.TypeSystem.Int32);
            xb.Fields.Add(ltField); xb.Fields.Add(rtField);
            xb.Methods.Add(Ctor(m, ObjectCtor(m)));
            var analog = new MethodDefinition("Analog", MethodAttributes.Family | MethodAttributes.Static | MethodAttributes.HideBySig, m.TypeSystem.Int32);
            analog.Parameters.Add(new ParameterDefinition("index", ParameterAttributes.None, m.TypeSystem.Int32));
            var ail = analog.Body.GetILProcessor();
            ail.Emit(OpCodes.Ldarg_0); ail.Emit(OpCodes.Ret);
            xb.Methods.Add(analog);
            var def = new MethodDefinition("Define", MethodAttributes.Public | MethodAttributes.HideBySig, m.TypeSystem.Void);
            var dil = def.Body.GetILProcessor();
            dil.Emit(OpCodes.Ldstr, "Left Trigger"); dil.Emit(OpCodes.Pop);
            dil.Emit(OpCodes.Ldarg_0); dil.Emit(OpCodes.Ldc_I4_S, (sbyte)12); dil.Emit(OpCodes.Call, analog); dil.Emit(OpCodes.Stfld, ltField);
            dil.Emit(OpCodes.Ldstr, "Right Trigger"); dil.Emit(OpCodes.Pop);
            dil.Emit(OpCodes.Ldarg_0); dil.Emit(OpCodes.Ldc_I4_S, (sbyte)11); dil.Emit(OpCodes.Call, analog); dil.Emit(OpCodes.Stfld, rtField);
            dil.Emit(OpCodes.Ret);
            xb.Methods.Add(def);
            m.Types.Add(xb);
        }

        var kb = new TypeDefinition("InControl", "UnityKeyboardProvider", TypeAttributes.Public | TypeAttributes.BeforeFieldInit, m.TypeSystem.Object);
        kb.Methods.Add(Ctor(m, ObjectCtor(m)));
        var getKey = new MethodDefinition("GetKeyIsPressed", MethodAttributes.Public | MethodAttributes.HideBySig, m.TypeSystem.Boolean);
        getKey.Parameters.Add(new ParameterDefinition("key", ParameterAttributes.None, m.TypeSystem.Int32));
        var kil = getKey.Body.GetILProcessor();
        kil.Emit(OpCodes.Ldc_I4_1); kil.Emit(OpCodes.Ret);
        kb.Methods.Add(getKey);
        var anyKey = new MethodDefinition("AnyKeyIsPressed", MethodAttributes.Public | MethodAttributes.HideBySig, m.TypeSystem.Boolean);
        var akl = anyKey.Body.GetILProcessor();
        akl.Emit(OpCodes.Ldc_I4_1); akl.Emit(OpCodes.Ret);
        kb.Methods.Add(anyKey);
        m.Types.Add(kb);

        m.Write(Path.Combine(dir, "InControl.dll"));
    }

    static (string lower, string upper, int lt, int rt, bool getKey, bool anyKey) RunFakeInControl(string coreDir, string icDir)
    {
        var ctx = new AssemblyLoadContext("ic" + Guid.NewGuid(), isCollectible: true);
        try
        {
            ctx.LoadFromStream(new MemoryStream(File.ReadAllBytes(Path.Combine(coreDir, "UnityEngine.CoreModule.dll"))));
            var asm = ctx.LoadFromStream(new MemoryStream(File.ReadAllBytes(Path.Combine(icDir, "InControl.dll"))));
            var util = asm.GetType("InControl.Utility", true);
            var gm = util.GetMethod("GetPlatformName");
            var lower = (string)gm.Invoke(null, new object[] { false });
            var upper = (string)gm.Invoke(null, new object[] { true });
            var xbType = asm.GetType("InControl.UnityDeviceProfiles.XboxOneBluetoothAndroidUnityProfile", true);
            var xb = Activator.CreateInstance(xbType);
            xbType.GetMethod("Define").Invoke(xb, null);
            int lt = (int)xbType.GetField("LeftTriggerAxis").GetValue(xb);
            int rt = (int)xbType.GetField("RightTriggerAxis").GetValue(xb);
            var kbType = asm.GetType("InControl.UnityKeyboardProvider", true);
            var kb = Activator.CreateInstance(kbType);
            bool gk = (bool)kbType.GetMethod("GetKeyIsPressed").Invoke(kb, new object[] { 1 });
            bool ak = (bool)kbType.GetMethod("AnyKeyIsPressed").Invoke(kb, null);
            return (lower, upper, lt, rt, gk, ak);
        }
        finally { ctx.Unload(); }
    }

    static void InControlPatchTests()
    {
        var d = Dir("ic-win"); var o = Path.Combine(tmp, "ic-win-out");
        FakeWindowsInControl(d);
        var before = RunFakeInControl(d, d);
        Check(before.lower == "Windows 10" && before.lt == 12 && before.rt == 11 && before.getKey && before.anyKey,
              "incontrol-android: unpatched Windows build returns Windows 10, triggers 12/11, keyboard active");

        // default run applies incontrol-android and skips opt-in incontrol-no-keyboard
        var (st, outp) = Patch(d, o);
        Check(st == 0 && outp.Contains("ok   incontrol-android: InControl.dll: InControl.Utility.GetPlatformName: GetWindowsVersion() -> UnityEngine.SystemInfo.get_operatingSystem()") &&
              outp.Contains("Analog(12)->Analog(6), Analog(11)->Analog(7)") &&
              outp.Contains("skip incontrol-no-keyboard (opt-in"),
              "incontrol-android: default run patches GetPlatformName and Bluetooth triggers; incontrol-no-keyboard skipped");
        var after = RunFakeInControl(d, o);
        Check(after.lower == "Android OS 11 / API-30" && after.upper == "ANDROID OS 11 / API-30" &&
              after.lt == 6 && after.rt == 7 && after.getKey && after.anyKey,
              "incontrol-android: runtime returns Android OS and trigger axes 6/7; keyboard unchanged");

        // second run on patched DLLs: already applied, nothing written
        var d2 = Dir("ic-win-again"); var o2 = Path.Combine(tmp, "ic-win-again-out");
        File.Copy(Path.Combine(d, "UnityEngine.CoreModule.dll"), Path.Combine(d2, "UnityEngine.CoreModule.dll"));
        File.Copy(Path.Combine(o, "InControl.dll"), Path.Combine(d2, "InControl.dll"));
        (st, outp) = Patch(d2, o2);
        Check(st == 0 && outp.Contains("done incontrol-android") && NoDlls(o2), "incontrol-android: patched twice: already applied, nothing written");

        // opt-in incontrol-no-keyboard disables both keyboard methods
        var oKb = Path.Combine(tmp, "ic-nokb-out");
        (st, outp) = Patch(d, oKb, with: new[] { "incontrol-no-keyboard" });
        Check(st == 0 && outp.Contains("ok   incontrol-no-keyboard: InControl.dll: InControl.UnityKeyboardProvider.GetKeyIsPressed") &&
              outp.Contains("ok   incontrol-no-keyboard: InControl.dll: InControl.UnityKeyboardProvider.AnyKeyIsPressed"),
              "incontrol-no-keyboard: applied when named");
        var afterKb = RunFakeInControl(d, oKb);
        Check(!afterKb.getKey && !afterKb.anyKey && afterKb.lower == "Android OS 11 / API-30",
              "incontrol-no-keyboard: GetKeyIsPressed and AnyKeyIsPressed return false");
        var dKb2 = Dir("ic-nokb-again"); var oKb2 = Path.Combine(tmp, "ic-nokb-again-out");
        File.Copy(Path.Combine(d, "UnityEngine.CoreModule.dll"), Path.Combine(dKb2, "UnityEngine.CoreModule.dll"));
        File.Copy(Path.Combine(oKb, "InControl.dll"), Path.Combine(dKb2, "InControl.dll"));
        (st, outp) = Patch(dKb2, oKb2, with: new[] { "incontrol-no-keyboard" });
        Check(st == 0 && outp.Contains("done incontrol-no-keyboard") && NoDlls(oKb2), "incontrol-no-keyboard: patched twice: already applied");

        // Linux-built InControl (already uses SystemInfo.operatingSystem, no Bluetooth profile): done, nothing written
        var dLin = Dir("ic-linux"); var oLin = Path.Combine(tmp, "ic-linux-out");
        FakeWindowsInControl(dLin, windowsBuild: false, withCore: true, withBluetooth: false);
        (st, outp) = Patch(dLin, oLin);
        Check(st == 0 && outp.Contains("done incontrol-android") && NoDlls(oLin), "incontrol-android: Linux build already uses SystemInfo.operatingSystem");

        // Windows build without UnityEngine.CoreModule: fails cleanly, nothing written
        var dNoCore = Dir("ic-nocore"); var oNoCore = Path.Combine(tmp, "ic-nocore-out");
        FakeWindowsInControl(dNoCore, windowsBuild: true, withCore: false, withBluetooth: false);
        (st, outp) = Patch(dNoCore, oNoCore);
        Check(st == 1 && outp.Contains("FAIL incontrol-android") && NoDlls(oNoCore), "incontrol-android: missing SystemInfo.get_operatingSystem fails cleanly");
    }
}
