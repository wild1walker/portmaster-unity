// Stand-ins for what hk-getitem's target uses (written for the tests; no engine or PlayMaker code), in the firstpass
// stand-in so that the Assembly-CSharp stand-in calls them through references, as the game calls the engine's and
// PlayMaker's: Object.Instantiate (counted), GameObject.SetActive and activeSelf, Quaternion.identity, and
// PlayMaker's FsmStateAction (Awake, OnEnter, Finish), FsmGameObject and FsmObject.
namespace UnityEngine
{
    public partial class Object
    {
        public static int Instantiated;
        public static T Instantiate<T>(T original, Vector3 position, Quaternion rotation) where T : Object
        {
            Instantiated++;
            var copy = (T)System.Activator.CreateInstance(original.GetType());
            copy.name = original.name + "(Clone)";
            return copy;
        }
    }

    public partial class GameObject
    {
        public bool activeSelf { get; private set; } = true;
        public void SetActive(bool value) { activeSelf = value; }
    }

    public struct Quaternion
    {
        public float x, y, z, w;
        public static Quaternion identity => new Quaternion { w = 1f };
    }
}

namespace HutongGames.PlayMaker
{
    public abstract class FsmStateAction
    {
        public bool Finished;
        public virtual void Reset() { }
        public virtual void Awake() { }
        public virtual void OnEnter() { }
        public void Finish() { Finished = true; }
    }

    public class FsmGameObject
    {
        public UnityEngine.GameObject Value { get; set; }
    }

    public class FsmObject
    {
        public UnityEngine.Object Value { get; set; }
    }
}
