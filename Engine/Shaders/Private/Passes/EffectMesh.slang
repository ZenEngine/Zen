// エフェクトの Mesh Renderer(Docs/Design/EffectSystem.md §3-2)。粒ごとにメッシュを 1 つ置く。
// Evaluate が詰めた表示 SoA(instance id = 詰めた順)を読み、メッシュの頂点(bindless 頂点 pull・indexed)を粒の位置・向き・
// 大きさで変換する。半透明パスで描く(スプライトと同じ premultiplied・depth read-only・cull Back)。
//   - VsEffectMesh: 頂点変換(共通。マテリアルの粒用 PS PsMaterialParticle とも組む = 署名は EffectParticleVsOut)
//   - PsEffectMesh: 組み込み(Renderer に Material が無いとき)= 粒の色 × 簡単な半球の陰影
// b0 / 署名 / 補助は ZnShaders.Effects.EffectSprite(スプライトと同じ push 定数 = マテリアルの PS が同じ欄を読む)。
import ZnShaders.Effects.EffectSprite;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.PerView;

[shader("vertex")]
EffectParticleVsOut VsEffectMesh(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return EffectMeshVertex(vertexId, instanceId);
}

[shader("pixel")]
float4 PsEffectMesh(EffectParticleVsOut input) : SV_Target
{
    // 組み込み: 粒の色(表示基準)に半球の陰影(上が明るい)を掛ける。ライティングを受ける粒は §8-1 で。
    const float3 n = normalize(input.normalWS);
    const float shade = 0.6 + 0.4 * saturate(n.y * 0.5 + 0.5);
    const float alpha = saturate(input.color.a) * EffectSoftFade(input);
    const float3 color = gLit != 0u ? EffectLitRadiance(input, n, input.color.rgb) : EffectDisplayToScene(input.color.rgb) * shade;
    return float4(color * alpha, alpha); // premultiplied
}
