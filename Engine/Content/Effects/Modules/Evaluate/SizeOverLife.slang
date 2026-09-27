// 年齢(0..1)に応じてサイズを掛ける。
[EffectModule("Zen.SizeOverLife")]
[Menu("Life/Size Over Life")]
[Reads("Age, Lifetime")]
[Writes("Size")]
struct SizeOverLife : IEvaluateModule
{
    [Param] FloatRamp scale;

    void evaluate(inout SizeOverLife_View p, EvaluateContext ctx)
    {
        p.Size *= scale.eval(p.Age / max(p.Lifetime, 1e-6));
    }
};
