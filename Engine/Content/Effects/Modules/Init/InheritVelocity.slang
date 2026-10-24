// Effect(発生源)の移動速度の一部を粒へ引き継ぐ。移動する物体の煙やトレイル向け。
[EffectModule("Zen.InheritVelocity")]
[Menu("Init/Velocity/Inherit")]
[Writes("Velocity")]
struct InheritVelocity : IInitModule
{
    [Param] float scale = 0.5;

    void init(inout InheritVelocity_View p, InitContext ctx)
    {
        p.Velocity += ctx.emitterVelocity * scale;
    }
};
