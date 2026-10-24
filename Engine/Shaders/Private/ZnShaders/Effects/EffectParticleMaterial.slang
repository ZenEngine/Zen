module "ZnShaders.Effects.EffectParticleMaterial";

// エフェクトの粒をマテリアルで描くピクセル段(Docs/Design/EffectSystem.md §3-2)。マテリアル cook が
// Translucent / Additive のマテリアルごとに `PsMaterialParticle` として焼き、ランタイムは
// Passes/EffectSprite の VsEffectSprite と組む(MaterialVertexPath::ParticleSprite)。
// 半透明メッシュの forward 段(MeshMaterialForwardPixelStage)と同じ契約: unlit(baseColor + emissive と opacity)・
// premultiplied・Additive は alpha 0。違いは b0(粒の push 定数)と、evalSurface の前に粒の色を詰めること
// (Particle Color ノード = GetParticleInfo())と、ソフトフェード。
__exported import ZnShaders.Effects.EffectSprite;
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Scene.PerView;

public float4 EffectParticleMaterialPixelStage<M : IMaterial>(EffectParticleVsOut input, bool additive)
{
    // 粒の色 → Particle Color ノードの値: unlit = 表示基準からシーンの値へ、粒ごと = 照明済みの色そのまま、画素ごと = 反射率のまま
    // (下でライティングを掛ける)。
    SetParticleColor(gLit == 0u ? float4(EffectDisplayToScene(input.color.rgb), input.color.a) : input.color);

    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - input.positionWS);
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;
    SetDefaultVertexAttributes(ctx); // 粒子は頂点カラー / UV1 を持たない(色は Particle Color ノード)
    SetNeutralObjectContext(ctx); // 粒子はオブジェクトを持たない(MaterialObjectContext.md §3.4)
    ctx.exposure = ResolveViewExposure(gViewParams);

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);

    const float opacity = saturate(surface.alpha) * EffectSoftFade(input);
    // 画素ごと: baseColor をアルベドとして照らす(スプライトは球の法線 = corner が 0 の Mesh / Ribbon は面の法線)。emissive はそのまま。
    const float3 base = gLit == 2u
        ? EffectLitRadiance(input, dot(input.corner, input.corner) > 0.0 ? EffectSpriteSphereNormal(input) : ctx.normalWS, surface.baseColor)
        : surface.baseColor;
    const float3 color = (base + surface.emissive) * opacity; // premultiplied 契約
    return float4(color, additive ? 0.0 : opacity);
}
