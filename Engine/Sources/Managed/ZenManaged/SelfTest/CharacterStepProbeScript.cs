using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests の FixedStepVelocityAppliesPerSubStep)用: 固定ステップごとに違う速度をキャラクターへ渡す。
/// k 回目(1..20)= (k, 0, 0)、21 回目以降 = (0, 3, 0)。回数を自分の X へ書く(C++ がステップの回数と移動量を照合する)。
/// テスト側が床 + CharacterControllerComponent 付き "char-player" を用意し、物理の前に FixedStep を結線しておく契約。
/// </summary>
[Component]
public sealed class CharacterStepProbeScript : Component
{
    private int _steps;

    [Update(UpdatePhase.FixedStep)]
    internal void Step(in TickContext context)
    {
        ++_steps;
        Entity player = World.Find("char-player");
        Vector3 velocity = _steps <= 20 ? new Vector3(_steps, 0.0f, 0.0f) : new Vector3(0.0f, 3.0f, 0.0f);
        _ = Character.SetVelocity(player, velocity);
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(_steps, 0.0f, 0.0f), rotation, scale);
        }
    }
}
