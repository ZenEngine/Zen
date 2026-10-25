using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests の TeleportSetsPositionAndVelocity)用: 1 回目の固定ステップで "char-player" を標準の歩行にする
/// (希望速度 (0, 0, 4) + ジャンプの予約)。2 回目で (5, 0.9, 0) へ瞬間移動させ、速度 (1, 0, 0) を同時に決める(標準の歩行から外れる)。
/// 32 回目に速度を渡さない Teleport で (−5, 0.9, 0) へ移す(止まる)。回数を自分の X へ書く(C++ が位置を照合する)。
/// テスト側が床 + CharacterControllerComponent 付き "char-player" を用意し、物理の前に FixedStep を結線しておく契約。
/// </summary>
[Component]
public sealed class CharacterTeleportProbeScript : Component
{
    /// <summary>何回目の固定ステップで速度を渡さない Teleport をするか(C++ 側と同じ値)。</summary>
    private const int StopStep = 32;

    private int _steps;

    [Update(UpdatePhase.FixedStep)]
    internal void Step(in TickContext context)
    {
        ++_steps;
        CharacterControllerComponent character = World.Find("char-player").GetComponent<CharacterControllerComponent>()!;
        if (_steps == 1)
        {
            character.SetMoveVelocity(new Vector3(0.0f, 0.0f, 4.0f));
            character.Jump(5.0f);
        }
        else if (_steps == 2)
        {
            character.Teleport(new Vector3(5.0f, 0.9f, 0.0f), new Vector3(1.0f, 0.0f, 0.0f));
        }
        else if (_steps == StopStep)
        {
            character.Teleport(new Vector3(-5.0f, 0.9f, 0.0f));
        }
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(_steps, 0.0f, 0.0f), rotation, scale);
        }
    }
}
