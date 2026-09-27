// エフェクトのスプライト描画(Docs/Design/EffectSystem.md §3-2)。Evaluate が詰めた表示 SoA(instance id = 詰めた順)を読み、
// 6 頂点のビルボードに展開する。半透明パスで描く: premultiplied(One / InvSrcAlpha)、深度テストのみ(reverse-Z GreaterEqual)。
//   - VsEffectSprite: 頂点展開(共通。マテリアルの粒用 PS PsMaterialParticle とも組む)
//   - PsEffectSprite: 組み込みの丸いソフトスプライト(Look に Material が無いとき)
// b0 / 署名 / 補助は ZnShaders.Effects.EffectSprite。
import ZnShaders.Effects.EffectSprite;

[shader("vertex")]
EffectParticleVsOut VsEffectSprite(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return EffectSpriteVertex(vertexId, instanceId);
}

[shader("pixel")]
float4 PsEffectSprite(EffectParticleVsOut input) : SV_Target
{
    // 丸いソフトな形(中心 1 → 縁 0)。
    const float r2 = dot(input.corner, input.corner);
    const float mask = saturate(1.0 - r2);
    const float alpha = saturate(input.color.a) * mask * mask * EffectSoftFade(input);
    // Lit = 粒の色をアルベドとして照らす(シーンの放射輝度)。unlit = 表示基準(露出で割り戻す)。
    const float3 color = gLit != 0u
        ? EffectLitRadiance(input, EffectSpriteSphereNormal(input), input.color.rgb)
        : EffectDisplayToScene(input.color.rgb);
    return float4(color * alpha, alpha); // premultiplied
}
