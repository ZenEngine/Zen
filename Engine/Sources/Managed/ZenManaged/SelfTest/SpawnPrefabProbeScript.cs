namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: <see cref="World.SpawnPrefab"/> を境界越しに 1 回実行する。
/// テスト側が同じ Guid で procedural ResPrefab を登録しておく契約(Low=0xFAB, High=0x1)。
/// スポーン結果はスクリプト内では検証せず、C++ 側が World のエンティティ木で観測する。
/// </summary>
[Component]
public sealed class SpawnPrefabProbeScript : Component
{
    public static readonly ResourceId<ResPrefab> PrefabRef = new() { Low = 0xFAB, High = 0x1 };

    private bool _spawned;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_spawned)
        {
            return;
        }
        _spawned = true;
        Entity spawned = World.SpawnPrefab(PrefabRef, parent: default,
            new System.Numerics.Vector3(5.0f, 6.0f, 7.0f),
            System.Numerics.Quaternion.Identity, System.Numerics.Vector3.One);
        if (!spawned.IsValid)
        {
            ZLog.Warning("SpawnPrefabProbe: spawn に失敗しました", this);
        }
    }
}
