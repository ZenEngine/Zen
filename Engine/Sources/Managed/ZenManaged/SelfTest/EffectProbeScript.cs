namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests / ScriptEffectTest)用: <see cref="Effect.Spawn"/> と <see cref="EffectComponent"/> の操作を境界越しに
/// 1 回ずつ実行する。1 フレーム目: Spawn(固定 Guid Low=0xEF, High=0x1)→ SetInput("Strength", 0.25) / SetInput("Tint", (1,2,3,4)) /
/// SetInput("Count", 16777217)(float では表せない整数)/ SetInput("Mask", 0xFFFFFFFFu)。
/// 2 フレーム目: Playing = false(止める)。結果は C++ 側が World で観測する。
/// </summary>
[Component]
public sealed class EffectProbeScript : Component
{
    public static readonly ResourceId<ResEffect> EffectRef = new() { Low = 0xEF, High = 0x1 };

    private int _frame;
    private EffectComponent? _spawned;

    [Update]
    internal void Update(in TickContext context)
    {
        _frame++;
        if (_frame == 1)
        {
            _spawned = Effect.Spawn(EffectRef, new System.Numerics.Vector3(1.0f, 2.0f, 3.0f));
            _spawned.SetInput("Strength", 0.25f);
            _spawned.SetInput("Tint", new System.Numerics.Vector4(1.0f, 2.0f, 3.0f, 4.0f));
            _spawned.SetInput("Count", 16777217);
            _spawned.SetInput("Mask", 0xFFFFFFFFu);
        }
        else if (_frame == 2 && _spawned != null)
        {
            _spawned.Playing = false;
        }
    }
}
