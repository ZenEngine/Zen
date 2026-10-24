using System.Numerics;

namespace ZenManaged;

/// <summary>Body を置く位置と向き(ワールド)。</summary>
public readonly record struct SpawnLocation(Vector3 Position, Quaternion Rotation)
{
    public SpawnLocation(Vector3 position) : this(position, Quaternion.Identity) { }
}

/// <summary>
/// Body 生成の要求(Docs/Design/GameFramework.md §4-1)。
/// 位置は <see cref="Location"/>(座標の明示)→ <see cref="StartPoint"/>(地点の明示)→ GameRules の選択の順。
/// どれも無ければ <see cref="SpawnStatus.NoStartPoint"/> で失敗する(原点へは置かない。原点に置くなら明示する)。
/// </summary>
public sealed record SpawnRequest(ResourceId<ResPrefab> Prefab)
{
    /// <summary>置く場所の明示指定。null = プレイヤー開始地点から選ぶ。</summary>
    public SpawnLocation? Location { get; init; }

    /// <summary>
    /// 開始地点の明示指定(PlayerStart の Entity)。GameRules の選択を通さずこの地点を検証して使い、使えなければ
    /// <see cref="SpawnStatus.InvalidStartPoint"/>(別の地点へ黙って変えない)。無効 = 指定なし。
    /// </summary>
    public Entity StartPoint { get; init; }

    /// <summary>出す理由(GameRules.ChoosePlayerStart の文脈に渡る)。</summary>
    public SpawnReason Reason { get; init; } = SpawnReason.Initial;

    /// <summary>生成した Body をその参加者に操作させるか。</summary>
    public bool Possess { get; init; } = true;
}

/// <summary>Body 生成の結果の種類。<see cref="Spawned"/> 以外は Body を残さない(生成後の失敗は破棄して返す)。</summary>
public enum SpawnStatus
{
    Spawned,
    SessionEnded,       // Play が停止した / 停止中(ロード待ちの間に止まった場合も)
    ParticipantRemoved, // 参加者が離脱済み・別セッションの参加者
    InvalidPrefab,      // Prefab の指定が無い
    LoadFailed,         // Prefab のロードに失敗した
    NoStartPoint,       // 位置の指定が無く、使えるプレイヤー開始地点も無い(GameRules が選ばなかった場合も)
    InvalidStartPoint,  // 明示した開始地点が有効な PlayerStart でない・今使えない
    SpawnFailed,        // Prefab の実体化に失敗した
    PossessFailed,      // 生成した Body を操作させられなかった(理由は SpawnResult.Possess)
}

/// <summary>Body 生成の結果。<see cref="Possess"/> は操作させようとした場合だけ値を持つ。</summary>
public readonly record struct SpawnResult(SpawnStatus Status, Entity Body, PossessResult? Possess = null)
{
    public bool Succeeded => Status == SpawnStatus.Spawned;

    internal static SpawnResult Fail(SpawnStatus status) => new(status, default);

    public override string ToString()
        => Status == SpawnStatus.PossessFailed ? $"{Status}({Possess})" : Status.ToString();
}
