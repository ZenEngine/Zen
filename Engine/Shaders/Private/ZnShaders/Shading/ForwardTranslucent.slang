// 半透明メッシュの forward ピクセル段(lit。TranslucencyPass.md)。マテリアル cook が Translucent / Additive のマテリアルごとに
// PsMaterialForward として焼く(MaterialBake.ComposeForwardShaderSource)。MeshMaterialForwardPixelStage(unlit)との違いは、
// 半透明パス定数(b2)のネストの LightingPassConstants で baseColor を拡散照明する点だけ(emissive はそのまま)。
// 鏡面は持たない(ガラスの映り込みは後続)。
module "ZnShaders.Shading.ForwardTranslucent";
__exported import ZnShaders.Shading.Material;
import ZnShaders.Scene.ZenMaterial;               // gLinearClamp(s2。単一宣言)
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.TranslucentPassConstants; // gTranslucentPass(b2)= 照明資源のネスト
import ZnShaders.Shading.ForwardLighting;

public float4 MeshMaterialForwardLitPixelStage<M : IMaterial>(MeshVsOut input, bool additive)
{
    const MaterialSurface surface = MeshMaterialSurface<M>(input);

    const float3 N = normalize(surface.normalWS);
    const float3 irradiance = ForwardDiffuseIrradiance(gTranslucentPass.lighting, gLinearClamp, input.positionWS, N,
        input.position.z, input.position.xy, true);
    const float opacity = saturate(surface.alpha);
    const float3 color = (surface.baseColor * irradiance + surface.emissive) * opacity; // premultiplied 契約
    return float4(color, additive ? 0.0 : opacity);
}
