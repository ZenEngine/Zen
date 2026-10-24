// 植生(Foliage)シェーディングモデルの共通定義(Foliage.md M1)。G-Buffer0 alpha の符号化・葉の透過項を
// マテリアルテンプレート(Material / VisBufferResolve)とライティング(DeferredLighting / SceneLighting)で共有する。
//
// 設計:
//  - シェーディングモデルは G-Buffer0(RGBA8 アルベド)の alpha に載せる(Subsurface.slang と同じ枡)。
//      1.0            = 既定
//      [0, 0.5)       = サブサーフェス(肌)+ 厚み(Subsurface.slang。8bit 0..127)
//      [0.5, 0.75]    = 植生 + 透過量(8bit 128..191)
//    デカールは dst alpha を温存するブレンドなので上書きされない。
//  - 透過(葉の裏から抜ける光): 視線と光の一致(-V·L)を鋭くしたローブ × 透過量 × アルベド。
//    薄い葉は「厚み」を持たないので Burley 透過ではなく、HZD の Translucency Amount と同じ経験式にする。
//    影は掛けない(透過は影の中で最も見える。雲影のような光源側減光だけ掛けるのは呼び出し側の責務)。
module "ZnShaders.Shading.Foliage";

import ZnShaders.Shading.Subsurface;
import ZnShaders.Core.Math; // PI(正典)

// ---- G-Buffer0 alpha 符号化(8bit UNORM・sRGB なし = 中間値は生じない)----
public static const float kFoliageAlphaMin = 128.0 / 255.0;
public static const float kFoliageAlphaMax = 191.0 / 255.0;

// 透過量 t∈[0,1] → alpha(8bit 128..191)。
public float EncodeFoliageGBufferAlpha(float translucency)
{
    return (128.0 + saturate(translucency) * 63.0) / 255.0;
}

public bool IsFoliagePixel(float gbufferAlpha)
{
    return gbufferAlpha >= kFoliageAlphaMin - 0.5 / 255.0 && gbufferAlpha <= kFoliageAlphaMax + 0.5 / 255.0;
}

// alpha → 透過量(0..1)。非植生画素で呼ばないこと。
public float DecodeFoliageTranslucency(float gbufferAlpha)
{
    return saturate((gbufferAlpha * 255.0 - 128.0) / 63.0);
}

// マテリアルの evalSubsurfaceThickness / evalFoliageTranslucency(どちらも負 = 非対応)から G-Buffer0 alpha。
// 両方が非負なら植生を優先(同一マテリアルで両モデルは成立しない = 生成ソースはどちらか片方しか上書きしない)。
public float EncodeShadingModelGBufferAlpha(float subsurfaceThickness, float foliageTranslucency)
{
    if (foliageTranslucency >= 0.0)
    {
        return EncodeFoliageGBufferAlpha(foliageTranslucency);
    }
    return EncodeSubsurfaceGBufferAlpha(subsurfaceThickness);
}

// ---- 葉の透過(背面光)----
// N = シェーディング法線(両面で視線側へ向け済み)、V = 視線(表面→カメラ)、L = 表面→光。
// 光が葉の裏から来る(N·L < 0)ほど、かつ視線が光源方向を向く(-V·L が大きい)ほど強い。
// 正面側からの光でも僅かに散る(wrap 項)ので、in-scatter の下限を持たせる。
// radiance は影を掛けない放射輝度(光源側の減光 = 雲影・大気透過率は含める)。
public float3 FoliageTransmission(float3 N, float3 V, float3 L, float translucency, float3 baseColor, float3 radiance)
{
    if (translucency <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }
    // 光が裏側から来る度合い(表側の光は透過に寄与しない。wrap で 0 付近を滑らかに)。
    const float backLight = saturate(-dot(N, L) * 0.75 + 0.25);
    // 視線と光源の一致(光源を透かして見る)。指数は葉の散乱の鋭さ。
    const float viewAlign = pow(saturate(dot(-V, L)), 4.0);
    // 前方散乱の鋭いローブ + 広い拡散透過(葉全体がぼんやり光る)。
    const float lobe = viewAlign * 0.6 + 0.4;
    return baseColor * (translucency * backLight * lobe) * radiance;
}

// ---- 葉の環境光の透過 ----
// backIrradiance = 裏側(−N)で引いた拡散の基底(GI ボリューム → 空 SH。cosine 畳み込み + 1/π 込み = 一様な放射輝度 L で L)。
// 係数は FoliageTransmission の拡散の部分(lobe の 0.4)を全球で積分した値: 0.4 × ∫saturate(0.75x + 0.25) dω = 0.4 × 4π/3
// (x = −N·L、dω = 2π dx)。一様な環境なら直接光の式を全方向から足したのと同じ量になる。視線と光源の一致の鋭いローブは、
// 方向を持たない環境光では省く。
public float3 FoliageAmbientTransmission(float translucency, float3 baseColor, float3 backIrradiance)
{
    if (translucency <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }
    const float kDiffuseTransmissionScale = 0.4 * 4.0 * PI / 3.0;
    return baseColor * (translucency * kDiffuseTransmissionScale) * backIrradiance;
}
