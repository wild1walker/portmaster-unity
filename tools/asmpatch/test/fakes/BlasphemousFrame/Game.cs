// Stand-ins for the frame-cut patches' tests (written here, no game code): the parts of the classes the patches look at,
// doing what the game's do, and the driver that runs them frame by frame.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Threading;
using UnityEngine;
using UnityEngine.SceneManagement;

namespace Gameplay.GameControllers.Environment.Traps.FireTrap
{
    public class ElmFireTrap : MonoBehaviour { public Animator Animator { get; set; } }
    public class ElmFireTrapAudio : MonoBehaviour
    {
        public ElmFireTrap elmFireTrap; public int Updates; public Renderer spriteRenderer;
        public bool IsTrapVisible() { return spriteRenderer.IsVisibleFrom(Camera.main); }
        private void Update() { Updates++; }
        private void OnDisable() { Updates = 0; }
    }
}
namespace Gameplay.GameControllers.Enemies.Framework.IA
{
    public class NPCInputs : MonoBehaviour
    {
        public string Seen;
        private void Update() { Seen = Input.GetButtonDown("Dash") + " " + Input.GetButtonDown("Attack") + " " + Input.GetAxisRaw("Vertical") + " " + Down(); }
        bool Down() => Input.GetAxisRaw("Vertical") == -1f && Input.GetAxis("Horizontal") < 0.5f;
    }
}
namespace CreativeSpore.SmartColliders
{
    public class SmartCollider2D : MonoBehaviour
    {
        public Vector3 m_prevPos;
        public string _GetClosestHitInfo2D(Vector2 origin, Vector2 direction, float distance, int layerMask)
        {
            RaycastHit2D[] array = Physics2D.RaycastAll(origin, direction, distance, layerMask); string s = "";
            for (int i = 0; i < array.Length; i++) { RaycastHit2D h = array[i]; s += h.id.ToString() + ","; if (h.id < 0) s += h; }
            return s;
        }
    }
    public class SmartRectCollider2D : SmartCollider2D
    {
        protected bool m_pixelSnapEnabled; private bool m_preRenderPosSet; private Vector3 m_preRenderPos; public bool m_fixPositionBeforeRender;
        public bool PixelSnapEnabled { get { return m_pixelSnapEnabled; } set { m_pixelSnapEnabled = value; } }
        private void _OnPreCull(Camera cam)
        {
            if (!m_preRenderPosSet) { m_preRenderPosSet = true; m_preRenderPos = transform.position; }
            if (m_fixPositionBeforeRender)
            {
                transform.position = m_prevPos;
                if (PixelSnapEnabled) transform.position = new Vector3(MathF.Round(transform.position.x), MathF.Round(transform.position.y), MathF.Round(transform.position.z));
            }
        }
        private void _OnPostRender(Camera cam) { transform.position = m_preRenderPos; m_preRenderPosSet = false; }
    }
}
namespace Framework.Managers { public class GameSystem { public bool ShowDebug; public string Name; public void OnGUI() { FrameDriver.Drawn += Name + " "; } }
    public class Core : MonoBehaviour
    {
        public int Awoken; public List<GameSystem> systems = new List<GameSystem> { new GameSystem { Name = "A" }, new GameSystem { Name = "B" } };
        private void Awake() { Awoken++; }
        public void SetDebug(string system, bool value) { foreach (GameSystem s in systems) if (s.Name == system) s.ShowDebug = value; }
        private void OnGUI() { for (int i = 0; i < systems.Count; i++) if (systems[i].ShowDebug) systems[i].OnGUI(); }
    } }
namespace Framework.FrameworkCore
{
    public class FpsLimiter : MonoBehaviour
    {
        private float TargetDeltaTime = 1f / 60f; private float last;
        private void ForceDeltaTimeDelay()
        {
            float d = last + TargetDeltaTime - Time.realtimeSinceStartup;
            if (d > 0f) Thread.Sleep((int)(d * 1000f));
            last = Time.realtimeSinceStartup;
        }
    }
}
public static class RendererExtensions
{
    static readonly Plane[] planeBuffer = new Plane[6];
    public static bool IsVisibleFrom(this Renderer renderer, Camera camera) { GeometryUtility.CalculateFrustumPlanes(camera, planeBuffer); return GeometryUtility.TestPlanesAABB(planeBuffer, renderer.bounds); }
}
namespace ParadoxNotion.Services { public class MonoManager : MonoBehaviour { public event Action onGUI; private void OnGUI() { if (onGUI != null) onGUI(); } } }
namespace Gameplay.GameControllers.Effects.Player.Flash
{
    public class DamagedFlash : MonoBehaviour
    {
        private enum FLASHSTATE { OFF, UP, DOWN }
        public Color color; public float startAlpha; private FLASHSTATE state; int left;
        private void Start() { color.a = startAlpha; }
        public void TookDamage() { state = FLASHSTATE.UP; left = 3; }
        private void Update()
        {
            if (state == FLASHSTATE.UP) { color.a = 1f; if (--left == 0) { state = FLASHSTATE.DOWN; left = 3; } }
            else if (state == FLASHSTATE.DOWN) { color.a = left / 3f; if (--left < 0) { color.a = 0f; state = FLASHSTATE.OFF; } }
        }
        private void OnGUI() { if (color.a > 0f) FrameDriver.Drawn += "flash" + color.a.ToString("0.0") + " "; }
    }
}
namespace UnityEngine.UI
{
    public class ScrollRect : MonoBehaviour
    {
        public bool m_Dragging; public Vector2 m_Velocity; public int Lates;
        protected virtual void OnEnable() { Lates = 0; }
        protected virtual void LateUpdate() { Lates++; if (m_Velocity.x > 0f) m_Velocity.x -= 1f; }
    }
}
public class Empty : MonoBehaviour { private void Update() { } private void LateUpdate() { } }
public class Busy : MonoBehaviour { public int N; protected void Update() { N++; } }
public class HidesBusy : Busy { private new void Update() { } }
public class Called : MonoBehaviour { public void Update() { } public void Again() { Update(); } }
public class NotAScript { private void Update() { } }

public static class FrameDriver
{
    public static string Drawn = "";
    static bool Has(object o, string m) { for (var t = o.GetType(); t != null && t != typeof(MonoBehaviour); t = t.BaseType) if (t.GetMethod(m, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly) != null) return true; return false; }
    // each frame: Update, then OnGUI of every enabled script that has one (counted: a frame with any pays the GUI pass)
    public static string Gui()
    {
        var go = new GameObject(); var fl = go.AddComponent<Gameplay.GameControllers.Effects.Player.Flash.DamagedFlash>(); var f2 = go.AddComponent<Gameplay.GameControllers.Effects.Player.Flash.DamagedFlash>(); f2.startAlpha = 0.5f;
        var core = go.AddComponent<Framework.Managers.Core>(); var mm = go.AddComponent<ParadoxNotion.Services.MonoManager>(); var early = go.AddComponent<Gameplay.GameControllers.Effects.Player.Flash.DamagedFlash>();
        early.TookDamage(); foreach (var x in new[] { fl, f2, early }) Call(x, "Start");
        var log = ""; int calls = 0; Action a = () => Drawn += "sub1 ", b = () => Drawn += "sub2 ";
        for (int f = 0; f < 60; f++)
        {
            if (f == 5) f2.color.a = 0f;
            if (f == 10 || f == 12) fl.TookDamage();
            if (f == 30) core.SetDebug("B", true); if (f == 32) core.SetDebug("A", true); if (f == 34) core.SetDebug("B", false); if (f == 36) core.SetDebug("A", false); if (f == 37) core.SetDebug("A", true); if (f == 38) core.SetDebug("A", false);
            if (f == 40) mm.onGUI += a; if (f == 42) mm.onGUI += b; if (f == 44) mm.onGUI -= a; if (f == 46) mm.onGUI -= b;
            Drawn = "";
            foreach (var c in go.Components.OfType<Behaviour>().Where(c => c.enabled).ToList()) if (Has(c, "Update")) Call(c, "Update");
            foreach (var c in go.Components.OfType<Behaviour>().Where(c => c.enabled).ToList()) if (Has(c, "OnGUI")) { calls++; Call(c, "OnGUI"); }
            log += f + ": " + string.Join(" ", Drawn.Split(' ').OrderBy(x => x)) + "\n";
        }
        return log + "calls " + calls;
    }
    public static string Planes()
    {
        var t = Enumerable.Range(0, 10).Select(i => new Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrapAudio { spriteRenderer = new Renderer { bounds = new Bounds { at = i - 2 } } }).ToList(); var s = "";
        void All() { foreach (var x in t) { try { s += x.IsTrapVisible() ? 1 : 0; } catch (ArgumentNullException) { s += "!"; } } s += "\n"; }
        Time.Frame = 0; All(); Camera.All.Add(new Camera()); for (Time.Frame = 1; Time.Frame < 20; Time.Frame++) All();
        return s + "calcs " + GeometryUtility.Calcs;
    }
    public static string Hits()
    {
        var c = new CreativeSpore.SmartColliders.SmartRectCollider2D(); var s = "";
        foreach (int n in new[] { 0, 1, 2, 3, 0, 31, 1, 32, 33, 40, 2 }) { Physics2D.Count = n; s += c._GetClosestHitInfo2D(default(Vector2), default(Vector2), 1f, 1) + "\n"; }
        return s + "queries " + Physics2D.Queries;
    }
    // LateUpdates in 80 frames: shown, hidden, hidden but moving until it rests, dragged, a hidden parent behind a group that ignores it, enabled again
    public static string Scroll()
    {
        int Run(Action<UnityEngine.UI.ScrollRect> set, params CanvasGroup[] p)
        {
            var r = new UnityEngine.UI.ScrollRect { Parents = p }; Call(r, "OnEnable"); set(r);
            for (Time.Frame = 1; Time.Frame <= 80; Time.Frame++) Call(r, "LateUpdate");
            return r.Lates;
        }
        CanvasGroup G(float a, bool ign = false) => new CanvasGroup { alpha = a, ignoreParentGroups = ign };
        return string.Join(" ", Run(r => { }), Run(r => { }, G(1), G(1)), Run(r => { }, G(1), G(0)), Run(r => r.m_Velocity.x = 16f, G(0)), Run(r => r.m_Dragging = true, G(0)), Run(r => { }, G(1, true), G(0)), Run(r => { }, G(0, true)));
    }
    static object Call(object o, string m, params object[] a)
    {
        for (var t = o.GetType(); t != null; t = t.BaseType)
            if (t.GetMethod(m, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly) is MethodInfo x) return x.Invoke(o, a);
        throw new MissingMethodException(m);
    }
    // a trap in view, one that never is, one that comes into view: hidden, shown, played, disabled and enabled again; what the game can tell of each frame
    public static string Traps()
    {
        var log = new List<string>(); var traps = new List<(Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrap t, Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrapAudio a, Animator n)>();
        for (int i = 0; i < 3; i++)
        {
            int k = i; bool on = false;
            var an = new Animator { Visible = i == 0 }; an.Event = e => { if (e == "on" || e == "off") { if (on != (e == "on")) log.Add($"{Time.Frame} trap {k} collider {e}"); on = e == "on"; } else log.Add($"{Time.Frame} trap {k} {e}"); };
            var t = new Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrap { Animator = an };
            traps.Add((t, new Gameplay.GameControllers.Environment.Traps.FireTrap.ElmFireTrapAudio { elmFireTrap = t }, an));
        }
        for (Time.Frame = 1; Time.Frame < 400; Time.Frame++)
        {
            int f = Time.Frame;
            foreach (var (t, a, n) in traps) Call(a, "Update");
            foreach (var (t, a, n) in traps)
            {
                if (f == 60 || f == 200 || f == 203) t.Animator.SetTrigger("HIDE");
                if (f == 100 || f == 206) t.Animator.SetTrigger("SHOW");
                if (f == 150) t.Animator.Play("Hidden");
                if (f == 170) t.Animator.SetTrigger("SHOW");
                if (f == 250) t.Animator.SetTrigger("HIDE");
                if (f == 300) { Call(a, "OnDisable"); n.Restart(); }   // the object switched off and on: the state machine starts over
            }
            if (f == 120) traps[2].n.Visible = true;
            foreach (var (t, a, n) in traps) n.Tick();
        }
        return string.Join("\n", log) + "\nruns " + Animator.Runs;
    }
    public static string Flames()
    {
        var core = new Framework.Managers.Core(); Call(core, "Awake");
        Animator A(string c) => new Animator { name = c, runtimeAnimatorController = c == null ? null : new RuntimeAnimatorController { name = c } };
        var all = new[] { A("ship-flame-2"), A("Player"), A(null), A("lamp17"), A("PlatformGears") };
        SceneManager.Load(new Scene { Roots = new[] { new GameObject { Components = { all[0], all[1] } }, new GameObject(), new GameObject { Components = { all[2], all[3], all[4] } } } });
        return core.Awoken + " " + string.Join(" ", all.Select(a => (int)a.cullingMode));
    }
    public static string Main()
    {
        var a = new Camera { name = "a" }; var b = new Camera { name = "b", enabled = false }; Camera.All.AddRange(new[] { a, b }); var s = "";
        string Get() { Camera c = Camera.main; Camera d = Camera.main; return (c == null ? "none" : c.name) + (c == d ? " " : "? "); }
        Time.Frame = 1; s += Get() + Get(); Time.Frame = 2; s += Get(); a.enabled = false; s += Get(); b.enabled = true; s += Get();
        Time.Frame = 3; s += Get(); b.destroyed = true; s += Get() + Get(); a.enabled = true; s += Get();
        return s + "\nsearches " + Camera.Searches;
    }
    public static string Inputs()
    {
        var n = Enumerable.Range(0, 5).Select(_ => new Gameplay.GameControllers.Enemies.Framework.IA.NPCInputs()).ToList(); var s = "";
        for (Time.Frame = 0; Time.Frame < 6; Time.Frame++) foreach (var x in n) { Call(x, "Update"); s += x.Seen + "\n"; }
        return s + "asked " + Input.Asked;
    }
    public static string Smart()
    {
        var s = ""; var r = new System.Random(5); var c = new CreativeSpore.SmartColliders.SmartRectCollider2D();
        for (int f = 0; f < 200; f++)
        {
            var p = new Vector3(r.Next(4) * 0.4f, 0, 0); c.transform.position = p;
            c.m_prevPos = r.Next(3) > 0 ? p : new Vector3(p.x, 1.3f, r.Next(2)); c.m_fixPositionBeforeRender = r.Next(4) > 0; c.PixelSnapEnabled = f > 150;
            if (f % 17 == 0) { Call(c, "_OnPostRender", (object)null); s += c.transform.position; }
            for (int k = 0; k < 2; k++) { Call(c, "_OnPreCull", (object)null); s += c.transform.position; if (f % 13 == 0) Call(c, "_OnPreCull", (object)null); Call(c, "_OnPostRender", (object)null); s += c.transform.position; }
            s += "\n";
        }
        return s + "sets " + Transform.Sets;
    }
    // frames of 20, 10, 20, 10 ... ms of work: ms a frame over the run, and over one long frame followed by short ones
    public static string Pace()
    {
        var l = new Framework.FrameworkCore.FpsLimiter(); var w = System.Diagnostics.Stopwatch.StartNew();
        void Busy(double ms) { var e = w.Elapsed.TotalMilliseconds + ms; while (w.Elapsed.TotalMilliseconds < e) { } Call(l, "ForceDeltaTimeDelay"); }
        Busy(1); double a = w.Elapsed.TotalMilliseconds; for (int i = 0; i < 30; i++) { Busy(20); Busy(10); }
        double b = w.Elapsed.TotalMilliseconds; Busy(200); double c = w.Elapsed.TotalMilliseconds; for (int i = 0; i < 30; i++) Busy(1);
        double d = w.Elapsed.TotalMilliseconds;
        return $"{(b - a) / 60:0.0} {(d - c) / 30:0.0}";
    }
}
