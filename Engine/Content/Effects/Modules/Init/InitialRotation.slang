// スプライトの初期回転(度)。ばらつかせるときは「乱数範囲」にする。
[EffectModule("Zen.InitialRotation")]
[Menu("Init/Rotation")]
[Writes("SpriteRotation")]
struct InitialRotation : IInitModule
{
    [Param] float degrees = 0.0;

    void init(inout InitialRotation_View p, InitContext ctx)
    {
        p.SpriteRotation = radians(degrees);
    }
};
