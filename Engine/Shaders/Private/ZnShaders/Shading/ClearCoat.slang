// クリアコート(Clear Coat)シェーディングモデルの共通定義(Docs/Design/ClearCoat.md)。
// 車の塗装・カーボン・ニスなど「色付きの下地(base)の上に透明な薄い誘電体層(coat)」が乗る面を、
// 下地の GGX + 拡散に**2 つ目の GGX ローブ**を重ねて表す。G-Buffer 符号化と BRDF の部品を
// マテリアルテンプレート(Material / VisBufferResolve)とライティング(DeferredLighting / SceneLighting)で共有する。
//
// 設計:
//  - シェーディングモデルの印は G-Buffer0(RGBA8 アルベド)の alpha に載せる(Subsurface / Foliage と同じ枡):
//      1.0            = 既定
//      [0, 0.5)       = サブサーフェス(肌)+ 厚み(Subsurface.slang。8bit 0..127)
//      [0.5, 0.75]    = 植生 + 透過量(Foliage.slang。8bit 128..191)
//      192/255        = クリアコート(この値 1 つ。パラメータは alpha に載せない)
//    デカールは dst alpha を温存するブレンドなので上書きされない。
//  - コートの 2 パラメータ(量 clearCoat 0..1 / 粗さ clearCoatRoughness 0..1)は G-Buffer2(RGBA8)の
//    b / a に載せる(r/g = 下地の roughness/metallic は従来どおり)。非コート画素は 0/0(デカールは
//    writeMask で b/a に触らない)。
//  - モデル(Burley 2012 の clearcoat ローブ / Kulla-Conty 2017 の層のエネルギー配分 / 実装近似は
//    Filament の Clear coat 節を参考):
//      coat: F0 = 0.04(IOR 1.5)の誘電体 GGX。Fc = F_Schlick(0.04, V·H) × clearCoat。
//      base: 拡散 + 鏡面の両方を (1 - Fc) で減衰(コート面で反射した光は下地に届かない)。
//            下地の F0 は「空気→下地」ではなく「コート→下地」の界面になるので低くなる(ClearCoatBaseF0)。
//            下地の粗さはコート層の散乱ぶんだけ広がる(ClearCoatBaseRoughness)。
//      IBL: コートは split-sum LUT を (N·V, coatRoughness)・F0 = 0.04 で引き、プリフィルタ放射輝度は
//           コート粗さの mip で別に取る。下地の環境光は (1 - Fc(N·V)) で減衰。
//    2 枚目の法線(コート面だけ滑らかで下地の法線マップが別、の表現)は持たない(G-Buffer の枡が無い)。
module "ZnShaders.Shading.ClearCoat";

import ZnShaders.Core.Math;
import ZnShaders.Shading.Brdf;
import ZnShaders.Shading.Subsurface;
import ZnShaders.Shading.Foliage;
import ZnShaders.Shading.SpecularAa;

// ---- G-Buffer0 alpha 符号化(8bit UNORM・sRGB なし = 中間値は生じない)----
public static const float kClearCoatAlpha = 192.0 / 255.0;

public bool IsClearCoatPixel(float gbufferAlpha)
{
    return abs(gbufferAlpha * 255.0 - 192.0) < 0.5;
}

// マテリアルの evalSubsurfaceThickness / evalFoliageTranslucency / evalClearCoat().x(いずれも負 = 非対応)から
// G-Buffer0 alpha。生成ソースはどれか 1 つしか上書きしないので優先順は形式的(コート > 植生 > 肌)。
public float EncodeShadingModelGBufferAlpha(float subsurfaceThickness, float foliageTranslucency, float clearCoat)
{
    if (clearCoat >= 0.0)
    {
        return kClearCoatAlpha;
    }
    return EncodeShadingModelGBufferAlpha(subsurfaceThickness, foliageTranslucency);
}

// ---- 幾何スペキュラ AA(SpecularAa.slang)をコートの粗さにも掛ける ----
// コートは粗さがごく小さいのが普通(塗装・ニス)= スペキュラのちらつきが最も出やすい層なので、下地と同じ
// 法線の微分で粗さを広げる(コート面の法線は補間頂点法線 = 下地の AA と同じ入力)。x(量)はそのまま。
// 非コート(x < 0)は EncodeGBufferRoughnessMetallic が b/a を 0 にするので、ここでは区別しない
// (既定の生成マテリアルは x が定数 -1 = 呼び出し側で畳まれる)。
public float2 FilterClearCoatGeometric(float2 clearCoat, float3 normalDdx, float3 normalDdy, float strength)
{
    return float2(clearCoat.x, FilterRoughnessGeometric(clearCoat.y, normalDdx, normalDdy, strength));
}

// ---- G-Buffer2(RGBA8)符号化: r = roughness / g = metallic / b = clearCoat / a = clearCoatRoughness ----
// clearCoat.x < 0 = 非対応(既定の生成マテリアル)→ b/a は 0。
public float4 EncodeGBufferRoughnessMetallic(float roughness, float metallic, float2 clearCoat)
{
    const float2 coat = clearCoat.x >= 0.0 ? saturate(clearCoat) : float2(0.0, 0.0);
    return float4(roughness, metallic, coat);
}

// 肌(subsurfaceThickness ≥ 0)は b/a にプロファイルの枠番号 / 1 − Subsurface Scale を書く(Subsurface.slang。
// シェーディングモデルは排他なので、コートと肌が同じ枡を取り合うことは無い。形式上はコートを優先する = G-Buffer0 の印と同じ順)。
public float4 EncodeGBufferRoughnessMetallic(float roughness, float metallic, float2 clearCoat,
    float subsurfaceThickness, float subsurfaceProfile, float subsurfaceScale)
{
    if (clearCoat.x < 0.0 && subsurfaceThickness >= 0.0)
    {
        return float4(roughness, metallic, EncodeSubsurfaceProfileGBuffer(subsurfaceProfile, subsurfaceScale));
    }
    return EncodeGBufferRoughnessMetallic(roughness, metallic, clearCoat);
}

// ---- BRDF 部品 ----
// コート層の F0(IOR 1.5 の誘電体。空気との界面)。
public static const float kClearCoatF0 = 0.04;
// コート粗さの下限(ライティングが下地に掛ける下限と同じ perceptual 0.045。alpha=0 のスパイク回避)。
public static const float kClearCoatMinRoughness = 0.045;

// perceptual 粗さ → GGX alpha(下限クランプ込み)。
public float ClearCoatAlpha(float clearCoatRoughness)
{
    const float r = clamp(clearCoatRoughness, kClearCoatMinRoughness, 1.0);
    return r * r;
}

// コート界面の Fresnel × 被覆量。cosTheta = V·H(直接光)/ N·V(環境光)。
public float ClearCoatFresnel(float clearCoat, float cosTheta)
{
    return SpecularF(float3(kClearCoatF0, kClearCoatF0, kClearCoatF0), cosTheta).x * clearCoat;
}

// コート越しに見た下地の F0。空気(n=1)→下地の F0 から、コート(n=1.5)→下地の界面の F0 を求める
// 多項式近似(Filament の f0ClearCoatToSurface。F0 = 0.04 の誘電体で 0.04 → ≈0.0068、金属ではほぼ不変)。
// clearCoat で元の F0 と補間する(被覆 0 = 素の下地)。
public float3 ClearCoatBaseF0(float3 f0, float clearCoat)
{
    const float3 coated = saturate(f0 * (f0 * (0.941892 - 0.263008 * f0) + 0.346479) - 0.0285998);
    return lerp(f0, coated, clearCoat);
}

// コート層を通った光は層の散乱ぶん広がるので、下地の実効粗さはコート粗さを下回れない(被覆量で補間)。
public float ClearCoatBaseRoughness(float roughness, float clearCoatRoughness, float clearCoat)
{
    return lerp(roughness, max(roughness, clearCoatRoughness), clearCoat);
}

// 直接光のコート鏡面ローブ(単一散乱 GGX。放射輝度・面積光源のエネルギー正規化は呼び出し側)。
// n = 法線 / v = 視線 / lSpec = 鏡面の代表光方向 / nDotV は下限クランプ済み。
// outBaseAttenuation = 下地(拡散 + 鏡面)に掛ける (1 - Fc)。コートが無い(clearCoat = 0)なら 1。
public float ClearCoatSpecularDirect(float3 n, float3 v, float3 lSpec, float nDotV, float clearCoat, float coatAlpha,
    out float outBaseAttenuation)
{
    outBaseAttenuation = 1.0;
    const float nDotL = saturate(dot(n, lSpec));
    if (nDotL <= 0.0 || clearCoat <= 0.0)
    {
        return 0.0;
    }
    const float3 h = normalize(v + lSpec);
    const float nDotH = saturate(dot(n, h));
    const float lDotH = saturate(dot(lSpec, h));
    const float fc = ClearCoatFresnel(clearCoat, lDotH);
    outBaseAttenuation = 1.0 - fc;
    return SpecularD(coatAlpha, nDotH) * SpecularV(coatAlpha, nDotV, nDotL) * fc * nDotL;
}

// 環境光のコート鏡面(split-sum)。envBrdf = LUT を (N·V, clearCoatRoughness) で引いた (scale, bias)。
// 戻り値 = プリフィルタ放射輝度(コート粗さの mip)に掛ける係数。
// outBaseAttenuation = 下地の環境光(拡散 + 鏡面)に掛ける (1 - Fc(N·V))。
public float ClearCoatSpecularIbl(float clearCoat, float nDotV, float2 envBrdf, out float outBaseAttenuation)
{
    outBaseAttenuation = 1.0 - ClearCoatFresnel(clearCoat, nDotV);
    return (kClearCoatF0 * envBrdf.x + envBrdf.y) * clearCoat;
}
