using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用の組み込みスクリプト。毎 Update でエンティティを
/// +X へ Speed*dt だけ動かす(ゲームアセンブリ無しで attach/update/プロパティ適用を検証できる)。
/// </summary>
public sealed class SelfTestScript : ZScript
{
    [ZnProperty] public float Speed = 1.0f;

    public override void OnUpdate(float deltaSeconds)
    {
        if (Entity.GetLocalTransform(out Vector3 position, out Quaternion rotation, out Vector3 scale))
        {
            position.X += Speed * deltaSeconds;
            Entity.SetLocalTransform(position, rotation, scale);
        }
    }
}
