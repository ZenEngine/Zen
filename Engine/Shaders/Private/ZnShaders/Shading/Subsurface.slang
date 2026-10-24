// サブサーフェス散乱(肌)の共通定義。G-Buffer 符号化・Burley 正規化拡散プロファイル・透過項を
// ライティング(DeferredLighting)/ スクリーンスペース SSS パス(SubsurfaceScattering)/ マテリアル
// テンプレート(Material / VisBufferResolve)で共有する。
//
// 設計(Docs/Design/SubsurfaceScattering.md):
//  - プロファイルは表(最大 256 枠。G-Buffer2 の枠番号で画素ごとに引く)。枠 0 = CVar の既定プロファイル。
//  - シェーディングモデルは G-Buffer0(RGBA8 アルベド)の **alpha** に載せる: 1.0 = 既定(全既存書き手が
//    書いている値)/ alpha ≤ kSubsurfaceAlphaMax = サブサーフェス。厚み(0..1)を同じ 8bit に量子化する。
//    デカールは dst alpha を温存するブレンド(DecalPass)なので上書きされない。
//  - ライティングは肌画素の**拡散放射照度(アルベド乗算前)**を別 UAV へ分離し、SSS パスがぼかした後に
//    アルベドを掛けて加算する(テクスチャ細部=そばかす等はぼけない)。スペキュラは通常経路のまま。
module "ZnShaders.Shading.Subsurface";

import ZnShaders.Core.Math;

// ---- G-Buffer0 alpha 符号化 ----
// 厚み t∈[0,1] → alpha = t × 127/255(8bit 値 0..127)。既定は 255(1.0)。判定は alpha < 0.5(8bit 128 未満)で、
// 8bit 量子化・sRGB 無し(UNORM)のため中間値は生じない。[0.5, 0.75] は植生(Foliage.slang)が使う。
public static const float kSubsurfaceAlphaScale = 127.0 / 255.0;
public static const float kSubsurfaceAlphaMax = 127.5 / 255.0;

// evalSubsurfaceThickness の戻り値(負 = 非サブサーフェス)→ G-Buffer0 alpha。
public float EncodeSubsurfaceGBufferAlpha(float thickness)
{
    return thickness < 0.0 ? 1.0 : saturate(thickness) * kSubsurfaceAlphaScale;
}

public bool IsSubsurfacePixel(float gbufferAlpha)
{
    return gbufferAlpha <= kSubsurfaceAlphaMax;
}

// G-Buffer0 alpha → 厚み(0 = 薄い/透過最大、1 = 厚い)。非サブサーフェス画素で呼ばないこと。
public float DecodeSubsurfaceThickness(float gbufferAlpha)
{
    return saturate(gbufferAlpha / kSubsurfaceAlphaScale);
}

// ---- プロファイルの表(Docs/Design/SubsurfaceScattering.md §8.1)----
// シーンごとに 256 枠(枠 0 = 既定のプロファイル = r.SSS.*)。G-Buffer2 の b に枠番号(n / 255)、a に 1 − Subsurface Scale を書く
// (どちらも 0 = v1 と同じ意味 = 枠 0・等倍。クリアコートの量/粗さと同じ枡だが、シェーディングモデルは排他なので肌画素では空いている)。
// 1 要素 = 80B の平らな struct(C++ の SubsurfaceProfileGpu と同じ並び。配列メンバを持たない)。
public struct SubsurfaceProfileGpu
{
    public float3 diffusionDistance;       // Burley の d(ワールド単位)。チャネルごと
    public float transmission;             // 背面光の透過の強さ

    public float thicknessScale;           // 厚みピン 1.0 のワールド距離
    public float shadowThickness;          // シャドウ深度差 → 厚みの倍率
    public float roughness0;               // 二層鏡面: 鋭い方の粗さ倍率
    public float roughness1;               // 二層鏡面: 広い方の粗さ倍率

    public float3 boundaryBleed;           // 境界の色(0 = 有効な重みだけで正規化)
    public float lobeMix;                  // 二層鏡面: 広い方の重み(0 = 単層)

    public float3 transmissionTint;        // 透過光の色の補正
    public float transmissionNormalScale;  // 透過の前方散乱ローブの法線の歪み

    public uint albedoMode;                // 0 = Post / 1 = PrePost
    public uint pad0;
    public uint pad1;
    public uint pad2;
};
public static const uint kSubsurfaceProfileStride = 80;
public static const uint kSubsurfaceProfileCapacity = 256;
public static const uint kSubsurfaceAlbedoModePost = 0;     // ぼかした放射照度にアルベドを掛ける
public static const uint kSubsurfaceAlbedoModePrePost = 1;  // 分離の前に √アルベド、ぼかしの後にもう一度 √アルベド
public static const float kSubsurfaceTransmissionNormalScaleDefault = 0.3;

// 表から 1 要素を読む。バッファは 1 本(descriptor の index は一様)で、画素ごとに変わるのは要素の位置だけ = nonuniform は要らない。
public SubsurfaceProfileGpu LoadSubsurfaceProfile(uint profileBufferIndex, uint slot)
{
    ByteAddressBuffer profiles = (DescriptorHandle<ByteAddressBuffer>)profileBufferIndex;
    return profiles.Load<SubsurfaceProfileGpu>(min(slot, kSubsurfaceProfileCapacity - 1) * kSubsurfaceProfileStride);
}

// G-Buffer2 の b → 枠番号(0..255)。
public uint DecodeSubsurfaceProfileSlot(float gbuffer2B)
{
    return uint(saturate(gbuffer2B) * 255.0 + 0.5);
}

// G-Buffer2 の a → Subsurface Scale(肌らしさの強さ。0 = 既定モデルと同じ結果 / 1 = 肌)。a は 1 − Scale で持つ。
public float DecodeSubsurfaceScale(float gbuffer2A)
{
    return 1.0 - saturate(gbuffer2A);
}

// マテリアルの evalSubsurfaceProfile / evalSubsurfaceScale → G-Buffer2 の b / a。
public float2 EncodeSubsurfaceProfileGBuffer(float profileSlot, float scale)
{
    return float2(clamp(profileSlot, 0.0, 255.0) / 255.0, 1.0 - saturate(scale));
}

// ---- Burley 正規化拡散プロファイル(Christensen-Burley 2015)----
// R(r) = A (e^{-r/d} + e^{-r/(3d)}) / (8π d r)。A(アルベド)は正規化で消えるので持たない。
// d は色別の拡散距離(ワールド単位)。
public float3 BurleyProfile(float r, float3 d)
{
    const float3 x = r / d;
    return (exp(-x) + exp(-x / 3.0)) / (8.0 * PI * d * max(r, 1e-6));
}

// 半径の重要度サンプリング: 円盤上の R(r)·2πr の CDF = 1 − ¼e^{−r/d} − ¾e^{−r/(3d)} の逆関数(閉形式・厳密)。
// u∈[0,1) → r。u→1 で r→∞ なので呼び出し側で u を上限クランプする。
public float SampleBurleyRadius(float d, float u)
{
    u = 1.0 - u;
    const float g = 1.0 + 4.0 * u * (2.0 * u + sqrt(1.0 + 4.0 * u * u));
    const float n = pow(g, -1.0 / 3.0);
    const float p = g * n * n; // g^{1/3}
    const float c = 1.0 + p + n;
    const float x = 3.0 * log(c / (4.0 * u));
    return x * d;
}

// SampleBurleyRadius の半径 pdf(円盤積分込み): p(r) = (e^{-r/d} + e^{-r/(3d)}) / (4d)。
public float BurleyRadiusPdf(float r, float d)
{
    const float x = r / d;
    return (exp(-x) + exp(-x / 3.0)) / (4.0 * d);
}

// 推定量の重み: 距離 d0 で半径をサンプルしたときの色別プロファイル比 R_c(r)·2πr / p(r)。
// = (d0/d_c)(e^{-r/d_c} + e^{-r/(3d_c)}) / (e^{-r/d0} + e^{-r/(3d0)})。呼び出し側で Σ で正規化する。
public float3 BurleySampleWeight(float r, float3 d, float d0)
{
    const float3 xc = r / d;
    const float x0 = r / d0;
    const float3 num = exp(-xc) + exp(-xc / 3.0);
    const float den = max(exp(-x0) + exp(-x0 / 3.0), 1e-6);
    return (d0 / d) * num / den;
}

// ---- 透過(背面からの光。耳・鼻の逆光)----
// Burley プロファイルの厚み方向透過率: T(s) = ¼(e^{-s} + 3e^{-s/3})、s = 厚み / d_c。
public float3 BurleyTransmittance(float thicknessWs, float3 d)
{
    const float3 s = thicknessWs / d;
    return 0.25 * (exp(-s) + 3.0 * exp(-s / 3.0));
}

// 透過の照度項を明暗境界の手前から始める量(Jimenez et al. 2010 の式 (10): E = max(0.3 + dot(−n, l), 0))。
// 背面の照度を dot(−n, l) だけにすると、境界では表の N·L も裏の −N·L も 0 になり、反射で照らされる側と
// 透過だけで照らされる側の間に暗い線が残る(明暗境界が溝に見える。SubsurfaceScattering.md §8.12)。
// 境界の約 17° 手前から透過を始めて、その線を埋める。境界の先の漏れは厚みの透過率で減衰する
// (厚みは内側へ縮めた点で測るので、凸形状では境界から離れるほど弦が伸びて急に減る)。
public static const float kTransmissionTerminatorWrap = 0.3;

// 透過の幾何項(Barré-Brisebois 2011 系): 背面の照度(上の境界の拡張込み)と前方散乱ローブ(視線が光の
// 進行方向を向くほど強い。法線歪み 0.3・指数 4)の平均。v = 面→カメラ、l = 面→光源、n = 表面法線。
// 全角度に効くラップ(dot·0.5+0.5)は使わない(厚みの情報が無い表側まで一律に明るくする)。
// normalScale = 前方散乱ローブの法線の歪み(プロファイルの値。既定 0.3)。
public float TransmissionGeometry(float3 n, float3 v, float3 l, float normalScale)
{
    const float backIrradiance = max(kTransmissionTerminatorWrap + dot(-n, l), 0.0);
    const float3 h = normalize(l + n * normalScale);
    const float forward = pow(saturate(dot(v, -h)), 4.0);
    return 0.5 * (backIrradiance + forward);
}
