// 寿命(秒)。範囲でばらつかせるときは、スタックで lifetime を「乱数範囲」にする。
[EffectModule("Zen.Lifetime")]
[Menu("Init/Lifetime")]
[Writes("Lifetime")]
struct Lifetime : IInitModule
{
    [Param] float lifetime = 1.0;

    void init(inout Lifetime_View p, InitContext ctx)
    {
        p.Lifetime = max(lifetime, 0.001);
    }
};
