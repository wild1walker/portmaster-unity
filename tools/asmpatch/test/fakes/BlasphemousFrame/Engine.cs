// The engine types the frame-cut patches look for and call (written here, no Unity code): counts of what the patches save.
using System;
using System.Collections.Generic;
using System.Linq;

namespace UnityEngine
{
    public class Object
    {
        public string name { get; set; }
        public bool destroyed;
        public static bool operator ==(Object a, Object b)
        {
            bool an = (object)a == null || a.destroyed, bn = (object)b == null || b.destroyed;
            return an || bn ? an && bn : ReferenceEquals(a, b);
        }
        public static bool operator !=(Object a, Object b) => !(a == b);
        public static implicit operator bool(Object o) => !(o == null);
        public override bool Equals(object o) => o is Object x && this == x;
        public override int GetHashCode() => base.GetHashCode();
    }
    public class Component : Object
    {
        public GameObject gameObject { get; set; }
        public Transform transform { get; } = null;
        public Component[] Parents = new Component[0];
        public T[] GetComponentsInParent<T>(bool includeInactive) => Parents.OfType<T>().ToArray();
        public Component() { if (!(this is Transform)) transform = new Transform(); }
    }
    public class Behaviour : Component { public bool enabled { get; set; } = true; public bool isActiveAndEnabled => enabled; }
    public class MonoBehaviour : Behaviour { }
    public struct Vector3 { public float x, y, z; public Vector3(float a, float b, float c) { x = a; y = b; z = c; } public override string ToString() => $"({x},{y},{z})"; }
    public struct Vector2 { public float x, y; public Vector2(float a, float b) { x = a; y = b; } }
    public struct Color { public float r, g, b, a; }
    public struct Bounds { public float at; }
    public struct Plane { public float d; }
    public class Renderer : Component { public Bounds bounds { get; set; } }
    public class CanvasGroup : Behaviour { public float alpha { get; set; } = 1f; public bool ignoreParentGroups { get; set; } }
    public static class GeometryUtility
    {
        public static int Calcs;
        public static void CalculateFrustumPlanes(Camera c, Plane[] p) { if (c == null) throw new ArgumentNullException("camera"); Calcs++; p[0].d = Time.Frame % 7; }
        public static bool TestPlanesAABB(Plane[] p, Bounds b) => b.at < p[0].d;
    }
    public class Collider2D : Behaviour { }
    public struct RaycastHit2D { public int id; public Vector2 point { get; set; } public Vector2 normal { get; set; } public Vector2 centroid { get; set; } public float distance { get; set; } public float fraction { get; set; } public Collider2D collider => null; }
    public static class Physics2D
    {
        public static int Queries; public static int Count;
        public static RaycastHit2D[] RaycastAll(Vector2 o, Vector2 d, float l, int m) { Queries++; return Enumerable.Range(0, Count).Select(i => new RaycastHit2D { id = i + 1 }).ToArray(); }
        public static int RaycastNonAlloc(Vector2 o, Vector2 d, RaycastHit2D[] r, float l, int m) { Queries++; int n = Math.Min(Count, r.Length); for (int i = 0; i < n; i++) r[i] = new RaycastHit2D { id = i + 1 }; return n; }
    }
    public class Transform : Component { public static int Sets; Vector3 p; public Vector3 position { get => p; set { Sets++; p = value; } } }
    public static class Time { public static int Frame; public static int frameCount => Frame; public static float realtimeSinceStartup => 0; }
    public class Camera : Behaviour
    {
        public static List<Camera> All = new List<Camera>(); public static int Searches;
        public static Camera main { get { Searches++; return All.FirstOrDefault(c => !c.destroyed && c.enabled); } }
    }
    public static class Input
    {
        public static int Asked;
        public static bool GetButtonDown(string n) { Asked++; return (Time.Frame + n.Length) % 3 == 0; }
        public static float GetAxisRaw(string n) { Asked++; return Time.Frame % 3 - 1; }
        public static float GetAxis(string n) { Asked++; return Time.Frame * 0.1f; }
    }
    public enum AnimatorCullingMode { AlwaysAnimate, CullUpdateTransforms, CullCompletely }
    public struct AnimatorStateInfo { public string State; public bool IsName(string n) => State == n; }
    public class RuntimeAnimatorController : Object { }
    // the fire trap's controller: Burning -HIDE-> Out (3 frames) -> Hidden -SHOW-> In (3 frames) -> Burning; culled out of view with CullCompletely
    public class Animator : Behaviour
    {
        public static int Runs;
        public AnimatorCullingMode cullingMode { get; set; }
        public RuntimeAnimatorController runtimeAnimatorController { get; set; }
        public bool Visible; public string State = "Burning"; int left; readonly HashSet<string> trig = new HashSet<string>();
        public Action<string> Event;
        public void SetTrigger(string t) => trig.Add(t);
        public void ResetTrigger(string t) => trig.Remove(t);
        public void Play(string s) { State = s; left = 0; }
        public bool IsInTransition(int layer) => false;
        public AnimatorStateInfo GetCurrentAnimatorStateInfo(int layer) => new AnimatorStateInfo { State = State };
        public void Restart() { State = "Burning"; left = 0; trig.Clear(); }
        public void Tick()
        {
            if (cullingMode == AnimatorCullingMode.CullCompletely && !Visible) return;
            Runs++;
            if (State == "Burning") { Event("on"); if (trig.Remove("HIDE")) { State = "Out"; left = 3; Event("PlayOut"); } }
            else if (State == "Hidden") { Event("off"); if (trig.Remove("SHOW")) { State = "In"; left = 3; Event("PlayIn"); } }
            else if (--left == 0) { if (State == "Out") { Event("off"); State = "Hidden"; } else { Event("on"); State = "Burning"; } }
        }
    }
    public class GameObject : Object
    {
        public List<Component> Components = new List<Component>();
        public T AddComponent<T>() where T : Component, new() { var c = new T { gameObject = this }; Components.Add(c); return c; }
        public T GetComponent<T>() { foreach (object c in Components) if (c is T t) return t; return default(T); }
        public T[] GetComponentsInChildren<T>(bool includeInactive) => Components.OfType<T>().ToArray();
    }
    public static class Debug { public static int Lines; public static void DrawLine(Vector3 a, Vector3 b) => Lines++; public static void DrawRay(Vector3 a, Vector3 b) => Lines++; public static void Log(object o) { } }
    public static class SendMouseEvents { public static int Sent; static void DoSendMouseEvents(int skip) => Sent++; }
}
namespace UnityEngine.Events { public delegate void UnityAction<A, B>(A a, B b); }
namespace UnityEngine.SceneManagement
{
    public enum LoadSceneMode { Single, Additive }
    public struct Scene { public GameObject[] Roots; public GameObject[] GetRootGameObjects() => Roots; }
    public static class SceneManager
    {
        static Events.UnityAction<Scene, LoadSceneMode> loaded;
        public static event Events.UnityAction<Scene, LoadSceneMode> sceneLoaded { add { loaded += value; } remove { loaded -= value; } }
        public static void Load(Scene s) => loaded?.Invoke(s, LoadSceneMode.Additive);
    }
}
