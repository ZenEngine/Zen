// 初期色(リニア RGBA)。
[EffectModule("Zen.InitialColor")]
[Menu("Init/Color")]
[Writes("Color")]
struct InitialColor : IInitModule
{
    [Param] [LinearColor] float4 color = float4(1.0, 1.0, 1.0, 1.0);

    void init(inout InitialColor_View p, InitContext ctx)
    {
        p.Color = color;
    }
};
