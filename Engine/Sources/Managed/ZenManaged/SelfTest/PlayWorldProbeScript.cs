namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptHostTest の二世界 PIE)用: 複製 game world 上で World の直接操作が managed に届くかを、
/// マーカ Entity で C++ へ知らせる。
///  - 最初の Update で自分の Entity に <see cref="SelfTestScript"/> を AddScript し、結果を "addscript:ok" / "addscript:null" で残す
///  - World から外れたとき(Entity の破棄を含む)"removed-from-world" を残す
/// </summary>
[Component]
public sealed class PlayWorldProbeScript : Component
{
    private bool _added;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_added)
        {
            return;
        }
        _added = true;
        SelfTestScript added = Entity.AddComponent<SelfTestScript>();
        World.CreateEntity(added.IsValid ? "addscript:ok" : "addscript:null");
    }

    public override void OnRemovingFromWorld() => World.CreateEntity("removed-from-world");
}
