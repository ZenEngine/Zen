using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: World API(ZWorld.CreateEntity / Find / Entity.AddScript)の一巡を検証する。
/// 初回 OnUpdate で "spawned-by-script" を生成し、SelfTestScript を取り付け、Find で見つかったら
/// 自分の X=1 を立てる(C++ 側が spawn の存在と移動を別途検証する)。
/// </summary>
public sealed class WorldApiProbeScript : ZScript
{
    private bool _done;

    public override void OnUpdate(float deltaSeconds)
    {
        if (_done)
        {
            return;
        }
        _done = true;

        Entity spawned = ZWorld.CreateEntity("spawned-by-script");
        SelfTestScript? script = spawned.AddScript<SelfTestScript>();
        Entity found = ZWorld.Find("spawned-by-script");

        float marker = spawned.IsValid && script != null && found.Equals(spawned) ? 1.0f : -1.0f;
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(marker, 0.0f, 0.0f), rotation, scale);
        }
    }
}
