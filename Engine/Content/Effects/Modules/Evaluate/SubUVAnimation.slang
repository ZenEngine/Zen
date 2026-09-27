// フリップブック(SubUV)のコマを年齢で進める。コマ数は Look の列 × 行に合わせる(frameCount)。
// cycles = 寿命の間に何周するか(1 = 一生で 1 回)。コマ番号の小数は捨てて描く(コマ間のブレンドは後続)。
[EffectModule("Zen.SubUVAnimation")]
[Menu("Display/SubUV Animation")]
[Reads("Age, Lifetime")]
[Writes("SubUVIndex")]
struct SubUVAnimation : IEvaluateModule
{
    [Param] float frameCount = 16.0;
    [Param] float cycles = 1.0;
    [Param] float startFrame = 0.0;

    void evaluate(inout SubUVAnimation_View p, EvaluateContext ctx)
    {
        const float life = p.Lifetime > 1e-6 ? saturate(p.Age / p.Lifetime) : 0.0;
        const float count = max(frameCount, 1.0);
        p.SubUVIndex = fmod(startFrame + life * max(cycles, 0.0) * count, count);
    }
};
