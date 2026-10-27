using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests の ScriptOverlapEventTest)用: 重なりのイベント(OnOverlapBegin / OnOverlapEnd。interop v44)を
/// 実 CoreCLR 経由で一巡する。テスト側が床・受け手の箱 "trigger"(クエリ専用 + NotifyOverlaps)・キャラクター "char-player" を用意し、
/// 本スクリプトを trigger と char-player の**両方**に付け、キャラクターを箱へ歩かせる契約。
/// 結果ビットは自分の Entity ではなく報告用の Entity("overlap-report-trigger" / "overlap-report-character")の X へ書く
/// (自分の Transform を書くと Static のボディが動いてしまう)。
///   1   Begin が届いた
///   2   相手がキャラクター(OtherIsCharacter)
///   4   相手の個体が CharacterControllerComponent として引ける
///   8   自分が受け手側(ReceiverEntity == Entity)
///   16  Physics.OverlapEventsThisStep に 1 件
///   32  End の理由が Left
///   64  自分が相手側(OtherEntity == Entity)
///   128 End が届いた
///   256 Begin が Initial ではない
/// 報告の Y = Begin が届いた時点で完了していた FixedStep の回数(配りが FixedStep の前なら「届いた歩 - 1」)、Z = Begin の回数 × 10 + End の回数
/// (二重に配ると 11 にならない)。
/// </summary>
[Component]
public sealed class OverlapProbeScript : Component
{
    private int _flags;
    private int _steps;
    private int _stepsAtBegin = -1;
    private int _begins;
    private int _ends;

    [Update(UpdatePhase.FixedStep)]
    internal void Step(in TickContext context) => _steps++;

    public override void OnOverlapBegin(in OverlapEvent e)
    {
        _begins++;
        _stepsAtBegin = _steps;
        _flags |= 1;
        if (e.OtherIsCharacter)
        {
            _flags |= 2;
        }
        if (e.Other.Entity.GetComponent<CharacterControllerComponent>(e.Other.Serial) is not null)
        {
            _flags |= 4;
        }
        if (e.ReceiverEntity.Equals(Entity))
        {
            _flags |= 8;
        }
        else if (e.OtherEntity.Equals(Entity))
        {
            _flags |= 64;
        }
        if (Physics.OverlapEventsThisStep.Count == 1)
        {
            _flags |= 16;
        }
        if (!e.Initial)
        {
            _flags |= 256;
        }
        Report();
    }

    public override void OnOverlapEnd(in OverlapEvent e)
    {
        _ends++;
        _flags |= 128;
        if (e.EndReason == OverlapEndReason.Left)
        {
            _flags |= 32;
        }
        Report();
    }

    private void Report()
    {
        Entity reporter = World.Find(Entity.HasComponent<CharacterControllerComponent>() ? "overlap-report-character" : "overlap-report-trigger");
        if (reporter.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            reporter.SetLocalTransform(new Vector3(_flags, _stepsAtBegin, _begins * 10 + _ends), rotation, scale);
        }
    }
}
