// エフェクトの Ribbon Renderer(Docs/Design/EffectSystem.md §3-2)。帯ごとに出生順で並べた粒(EffectRibbonSortMain)を
// 区間(隣り合う 2 粒)ごとの板でつなぐ。半透明パスで描く(スプライトと同じ premultiplied・depth read-only・cull None)。
//   - VsEffectRibbon: 区間 = instance、6 頂点の板(共通。マテリアルの粒用 PS PsMaterialParticle とも組む)
//   - PsEffectRibbon: 組み込み(Renderer に Material が無いとき)= 粒の色、縁に向かって薄く
// b0 / 署名 / 補助は ZnShaders.Effects.EffectSprite。
import ZnShaders.Effects.EffectSprite;

[shader("vertex")]
EffectParticleVsOut VsEffectRibbon(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return EffectRibbonVertex(vertexId, instanceId);
}

[shader("pixel")]
float4 PsEffectRibbon(EffectParticleVsOut input) : SV_Target
{
    const float across = saturate(1.0 - input.corner.y * input.corner.y); // 縁に向かって薄く
    const float alpha = saturate(input.color.a) * across * EffectSoftFade(input);
    const float3 color = gLit != 0u
        ? EffectLitRadiance(input, normalize(input.normalWS), input.color.rgb)
        : EffectDisplayToScene(input.color.rgb);
    return float4(color * alpha, alpha); // premultiplied
}
