// イベントの位置に置く(FromChannel で生まれた粒)。offset だけ法線方向へ浮かせる(面にめり込まないように)。
// イベント以外で生まれた粒は Effect 原点に置く。
[EffectModule("Zen.EventLocation")]
[Menu("Init/Location/Event")]
[Writes("Position")]
struct EventLocation : IInitModule
{
    [Param] float offset = 0.02;

    void init(inout EventLocation_View p, InitContext ctx)
    {
        p.Position = ctx.fromEvent
            ? ctx.sourceEvent.position + ctx.sourceEvent.normal * offset
            : ctx.transformPosition(float3(0.0, 0.0, 0.0));
    }
};
