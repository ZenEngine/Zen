using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用の組み込みスクリプト。毎 Update でエンティティを
/// +X へ Speed*dt だけ動かす(ゲームアセンブリ無しで attach/update/プロパティ適用を検証できる)。
/// </summary>
[Component]
public sealed class SelfTestScript : Component
{
    [ZnProperty] public float Speed = 1.0f;

    [Update]
    internal void Update(in TickContext context)
    {
        if (Entity.GetLocalTransform(out Vector3 position, out Quaternion rotation, out Vector3 scale))
        {
            position.X += Speed * context.DeltaSeconds;
            Entity.SetLocalTransform(position, rotation, scale);
        }
    }
}
