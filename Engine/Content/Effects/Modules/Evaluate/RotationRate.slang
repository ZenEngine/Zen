// 一定の角速度(度/秒)で回して見せる。randomDirection なら粒ごとに回転の向きをばらつかせる。
[EffectModule("Zen.RotationRate")]
[Menu("Life/Rotation Rate")]
[Reads("Age")]
[Writes("SpriteRotation")]
struct RotationRate : IEvaluateModule
{
    [Param] float degreesPerSecond = 90.0;
    [Param] bool randomDirection = true;

    void evaluate(inout RotationRate_View p, EvaluateContext ctx)
    {
        const float sign = (randomDirection && ctx.random(0) < 0.5) ? -1.0 : 1.0;
        p.SpriteRotation += radians(degreesPerSecond) * p.Age * sign;
    }
};
