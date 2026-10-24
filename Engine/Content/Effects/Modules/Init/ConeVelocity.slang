// 円錐の中へ打ち出す。direction は Effect ローカルの軸、angle は半頂角(度)。
[EffectModule("Zen.ConeVelocity")]
[Menu("Init/Velocity/Cone")]
[Writes("Velocity, InitialVelocity")]
struct ConeVelocity : IInitModule
{
    [Param] float speed = 5.0;
    [Param] float angle = 20.0;
    [Param] float3 direction = float3(0.0, 1.0, 0.0);

    void init(inout ConeVelocity_View p, InitContext ctx)
    {
        const float3 axis = dot(direction, direction) > 1e-12 ? normalize(direction) : float3(0.0, 1.0, 0.0);
        const float3 local = EffectSampleCone(ctx.random2(0), axis, angle);
        const float3 v = ctx.transformDirection(local) * speed;
        p.Velocity = v;
        p.InitialVelocity = v;
    }
};
