// 初期サイズ(スプライトの幅・高さ。m)。
[EffectModule("Zen.InitialSize")]
[Menu("Init/Size")]
[Writes("Size")]
struct InitialSize : IInitModule
{
    [Param] float2 size = float2(0.1, 0.1);

    void init(inout InitialSize_View p, InitContext ctx)
    {
        p.Size = size;
    }
};
