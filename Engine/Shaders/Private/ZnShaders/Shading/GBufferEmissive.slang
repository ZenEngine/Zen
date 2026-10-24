// G-Buffer3(RGBA16F)= エミッシブ + マテリアル AO と、Unlit シェーディングモデルの符号化(Docs/Design/GBufferEmissiveAoUnlit.md)。
// 書き手(ラスタの MeshMaterialPixelStage・VisBuffer リゾルブ)と読み手(DeferredLighting・DebugView)が共有する唯一の定義。
module "ZnShaders.Shading.GBufferEmissive";

import ZnShaders.Shading.ClearCoat; // EncodeShadingModelGBufferAlpha(肌・植生・コート)

// ---- G-Buffer0 alpha の Unlit の印(8bit UNORM。空き帯 193..254 の中。Default 255 / 肌 0..127 / 植生 128..191 / コート 192) ----
public static const float kUnlitAlpha = 224.0 / 255.0;

public bool IsUnlitPixel(float gbufferAlpha)
{
    return abs(gbufferAlpha * 255.0 - 224.0) < 0.5;
}

// Unlit が最優先(Unlit のマテリアルは他のモデルのフックを上書きしない = 他は既定の「非対応」)。
public float EncodeShadingModelGBufferAlpha(float subsurfaceThickness, float foliageTranslucency, float clearCoat, bool unlit)
{
    return unlit ? kUnlitAlpha : EncodeShadingModelGBufferAlpha(subsurfaceThickness, foliageTranslucency, clearCoat);
}

// ---- G-Buffer3(RGBA16F): rgb = エミッシブ(シーンカラーの空間 = 物理輝度 × プリ露出。半透明の forward と同じ単位)/
//      a = マテリアル AO(0..1。1 = 遮蔽なし)。Unlit は rgb = Unlit の色(= Emissive ピン)、AO は使わない(1)。 ----
public float4 EncodeGBufferEmissive(float3 emissive, float ambientOcclusion, bool unlit)
{
    return float4(max(emissive, float3(0.0, 0.0, 0.0)), unlit ? 1.0 : saturate(ambientOcclusion));
}

// G-Buffer3 のクリア値(エミッシブ 0・AO 1)。ラスタの G-Buffer パスの Clear_Store と同じ値。
public static const float4 kGBufferEmissiveClear = float4(0.0, 0.0, 0.0, 1.0);
