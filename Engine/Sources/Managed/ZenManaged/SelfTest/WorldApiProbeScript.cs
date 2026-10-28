using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: World API(World.CreateEntity / Find / EnumerateEntities / Entity.AddComponent&lt;T&gt; / EnumerateComponents)
/// の一巡を検証する。初回 OnUpdate で "spawned-by-script" を生成し、SelfTestScript を取り付け、Find と列挙で見つかったら
/// 自分の X=1 を立てる(C++ 側が spawn の存在と移動を別途検証する)。
/// </summary>
[Component]
public sealed class WorldApiProbeScript : Component
{
    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;

        Entity spawned = World.CreateEntity("spawned-by-script");
        SelfTestScript script = spawned.AddComponent<SelfTestScript>();
        Entity found = World.Find("spawned-by-script");
        // 列挙: 作った Entity と自分の Entity が World の列挙に出て、付けたスクリプトが Entity の列挙に 1 個出る。
        bool enumerated = World.EnumerateEntities().Count(e => e.Equals(spawned) || e.Equals(Entity)) == 2
            && spawned.EnumerateComponents().OfType<SelfTestScript>().Count() == 1;

        float marker = spawned.IsValid && script.IsValid && found.Equals(spawned) && enumerated ? 1.0f : -1.0f;
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(marker, 0.0f, 0.0f), rotation, scale);
        }
    }
}
