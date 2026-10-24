// 年齢(0..1)に応じて色を掛ける。表示値だけを変える(保存している Color は変わらない)。
[EffectModule("Zen.ColorOverLife")]
[Menu("Life/Color Over Life")]
[Reads("Age, Lifetime")]
[Writes("Color")]
struct ColorOverLife : IEvaluateModule
{
    [Param] ColorRamp color;

    void evaluate(inout ColorOverLife_View p, EvaluateContext ctx)
    {
        p.Color *= color.eval(p.Age / max(p.Lifetime, 1e-6));
    }
};
