using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: カーブ資産の hard 参照(無印の <see cref="ResCurveFloat"/> フィールド)と評価。
/// 毎フレーム <c>Curve</c> を 0.5 秒で評価して transform.X に書く(未ロード・未設定は -1)。
/// transform.Y = 有効な <c>Extra</c> 要素の数(配列の中の hard 参照がスキーマ・適用・収集を通ることの観測)。
/// </summary>
[Component]
public sealed class CurveProbeScript : Component
{
    [ZnProperty] public ResCurveFloat Curve;
    [ZnProperty] public List<ResCurveVector> Extra = [];

    [Update]
    internal void Update(in TickContext context)
    {
        float x = Curve.TryEvaluate(0.5f, out float value) ? value : -1.0f;
        int valid = 0;
        foreach (ResCurveVector extra in Extra)
        {
            if (extra.IsValid)
            {
                valid++;
            }
        }
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(x, valid, 0.0f), rotation, scale);
        }
    }
}
