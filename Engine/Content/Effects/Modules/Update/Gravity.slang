// 一定の加速度(既定 = 重力)。
[EffectModule("Zen.Gravity")]
[Menu("Forces/Gravity")]
[Writes("Velocity")]
struct Gravity : IUpdateModule
{
    [Param] float3 acceleration = float3(0.0, -9.8, 0.0);

    void update(inout Gravity_View p, UpdateContext ctx)
    {
        p.Velocity += acceleration * ctx.deltaTime;
    }
};
