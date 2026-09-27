// 空気抵抗(速度を指数的に減衰させる。drag の単位は 1/秒)。
[EffectModule("Zen.Drag")]
[Menu("Forces/Drag")]
[Writes("Velocity")]
struct Drag : IUpdateModule
{
    [Param] float drag = 1.0;

    void update(inout Drag_View p, UpdateContext ctx)
    {
        p.Velocity *= exp(-max(drag, 0.0) * ctx.deltaTime);
    }
};
