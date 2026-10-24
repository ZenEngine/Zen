// Effect 原点(+ offset)を中心とする球の内部、または表面に置く。
// 移動中の Effect でも、フレーム内の誕生時刻の位置に置く(ctx.transformPosition が補間済みの変換を使う)。
[EffectModule("Zen.SphereLocation")]
[Menu("Init/Location/Sphere")]
[Writes("Position")]
struct SphereLocation : IInitModule
{
    [Param] float radius = 0.1;
    [Param] bool surfaceOnly = false;
    [Param] float3 offset = float3(0.0, 0.0, 0.0);

    void init(inout SphereLocation_View p, InitContext ctx)
    {
        const float3 local = surfaceOnly ? ctx.randomUnitVector(0) : ctx.randomInsideUnitSphere(0);
        p.Position = ctx.transformPosition(offset + local * radius);
    }
};
