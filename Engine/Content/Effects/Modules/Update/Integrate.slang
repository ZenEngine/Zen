// 速度で位置を進める。力のモジュール(Gravity / Drag など)より後に置く。
[EffectModule("Zen.Integrate")]
[Menu("Motion/Integrate")]
[Reads("Velocity")]
[Writes("Position")]
struct Integrate : IUpdateModule
{
    void update(inout Integrate_View p, UpdateContext ctx)
    {
        p.Position += p.Velocity * ctx.deltaTime;
    }
};
