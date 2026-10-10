// 半透明メッシュの forward ピクセル段(lit。LitTranslucency.md / TranslucencyPass.md)。マテリアル cook が Translucent / Additive の
// マテリアルごとに PsMaterialForward として焼く(MaterialBake.ComposeForwardShaderSource)。不透明と同じ式で照らす
// (ForwardSurfaceRadiance)。出力は premultiplied(rgb × opacity・Additive は a = 0)。Unlit は emissive だけ。
module "ZnShaders.Shading.ForwardTranslucent";
__exported import ZnShaders.Shading.Material;
import ZnShaders.Scene.ZenMaterial;               // gLinearClamp(s2。単一宣言)
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.TranslucentPassConstants; // gTranslucentPass(b2)= 照明資源のネスト
import ZnShaders.Shading.ForwardLighting;
import ZnShaders.Shading.SpecularAa; // FilterRoughnessGeometric(G-Buffer と同じ幾何スペキュラ AA)

/**
* isFrontFace = SV_IsFrontFace。TwoSided(push の gMaterialFlags bit0)の裏面は **evalSurface の前に** ctx.normalWS を反転する
* (G-Buffer の MeshMaterialPixelStage と同じ規約 = 法線マップの接線空間も同じ向きになる)。
*/
public float4 MeshMaterialForwardLitPixelStage<M : IMaterial>(MeshVsOut input, bool isFrontFace, bool additive)
{
    const M.ParameterType params = LoadMeshMaterialParams<M>();
    const SurfaceContext ctx = MeshSurfaceContext(input, isFrontFace);

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);
    const float opacity = saturate(surface.alpha);
    if (material.isUnlit())
    {
        // Unlit: ライトを読まない(色 = Emissive ピン)。
        return float4(max(surface.emissive, 0.0) * opacity, additive ? 0.0 : opacity);
    }

    ForwardSurface s;
    s.worldPos = input.positionWS;
    s.normal = normalize(surface.normalWS);
    s.viewDir = ctx.viewDirWS;
    // 値域は G-Buffer と揃える(遅延は UNORM への書き込みで [0,1] に収まる。グラフの演算が範囲外を出しても同じ見た目にする)。
    s.baseColor = saturate(surface.baseColor);
    s.metallic = saturate(surface.metallic);
    // 幾何スペキュラ AA(G-Buffer と同じ: 補間頂点法線の画面微分で粗さを広げる。マテリアルが opt-in したときだけ)。
    s.roughness = saturate(FilterRoughnessGeometric(surface.roughness, ddx(ctx.normalWS), ddy(ctx.normalWS),
        material.usesSpecularAntiAliasing() ? MeshSpecularAaStrength() : 0.0));
    s.ambientOcclusion = material.evalAmbientOcclusion(ctx, params);
    const float3 radiance = ForwardSurfaceRadiance(gTranslucentPass.lighting, gLinearClamp, s, input.position.z, input.position.xy);
    const float3 color = (radiance + max(surface.emissive, 0.0)) * opacity; // emissive の負値は G-Buffer と同じく 0 // premultiplied 契約(鏡面も被覆率で減衰 = glTF の alpha)
    return float4(color, additive ? 0.0 : opacity);
}
