namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: <see cref="ObjectRefProbeScript"/> から**スクリプト型の参照**で指される相手。
/// 呼ばれたことを自分の transform.Y に書く(C++ 側から観測可能)。
/// </summary>
[Component]
public sealed class ObjectRefPartnerScript : Component
{
    public void MarkSeen()
    {
        if (Entity.GetLocalTransform(out _, out System.Numerics.Quaternion rotation, out System.Numerics.Vector3 scale))
        {
            Entity.SetLocalTransform(new System.Numerics.Vector3(0.0f, 42.0f, 0.0f), rotation, scale);
        }
    }
}
