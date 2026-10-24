namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests / ScriptEffectTest)用: <see cref="Effect"/> サービスを境界越しに 1 回ずつ実行する。
/// 1 フレーム目: Spawn(固定 Guid Low=0xEF, High=0x1)→ SetInput("Strength", 0.25) / SetInput("Tint", (1,2,3,4)) /
/// SetInput("Count", 16777217)(float では表せない整数)/ SetInput("Mask", 0xFFFFFFFFu)。
/// 2 フレーム目: Stop(CompleteAndFade)= Playing が false になる。結果は C++ 側が World で観測する。
/// </summary>
[Component]
public sealed class EffectProbeScript : Component
{
    public static readonly ResourceId<ResEffect> EffectRef = new() { Low = 0xEF, High = 0x1 };

    private int _frame;
    private Entity _spawned;

    [Update]
    internal void Update(in TickContext context)
    {
        _frame++;
        if (_frame == 1)
        {
            _spawned = Effect.Spawn(EffectRef, new System.Numerics.Vector3(1.0f, 2.0f, 3.0f));
            if (!_spawned.IsValid
                || !Effect.SetInput(_spawned, "Strength", 0.25f)
                || !Effect.SetInput(_spawned, "Tint", new System.Numerics.Vector4(1.0f, 2.0f, 3.0f, 4.0f))
                || !Effect.SetInput(_spawned, "Count", 16777217)
                || !Effect.SetInput(_spawned, "Mask", 0xFFFFFFFFu))
            {
                LogWarning("EffectProbe: Spawn / SetInput に失敗しました");
            }
            // EffectComponent の無い Entity への SetInput は false(自分自身 = スクリプトの Entity)。
            if (Effect.SetInput(Entity, "Strength", 1.0f))
            {
                LogWarning("EffectProbe: EffectComponent の無い Entity への SetInput が成功してしまった");
            }
        }
        else if (_frame == 2)
        {
            Effect.Stop(_spawned);
        }
    }
}
