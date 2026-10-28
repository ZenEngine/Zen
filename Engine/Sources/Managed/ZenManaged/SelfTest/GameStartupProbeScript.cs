namespace ZenManaged.SelfTest;

/// <summary>
/// ScriptingTests / ScriptGameStartupTest 用の GameRules。準備(OnPrepareAsync)は C++ が置く "hold-startup" が消えるまで待つ
/// (起動の契約を観測する窓)。開始地点は「誰でも可」の地点を優先する(既定の選び方を上書きできることの確認)。
/// </summary>
public sealed class ProbeRules : GameRules
{
    protected internal override async ZnTask OnPrepareAsync()
    {
        await ZnTask.WaitUntil(static () => !World.Find("hold-startup").IsValid);
    }

    public override PlayerStartSelection ChoosePlayerStart(PlayerSpawnContext context)
    {
        foreach (PlayerStartCandidate start in context.Starts)
        {
            if (start.AcceptsAnyPlayer && context.CanSpawnAt(start))
            {
                return PlayerStartSelection.At(start);
            }
        }
        return PlayerStartSelection.Unavailable;
    }
}

/// <summary>
/// ヘッドレステスト用: GameSession の準備完了より前に OnSimulate / Update が動かないこと、準備完了の時点で参加者と初回の Body が
/// 揃っていることをマーカ Entity で C++ へ知らせる。"switch-world" が置かれたら World を切り替える(参加者は重複しない・
/// 操作権は外れる・新しい World で初回スポーン)。期待外れは "fail:理由"。
/// </summary>
[Component]
public sealed class GameStartupProbeScript : Component
{
    private bool _updated;

    public override async ZnTask OnSimulate(CancellationToken cancellationToken)
    {
        GameSession? session = GameSession.Current;
        if (session == null || session.State != GameSessionState.Ready)
        {
            Fail("simulate-before-ready");
            return;
        }
        World.CreateEntity("simulate-started");
        World.CreateEntity("rules:" + (session.Rules?.GetType().Name ?? "none"));
        if (session.Experience == null)
        {
            // 構成なし: 参加者も GameRules も作らない。
            if (session.Participants.Count != 0 || session.Rules != null)
            {
                Fail("participants-without-config");
            }
            World.CreateEntity("no-config");
            return;
        }
        if (session.Participants.Count != 1)
        {
            Fail("not-prepared-at-ready");
        }
        else
        {
            World.CreateEntity(session.Participants[0].HasBody ? "body:yes" : "body:no");
            if (session.Experience.InitialBody == InitialBodyPolicy.Required && !session.Participants[0].HasBody)
            {
                Fail("required-body-missing-at-ready");
            }
        }

        await ZnTask.WaitUntil(static () => World.Find("switch-world").IsValid);
        Participant player = session.Participants[0];
        ExperienceDefinition experience = session.Experience!;
        session.EndWorld();
        if (player.HasBody)
        {
            Fail("possession-survived-world-end");
        }
        // 切り替え後も ProbeRules = 準備が "hold-startup" を待つ(切り替え中の Pause 予約を観測する窓。PlayPause.md §5)。
        if (!await session.BeginWorldAsync(experience, "ZenManaged.SelfTest.ProbeRules", "テスト"))
        {
            Fail("begin-world");
            return;
        }
        if (session.Participants.Count != 1 || !ReferenceEquals(session.Participants[0], player))
        {
            Fail("participants-recreated");
        }
        if (!player.HasBody)
        {
            Fail("no-initial-spawn-after-switch");
        }
        World.CreateEntity("world-switched");
    }

    [Update]
    internal void Update(in TickContext context)
    {
        if (_updated)
        {
            return;
        }
        _updated = true;
        if (GameSession.Current?.State != GameSessionState.Ready)
        {
            Fail("update-before-ready");
        }
        World.CreateEntity("update-ran");
    }

    private static void Fail(string what)
    {
        Native.LogError($"GameStartupProbe: {what}");
        World.CreateEntity("fail:" + what);
    }
}

/// <summary>ホットリロードのフィールド引き継ぎ(GameRulesCarryOver)の確認用のルール。</summary>
public sealed class CarryOverRules : GameRules
{
    public enum Phase { Warmup, Playing, Finished }

    public int Round;
    public string Label = string.Empty;
    public Phase Current;
    public System.Numerics.Vector3 Anchor;
    public List<int>? Scores;            // 参照型のコレクション = 引き継がない
    private float _elapsed;
    public float Elapsed { get => _elapsed; set => _elapsed = value; }
    public int AutoProperty { get; set; }
}

/// <summary>
/// ヘッドレステスト用: GameRulesCarryOver の Capture → 新しいインスタンスへ Apply が、値型・文字列・列挙(数値経由)・自動プロパティの
/// 裏を引き継ぎ、参照型は引き継がないことを確かめる。結果は "carry-ok" / "fail:理由"。
/// </summary>
[Component]
public sealed class RulesCarryOverProbeScript : Component
{
    public override ZnTask OnSimulate(CancellationToken cancellationToken)
    {
        var before = new CarryOverRules
        {
            Round = 3,
            Label = "final",
            Current = CarryOverRules.Phase.Playing,
            Anchor = new System.Numerics.Vector3(1, 2, 3),
            Scores = new List<int> { 10 },
            Elapsed = 4.5f,
            AutoProperty = 7,
        };
        Dictionary<string, object?> captured = GameRulesCarryOver.Capture(before);
        var after = new CarryOverRules();
        GameRulesCarryOver.Apply(after, captured);
        string? problem =
            after.Round != 3 ? "round" :
            after.Label != "final" ? "label" :
            after.Current != CarryOverRules.Phase.Playing ? "enum" :
            after.Anchor != new System.Numerics.Vector3(1, 2, 3) ? "vector" :
            after.Scores != null ? "reference-carried" :
            after.Elapsed != 4.5f ? "private-field" :
            after.AutoProperty != 7 ? "auto-property" :
            null;
        World.CreateEntity(problem == null ? "carry-ok" : "fail:carry-" + problem);
        return ZnTask.Completed;
    }
}
