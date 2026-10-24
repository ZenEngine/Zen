// 画面に見えている不透明面(シーン深度)と衝突して跳ね返る。画面外や見えていない面とは衝突しない。
// CollisionCount は衝突した回数。hitChannel を結び付けると、hitMinSpeed(m/s)より速くぶつかったときにイベントを出す
// (位置 = 当たった面、法線 = 面の法線、速度 = 衝突前の速度、value = 当たった速さ)。
[EffectModule("Zen.CollideDepth")]
[Menu("Collision/Scene Depth")]
[ParticleAttribute("CollisionCount", "uint")]
[Writes("Position, Velocity, CollisionCount")]
struct CollideDepth : IUpdateModule
{
    [Param] float bounce = 0.3;
    [Param] float friction = 0.2;
    [Param] float thickness = 0.5;
    [Param] float radius = 0.02;
    [Param] EffectChannel hitChannel;
    [Param] float hitMinSpeed = 1.0;

    void update(inout CollideDepth_View p, UpdateContext ctx)
    {
        float3 surface;
        float3 normal;
        if (!ctx.scene.collideDepth(p.Position, thickness, surface, normal))
        {
            return;
        }
        const float vn = dot(p.Velocity, normal);
        if (vn < 0.0)
        {
            const float3 normalPart = normal * vn;
            const float3 tangentPart = p.Velocity - normalPart;
            if (-vn > hitMinSpeed)
            {
                EffectEvent e = (EffectEvent)0;
                e.position = surface;
                e.normal = normal;
                e.velocity = p.Velocity;
                e.color = float4(1.0, 1.0, 1.0, 1.0);
                e.value = -vn;
                ctx.emit(hitChannel, e);
            }
            p.Velocity = tangentPart * saturate(1.0 - friction) - normalPart * bounce;
            p.CollisionCount += 1u;
        }
        p.Position = surface + normal * radius;
    }
};
