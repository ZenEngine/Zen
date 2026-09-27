// イベントの法線のまわりの円錐へ打ち出す(FromChannel で生まれた粒。衝突の火花など)。
// inherit でイベントの速度の一部を足す。イベント以外で生まれた粒は +Y を軸にする。
[EffectModule("Zen.EventVelocity")]
[Menu("Init/Velocity/From Event")]
[Writes("Velocity, InitialVelocity")]
struct EventVelocity : IInitModule
{
    [Param] float speed = 2.0;
    [Param] float angle = 60.0;
    [Param] float inherit = 0.0;

    void init(inout EventVelocity_View p, InitContext ctx)
    {
        const float3 axis = ctx.fromEvent && dot(ctx.sourceEvent.normal, ctx.sourceEvent.normal) > 1e-8
            ? normalize(ctx.sourceEvent.normal) : float3(0.0, 1.0, 0.0);
        float3 v = EffectSampleCone(ctx.random2(0), axis, angle) * speed;
        if (ctx.fromEvent)
        {
            v += ctx.sourceEvent.velocity * inherit;
        }
        p.Velocity = v;
        p.InitialVelocity = v;
    }
};
