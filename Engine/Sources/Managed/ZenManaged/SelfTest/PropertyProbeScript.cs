using System.Numerics;

namespace ZenManaged.SelfTest;

public enum ProbeMode
{
    Off = 0,
    Double = 2,
    Triple = 3,
}

public struct ProbeNested
{
    public float Bonus;
}

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: 全プロパティ型(Vector3/enum/List/ネスト struct/AssetRef)の
/// ZTBS 適用を検証する。適用結果を1つのチェックサムに畳んで transform.X に書く(C++ 側から観測可能)。
/// </summary>
public sealed class PropertyProbeScript : ZScript
{
    public Vector3 Offset;
    public ProbeMode Mode = ProbeMode.Off;
    public List<float> Weights = [];
    public ProbeNested Nested;
    [AssetType(AssetKind.Texture)] public AssetRef Texture;

    public override void OnUpdate(float deltaSeconds)
    {
        float sum = Offset.X + Offset.Y * 10.0f + Offset.Z * 100.0f + (int)Mode * 1000.0f + Nested.Bonus;
        foreach (float weight in Weights)
        {
            sum += weight;
        }
        if (Texture.IsValid)
        {
            sum += 0.5f;
        }
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(sum, 0.0f, 0.0f), rotation, scale); // 絶対値=1tickで確定
        }
    }
}
