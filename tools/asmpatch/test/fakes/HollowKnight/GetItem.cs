// A stand-in for Hollow Knight's PlayMaker action CreateUIMsgGetItem, which hk-getitem patches (written for the
// tests; no game code): the "you got an item" message a pickup's FSM shows. Awake makes the message from its prefab
// ahead of time and keeps it hidden in storeObject; OnEnter shows that one, or makes it now where there is none.
using UnityEngine;

namespace HutongGames.PlayMaker.Actions
{
    public class CreateUIMsgGetItem : FsmStateAction
    {
        public FsmGameObject gameObject = new FsmGameObject();
        public FsmGameObject storeObject = new FsmGameObject();
        public FsmObject sprite = new FsmObject();

        public override void Awake()
        {
            GameObject value = gameObject.Value;
            if (value == null) return;
            GameObject made = Object.Instantiate(value, new Vector3(0f, 0f, 0f), Quaternion.identity);
            storeObject.Value = made;
            made.SetActive(false);
        }

        public override void OnEnter()
        {
            if (storeObject.Value != null)
            {
                storeObject.Value.SetActive(true);
            }
            else
            {
                GameObject value = gameObject.Value;
                if (value != null)
                    storeObject.Value = Object.Instantiate(value, new Vector3(0f, 0f, 0f), Quaternion.identity);
            }
            Finish();
        }
    }
}
