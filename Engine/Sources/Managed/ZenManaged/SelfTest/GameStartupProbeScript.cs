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

    public override async ZnTask OnSimulate(ComponentLifetime lifetime)
    {
        GameSession? session = GameSession.Current;
        if (session == null || session.State != GameSessionState.Ready)
        {
            Fail("simulate-before-ready");
            return;
        }
        World.CreateEntity("simulate-started");
        World.CreateEntity("rules:" + (session.Rules?.GetType().Name ?? "none"));
        if (session.Participants.Count != 1 || !session.Participants[0].HasBody)
        {
            Fail("not-prepared-at-ready");
        }

        await ZnTask.WaitUntil(static () => World.Find("switch-world").IsValid);
        Participant player = session.Participants[0];
        ExperienceDefinition experience = session.Experience!;
        session.EndWorld();
        if (player.HasBody)
        {
            Fail("possession-survived-world-end");
        }
        if (!await session.BeginWorldAsync(experience, null, "テスト"))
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
