using System.Numerics;

namespace ZenManaged;

/// <summary>
/// 構成(Experience)の定義 = 「このプレイで何を組み合わせるか」(Docs/Design/GameFramework.md §2・§6)。ScriptData なので
/// エディタで資産として作り、レベル設定・プロジェクト設定・起動時の指定から参照される。組み立ての定義に留める
/// (実行状態やゲーム全体の設定の置き場にしない)。ゲームは派生してフィールドを足せる。
/// </summary>
public class ExperienceDefinition : ScriptData
{
    /// <summary>この World の GameRules(空 = プロジェクト設定の既定 → エンジン標準の <see cref="GameRules"/>)。</summary>
    [ZnProperty] public SubclassOf<GameRules> Rules;

    /// <summary>ローカル参加者に与える既定の Body(初回スポーン・自動リスポーンで使う)。</summary>
    [ZnProperty] public ResourceId<ResPrefab> DefaultBody;

    /// <summary>
    /// 初回の Body の方針(既定 = 必須)。必須で出せなければ(<see cref="DefaultBody"/> が空の場合も)起動失敗。
    /// Body なしで始めるモード(観戦から始める等)は <see cref="InitialBodyPolicy.None"/> にする。
    /// </summary>
    [ZnProperty] public InitialBodyPolicy InitialBody;

    /// <summary>作るローカル参加者の数(ローカルプレイヤー 0..N-1)。</summary>
    [ZnProperty] public int LocalParticipants = 1;

    /// <summary>Body が消えたら出し直す(既定 = しない。観戦・イベント中など Body が無い理由を問わず出すので、要るモードだけ有効にする)。</summary>
    [ZnProperty] public bool AutoRespawn;

    /// <summary>自動リスポーンまでの秒数(ゲーム時間)。</summary>
    [ZnProperty] public float RespawnDelaySeconds;
}

/// <summary>初回の Body の方針(<see cref="ExperienceDefinition.InitialBody"/>。Docs/Design/GameFramework.md §6)。</summary>
public enum InitialBodyPolicy
{
    /// <summary>必ず出す。出せなければ起動失敗(操作キャラクターが必須のゲーム)。</summary>
    Required,
    /// <summary>出してみる。失敗はエラーログだけで、Body なしのまま始める。</summary>
    Optional,
    /// <summary>出さない(Body なしで始める)。</summary>
    None,
}

/// <summary>参加者の開始の結果(<see cref="GameRules.OnParticipantReadyAsync"/>)。</summary>
public readonly struct ParticipantStart
{
    private ParticipantStart(ParticipantStartKind kind, string? failureReason)
    {
        Kind = kind;
        FailureReason = failureReason;
    }

    public ParticipantStartKind Kind { get; }

    /// <summary>失敗の理由(<see cref="ParticipantStartKind.Failed"/> のとき)。起動失敗の理由としてそのまま出る。</summary>
    public string? FailureReason { get; }

    public bool Succeeded => Kind != ParticipantStartKind.Failed;

    /// <summary>Body を出して操作させた。</summary>
    public static ParticipantStart Spawned => new(ParticipantStartKind.Spawned, null);

    /// <summary>Body なしで始める(観戦など。ルールの判断)。</summary>
    public static ParticipantStart WithoutBody => new(ParticipantStartKind.WithoutBody, null);

    /// <summary>始められない = 起動失敗(GameSession は Failed になり、ゲームは始まらない)。</summary>
    public static ParticipantStart Failed(string reason) => new(ParticipantStartKind.Failed, reason);

    public override string ToString() => Kind == ParticipantStartKind.Failed ? $"Failed({FailureReason})" : Kind.ToString();
}

public enum ParticipantStartKind
{
    Spawned,
    WithoutBody,
    Failed,
}

/// <summary>Body を出す理由。</summary>
public enum SpawnReason
{
    /// <summary>この World で最初に出す(Play 開始・World の切り替え後)。</summary>
    Initial,
    /// <summary>消えた後に出し直す。</summary>
    Respawn,
}

/// <summary>開始地点の候補 1 件(World の有効な PlayerStart)。</summary>
public readonly record struct PlayerStartCandidate(Entity Entity, Vector3 Position, Quaternion Rotation, int PlayerIndex)
{
    /// <summary>誰でも受け入れる地点か(PlayerStart の番号が -1)。</summary>
    public bool AcceptsAnyPlayer => PlayerIndex < 0;
}

/// <summary><see cref="GameRules.ChoosePlayerStart"/> の結果。</summary>
public readonly struct PlayerStartSelection
{
    private PlayerStartSelection(PlayerStartCandidate? start) => Start = start;

    public PlayerStartCandidate? Start { get; }
    public bool IsAvailable => Start.HasValue;

    public static PlayerStartSelection At(PlayerStartCandidate start) => new(start);
    public static PlayerStartSelection Unavailable => new(null);
}

/// <summary>
/// 開始地点を選ぶための文脈。候補は World の有効な PlayerStart のうち、参加者の番号と突き合わせたもの
/// (番号が一致する地点と、誰でも可の地点)。チームなどゲーム固有の条件は、地点の Entity にゲーム側のコンポーネントを
/// 付けて読む(エンジンの PlayerStart に詰め込まない)。
/// </summary>
public sealed class PlayerSpawnContext
{
    internal PlayerSpawnContext(GameRules rules, Participant participant, SpawnReason reason, IReadOnlyList<PlayerStartCandidate> starts)
    {
        Rules = rules;
        Participant = participant;
        Reason = reason;
        Starts = starts;
    }

    public GameRules Rules { get; }
    public Participant Participant { get; }
    public SpawnReason Reason { get; }
    public IReadOnlyList<PlayerStartCandidate> Starts { get; }

    /// <summary>その地点が今使えるか(<see cref="GameRules.CanSpawnAt"/>)。</summary>
    public bool CanSpawnAt(PlayerStartCandidate start) => Rules.CanSpawnAt(start, this);

    /// <summary>既定の選び方: 番号が一致する地点 → 誰でも可の地点、の順で <see cref="CanSpawnAt"/> を満たす最初のもの。</summary>
    public PlayerStartSelection ChooseDefault()
    {
        foreach (PlayerStartCandidate start in Starts)
        {
            if (!start.AcceptsAnyPlayer && CanSpawnAt(start))
            {
                return PlayerStartSelection.At(start);
            }
        }
        foreach (PlayerStartCandidate start in Starts)
        {
            if (start.AcceptsAnyPlayer && CanSpawnAt(start))
            {
                return PlayerStartSelection.At(start);
            }
        }
        return PlayerStartSelection.Unavailable;
    }
}

/// <summary>
/// モードの判断(Docs/Design/GameFramework.md §5)。GameSession が World ごとに 1 インスタンス作る(コンポーネントではない)。
/// 指定は <see cref="ExperienceDefinition.Rules"/> / プロジェクト設定の型参照。
/// 派生は public・非ネストで、既定コンストラクタを持つこと([SubclassRoot] の階層として登録される)。
///
/// <para>状態の置き場所(寿命で分ける): この World の進行・モードの状態(ラウンドのフェーズ・得点など)はこのクラスの
/// フィールドに持ってよい。World をまたいで持ち越すものは <see cref="GameSession.GetState{T}"/>、参加者ごとのものは
/// <see cref="Participant.GetState{T}"/>。</para>
///
/// <para>ホットリロード: 新しい型で作り直し、名前と型が一致するフィールドの値を引き継ぐ(値型・文字列。ゲームの型の列挙は数値で)。
/// ゲームの型のオブジェクトを指すフィールドは既定値に戻るので、<see cref="OnReloaded"/> で作り直す。World は続いている
/// (<see cref="OnStart"/> は呼ばない)。</para>
/// </summary>
[SubclassRoot]
public class GameRules
{
    public GameSession Session { get; internal set; } = null!;

    public ExperienceDefinition Experience { get; internal set; } = null!;

    /// <summary>
    /// この World の準備(非同期。例: 使う資産の先読み)。終わるまで参加者の用意・初回スポーン・通常のスクリプトは始まらない
    /// (起動の契約 §4)。例外は起動の失敗になる。Play 停止でキャンセルされる。
    /// </summary>
    protected internal virtual ZnTask OnPrepareAsync() => ZnTask.Completed;

    /// <summary>この World で始まった(準備の後、参加者の用意・初回スポーンの前)。</summary>
    protected internal virtual void OnStart()
    {
    }

    /// <summary>この World が終わる(操作権が外れる前)。</summary>
    protected internal virtual void OnEnd()
    {
    }

    /// <summary>開始地点を選ぶ(同期)。地点を明示した生成はここを通らない。</summary>
    public virtual PlayerStartSelection ChoosePlayerStart(PlayerSpawnContext context) => context.ChooseDefault();

    /// <summary>
    /// その地点が今使えるか(ルールの判断)。選んだ地点は生成の直前にもう一度確かめる。既定は常に使える。
    /// **空き空間は保証しない**: 地点に何かが重なっていても true になり得る(出現する Body の形状で重なりを調べる判定は
    /// 次の段階。GameFramework.md §11)。
    /// </summary>
    public virtual bool CanSpawnAt(PlayerStartCandidate start, PlayerSpawnContext context) => true;

    /// <summary>
    /// 参加者がこの World で用意できた。既定 = <see cref="ExperienceDefinition.InitialBody"/> に従う初回スポーン
    /// (GameFramework.md §6)。<see cref="ParticipantStart.Failed"/> を返すと起動失敗(ゲームは始まらない)。
    /// 準備完了はすべての参加者の開始を待つ。Play 停止・World の終了でキャンセルされる。
    /// </summary>
    protected internal virtual async ZnTask<ParticipantStart> OnParticipantReadyAsync(Participant participant)
    {
        InitialBodyPolicy policy = Experience.InitialBody;
        if (policy == InitialBodyPolicy.None)
        {
            return ParticipantStart.WithoutBody;
        }
        if (!Experience.DefaultBody.IsValid)
        {
            return policy == InitialBodyPolicy.Required
                ? ParticipantStart.Failed($"{participant.Name} の初回の Body が必須ですが、Experience の DefaultBody が空です"
                    + "(Body なしで始めるなら InitialBody = None)")
                : ParticipantStart.WithoutBody;
        }
        SpawnResult result = await Session.SpawnBodyAsync(participant,
            new SpawnRequest(Experience.DefaultBody) { Reason = SpawnReason.Initial });
        if (result.Succeeded)
        {
            return ParticipantStart.Spawned;
        }
        if (policy == InitialBodyPolicy.Required)
        {
            return ParticipantStart.Failed($"{participant.Name} の初回スポーンに失敗しました({result})");
        }
        Native.LogError($"GameRules: {participant.Name} の初回スポーンに失敗しました({result})。Body なしで始めます");
        return ParticipantStart.WithoutBody;
    }

    /// <summary>
    /// ホットリロードで作り直された(World は続いている。<see cref="OnStart"/> は呼ばない)。引き継げたフィールドは設定済み。
    /// 引き継げなかった状態(ゲームの型のオブジェクト)の再構築に使う。
    /// </summary>
    protected internal virtual void OnReloaded()
    {
    }

    /// <summary>
    /// 操作中の Body が消えた(操作権は外れた後)。既定 = <see cref="ExperienceDefinition.AutoRespawn"/> のときだけ、
    /// <see cref="ExperienceDefinition.RespawnDelaySeconds"/> 後に出し直す。
    /// </summary>
    protected internal virtual void OnBodyLost(Participant participant, Entity body)
    {
        if (Experience.AutoRespawn && Experience.DefaultBody.IsValid)
        {
            RespawnAsync(participant).Forget();
        }
    }

    private async ZnTask RespawnAsync(Participant participant)
    {
        if (Experience.RespawnDelaySeconds > 0.0f)
        {
            await ZnTask.Delay(Experience.RespawnDelaySeconds);
        }
        if (!participant.IsActive || participant.HasBody)
        {
            return; // 待っている間に離脱した・別の経路で Body を得た
        }
        SpawnResult result = await Session.SpawnBodyAsync(participant,
            new SpawnRequest(Experience.DefaultBody) { Reason = SpawnReason.Respawn });
        if (!result.Succeeded && participant.IsActive)
        {
            Native.LogError($"GameRules: {participant.Name} のリスポーンに失敗しました({result})");
        }
    }
}
