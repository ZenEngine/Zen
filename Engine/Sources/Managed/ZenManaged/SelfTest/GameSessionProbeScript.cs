using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests / ScriptGameSessionTest)用: GameFramework.md §8 の受け入れシナリオを
/// 実 CoreCLR で回す。どのフェーズを走らせるかは C++ が置くマーカ Entity("phase:N")で決め、検証点ごとに
/// "step:名前" を置いて C++ の確認(マーカの削除)を待つ。スクリプト内の期待外れは "fail:理由" を残す。
/// テスト側の契約: Entity "Walker"(Walk+Common, 子に CameraComponent)・"Vehicle"(Drive+Common, 子に
/// CameraComponent)とローカルプレイヤー 0 番の PlayerStart を置き、<see cref="BodyPrefab"/> の Guid で
/// Body prefab(Walk+Common)を登録しておく。1 番の PlayerStart は置かない(開始地点が無い場合の検証)。
/// </summary>
[Component]
public sealed class GameSessionProbeScript : Component
{
    public static readonly ResourceId<ResPrefab> BodyPrefab = new() { Low = 0xB0D1, High = 0x2 };

    private sealed class Score
    {
        public int Kills;
        public int Deaths;
    }

    public override async ZnTask OnSimulate(CancellationToken cancellationToken)
    {
        if (World.Find("phase:1").IsValid)
        {
            await RunPhase1();
        }
        else if (World.Find("phase:2").IsValid)
        {
            await RunPhase2();
        }
        else if (World.Find("phase:3").IsValid)
        {
            RunPhase3();
        }
    }

    // 徒歩→乗り物→徒歩、死亡→再生成(参加者の状態は残る)。
    private static async ZnTask RunPhase1()
    {
        GameSession? session = GameSession.Current;
        if (session == null)
        {
            Fail("session-null");
            return;
        }
        Participant player = session.AddParticipant("P0", 0);
        Participant ai = session.AddParticipant("AI");
        Entity walker = World.Find("Walker");
        Entity vehicle = World.Find("Vehicle");

        Expect(session.Possess(player, walker) == PossessResult.Possessed, "possess-walker");
        Expect(player.Body.Equals(walker), "body-is-walker");
        Expect(session.Possess(ai, walker) == PossessResult.BodyTaken, "body-taken");
        Expect(ReferenceEquals(session.FindController(walker), player), "find-controller");
        player.GetState<Score>().Kills = 3;
        await Step("step:walker");

        // 操作権とは別の入力(メニュー / Experience 用の口)を乗り物の Entity で確かめる: Drive が走行前から積まれ、
        // 積んでいる間はその Entity を Possess できず、降ろせば Walk だけに戻る。
        Expect(session.AttachInput(player, vehicle), "attach-input");
        Expect(session.AttachInput(player, vehicle), "attach-input-idempotent");
        Expect(!session.AttachInput(ai, vehicle), "attach-input-nonlocal");
        Expect(ReferenceEquals(session.FindInputAttacher(vehicle), player), "find-input-attacher");
        Expect(session.Possess(player, vehicle) == PossessResult.BodyTaken, "possess-attached-input");
        await Step("step:attached");
        Expect(session.DetachInput(player, vehicle), "detach-input");
        Expect(!session.DetachInput(player, vehicle), "detach-input-twice");
        await Step("step:detached");

        Expect(session.Possess(player, vehicle) == PossessResult.Possessed, "possess-vehicle");
        Expect(session.FindController(walker) == null, "walker-released");
        await Step("step:vehicle");

        Expect(session.Possess(player, walker) == PossessResult.Possessed, "possess-walker-again");
        await Step("step:walker-again");

        int lost = 0;
        session.BodyLost += (who, body) =>
        {
            if (ReferenceEquals(who, player) && body.Equals(walker))
            {
                lost++;
                who.GetState<Score>().Deaths++;
            }
        };
        walker.Destroy();
        await ZnTask.WaitUntil(() => !player.HasBody); // 同期点で破棄 → 次フレーム冒頭で検出
        Expect(lost == 1, "body-lost-event");
        Expect(session.Possess(player, walker) == PossessResult.InvalidBody, "possess-dead-body");

        // 開始地点の無い参加者(ローカル 1 番の地点は置いていない)は、原点へ置かずに失敗する。
        Participant noStart = session.AddParticipant("P1", 1);
        SpawnResult none = session.SpawnBody(noStart, new SpawnRequest(BodyPrefab));
        Expect(none.Status == SpawnStatus.NoStartPoint && !none.Body.IsValid && !noStart.HasBody, "no-start-point");
        // 場所を明示すれば地点が無くても置ける(操作させない)。
        SpawnResult placed = session.SpawnBody(noStart,
            new SpawnRequest(BodyPrefab) { Location = new SpawnLocation(new Vector3(7.0f, 0.0f, 0.0f)), Possess = false });
        Expect(placed.Succeeded && placed.Possess == null && !noStart.HasBody, "explicit-location");
        Expect(placed.Body.GetLocalTransform(out Vector3 placedAt, out _, out _) && placedAt.X == 7.0f, "explicit-location-position");
        placed.Body.Destroy();
        Expect(session.SpawnBody(player, new SpawnRequest(default)).Status == SpawnStatus.InvalidPrefab, "invalid-prefab");
        session.RemoveParticipant(noStart);
        Expect(session.SpawnBody(noStart, new SpawnRequest(BodyPrefab)).Status == SpawnStatus.ParticipantRemoved, "removed-participant");

        SpawnResult respawned = session.SpawnBody(player, new SpawnRequest(BodyPrefab));
        Expect(respawned.Succeeded && respawned.Possess == PossessResult.Possessed && player.Body.Equals(respawned.Body), "respawn");
        Score score = player.GetState<Score>();
        Expect(score.Kills == 3 && score.Deaths == 1, "score-kept-across-respawn");
        await Step("step:respawned");
        World.CreateEntity("done:1");
    }

    // Play 停止→再開で新しいセッション。ロード待ちの途中で停止しても続きは走らず、操作権は外れる。
    private static async ZnTask RunPhase2()
    {
        GameSession? session = GameSession.Current;
        if (session == null)
        {
            Fail("session-null-2");
            return;
        }
        Expect(session.Participants.Count == 0 && session.Experience == null, "fresh-session");
        Participant player = session.AddParticipant("P0", 0);
        Entity vehicle = World.Find("Vehicle");
        Expect(session.Possess(player, vehicle) == PossessResult.Possessed, "phase2-possess");
        World.CreateEntity("loading");
        try
        {
            await ZnTask.WaitUntil(static () => false); // ロード中(C++ が途中で Play を止める)
            Fail("continued-after-stop");
            session.SpawnBody(player, new SpawnRequest(BodyPrefab));
        }
        finally
        {
            // 停止の順序: IsActive=false → OnEndSimulation → キャンセル(ここ)→ スコープ解放。
            Expect(!session.IsActive, "finally-sees-ended");
            Expect(session.Possess(player, vehicle) == PossessResult.SessionEnded, "possess-after-stop");
            World.CreateEntity("finally-ran");
        }
    }

    private static void RunPhase3()
    {
        GameSession? session = GameSession.Current;
        Expect(session != null && session.Participants.Count == 0, "fresh-session-3");
        World.CreateEntity("done:3");
    }

    private static async ZnTask Step(string name)
    {
        World.CreateEntity(name);
        await ZnTask.WaitUntil(() => !World.Find(name).IsValid); // C++ が確認して消す
    }

    private static void Expect(bool condition, string what)
    {
        if (!condition)
        {
            Fail(what);
        }
    }

    private static void Fail(string what)
    {
        Native.LogError($"GameSessionProbe: {what}");
        World.CreateEntity("fail:" + what);
    }
}
