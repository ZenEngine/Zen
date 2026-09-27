// 不透明度に掛ける(表示値だけ)。alpha を Input に結び付けると、ゲーム側から全体の濃さを毎フレーム変えられる。
[EffectModule("Zen.ScaleAlpha")]
[Menu("Life/Scale Alpha")]
[Writes("Color")]
struct ScaleAlpha : IEvaluateModule
{
    [Param] float alpha = 1.0;

    void evaluate(inout ScaleAlpha_View p, EvaluateContext ctx)
    {
        p.Color.a *= saturate(alpha);
    }
};
