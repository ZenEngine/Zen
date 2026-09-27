// 位置に応じた滑らかなランダム加速度(格子点ごとの乱数ベクトルを三線形補間する)。煙の揺らぎ向け。
[EffectModule("Zen.Turbulence")]
[Menu("Forces/Turbulence")]
[Reads("Position")]
[Writes("Velocity")]
struct Turbulence : IUpdateModule
{
    [Param] float strength = 1.0;
    [Param] float frequency = 1.0;
    [Param] float3 scroll = float3(0.0, 0.5, 0.0);

    static float3 latticeVector(int3 cell)
    {
        EffectRandom r;
        r.key = EffectHashCombine(EffectHashCombine(uint(cell.x), uint(cell.y)), uint(cell.z));
        return r.unitVector(0);
    }

    static float3 noise(float3 x)
    {
        const float3 f = frac(x);
        const int3 c = int3(floor(x));
        const float3 w = f * f * (3.0 - 2.0 * f);
        const float3 x00 = lerp(latticeVector(c + int3(0, 0, 0)), latticeVector(c + int3(1, 0, 0)), w.x);
        const float3 x10 = lerp(latticeVector(c + int3(0, 1, 0)), latticeVector(c + int3(1, 1, 0)), w.x);
        const float3 x01 = lerp(latticeVector(c + int3(0, 0, 1)), latticeVector(c + int3(1, 0, 1)), w.x);
        const float3 x11 = lerp(latticeVector(c + int3(0, 1, 1)), latticeVector(c + int3(1, 1, 1)), w.x);
        return lerp(lerp(x00, x10, w.y), lerp(x01, x11, w.y), w.z);
    }

    void update(inout Turbulence_View p, UpdateContext ctx)
    {
        const float3 x = p.Position * frequency - scroll * ctx.time;
        p.Velocity += noise(x) * strength * ctx.deltaTime;
    }
};
