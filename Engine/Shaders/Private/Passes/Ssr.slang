// Stochastic Screen-Space Reflections(SSR)。
//
// 構成(いずれも確立した定石の組み合わせ):
//   0. CsSsrClassify : 2×2 画素ごとに SSR が要る画素を判定し、トレースするレイを一覧へ積む。粗い面
//                      (r.SSR.QuadShareRoughness 以上)で 4 画素が同じ平面なら 1 本を共有する(発射元は
//                      フレームごとに 2×2 内を巡回)。鏡に近い面・物の縁は 1 画素 1 本。要らない画素は
//                      ヒットレコードを空にする。トレースの費用は本数に比例するので、粗い面が多い場面ほど効く。
//   1. CsSsrTrace    : 一覧のレイだけを間接ディスパッチでトレースする。GGX VNDF で反射レイをサンプルし
//                      ([Heitz 2018]、r.SSR.Stochastic=0 でミラー)、**Hi-Z ピラミッド**([Uludag, GPU Pro 5])を
//                      スクリーン空間で走査して交点を求める。交点ごとに決まる量(交点のワールド座標と、前フレーム HDR を
//                      交点の再投影位置で引いた色)もここで 1 回だけ求め、ヒットレコード 2 枚 {色, 信頼度} / {交点, pdf}
//                      へ書く(共有なら 2×2 の全画素へ)。resolve は近傍のレコードを読んで重み付けするだけになる。
//   2. CsSsrResolve  : 近傍ピクセルのレイを BRDF 重み(D_local/pdf_neighbor)で再利用して分散を潰し
//                      ([Stachowiak, SIGGRAPH 2015])、交点色は**前フレーム HDR** を交点の再投影で引く
//                      (今フレームのライティング結果は順序上まだ無い = 1 フレーム遅れの標準トリック)。
//   3. CsSsrTemporal : サーフェス再投影 + 近傍クランプのテンポラル蓄積(雲/TAA と同型)。
//   出力(rgb=放射輝度, a=信頼度)はライティングの EvaluateAmbientIbl が**最上層**として合成する
//   (信頼度 lerp。外れたらローカルプローブ → スカイへフォールバック = 反射の層構造)。
//
// reverse-Z 無限遠射影の重要な性質: 格納深度 = near/viewZ で、**3D 直線上の点の深度はスクリーン空間で
// 線形**(1/viewZ がスクリーン線形なため)。よって (uv, depth) の線形マーチが厳密に正しく、
// ステップ毎の透視補正が不要になる。
// Hi-Z は **Max 縮小**(reverse-Z ではタイル内の最近サーフェス = 最大値)。レイがタイルの最近面より
// 手前(depth 大)ならタイル全体をスキップできる。

import ZnShaders.Core.Normal;   // OctDecode(G-Buffer 法線)
import ZnShaders.Core.Math;     // PI(正典)
import ZnShaders.Core.Sampling; // SampleGgxVndf / SmithG1 / BuildOrthonormalBasis(正典)
import ZnShaders.Shading.HiZTrace; // Hi-Z 走査(水面の反射と共有)
import ZnShaders.Shading.ReflectionRay; // 反射レイの方向・pdf・GGX D(RT 反射と共有の正典)

// パス定数(b2)。全エントリ共有の superset(SSAO 方式)。C++ は生成ミラーを充填する。
struct SsrConstants
{
    float4x4 viewProj;      // world → clip(ジッタ入り = 深度と同じ行列)
    float4x4 invViewProj;   // clip → world(ジッタ入り。トレース = 深度バッファと整合する側)
    float4x4 invViewProjUnjittered; // 現フレーム unjittered clip → world(prevViewProj への再投影用)
    float4x4 prevViewProj;  // 前フレーム(unjittered 規約)

    float3 cameraPos;
    float nearPlane;

    uint width;             // 出力解像度(= G-Buffer 解像度)
    uint height;
    uint hzbWidth;          // Hi-Z mip0 の幅(= 深度を 2 冪へ切り上げた半分。シフトでの mip サイズ計算が厳密)
    uint hzbHeight;

    uint depthSrv;          // シーン深度(フル解像度・reverse-Z)
    uint normalSrv;         // G-Buffer 法線(RG16F oct)
    uint rmSrv;             // G-Buffer roughness/metallic
    uint hzbSrv;            // Hi-Z(R32F・Max 縮小・mip0 = 約半解像度の 2 冪)

    uint hzbMipCount;
    uint intersectUav;      // trace 出力(RGBA16F: hitUV, pdf, 信頼度)
    uint intersectSrv;      // resolve 入力
    uint prevColorSrv;      // 前フレーム HDR シーンカラー

    uint resolvedUav;       // resolve 出力(RGBA16F: rgb, 信頼度)
    uint resolvedSrv;       // temporal 入力
    uint historySrv;        // SSR テンポラル履歴(prev)
    uint outputUav;         // temporal 出力(= 履歴 cur = ライティングが読む term)

    uint sourceColorSrv;    // CsSsrCopyColor: コピー元(今フレーム最終 HDR)
    uint frameIndex;        // ノイズ位相(TAA が均す)
    uint stochastic;        // 1 = VNDF サンプル / 0 = ミラー
    uint historyValid;      // 0 = 履歴なし(初回/リサイズ)= 蓄積せず今回値

    float thickness;        // ヒット許容厚み(view 空間 m)
    float maxRoughness;     // これ以上のラフネスは SSR を諦める(プローブ層へ)
    uint maxSteps;          // Hi-Z 走査の反復上限
    float quadShareRoughness; // これ以上の粗さで 2×2 が同じ平面なら 1 本を共有(> 1 = 共有しない)

    uint rayListUav;        // レイの一覧(uint: x | y << 16 | 共有 << 31)
    uint rayListSrv;
    uint rayArgsUav;        // { レイ数, グループ数 X, Y, 1 }(後ろ 3 語が DispatchIndirect の引数)
    uint rayArgsSrv;

    uint quadOffsetX;       // 共有するときの発射元 = 2×2 の左上 + quadOffset(フレームごとに 4 通り巡回)
    uint quadOffsetY;
    uint hitWorldUav;       // ヒットレコード 2(RGBA32F: 交点の world(unjittered 復元), pdf。pdf 0 = 色なし)
    uint hitWorldSrv;

    uint velocitySrv;       // Velocity(RG16F・UV 差 cur−prev。無効 = カメラ再投影のみ)。trace(交点の前フレーム色)と temporal(反射面の履歴)が読む
    // denoiser(r.SSR.Denoiser 1)の分類(SsrDenoise.slang の冒頭を参照。FidelityFX SDK の classify_tiles の構成):
    uint denoiserClassify;  // 1 = 2×2 に samplesPerQuad 本(平面の判定なし。穴は denoiser が埋める)+ 履歴の分散が閾値を超えた画素に追加の 1 本。タイル一覧も作る
    uint samplesPerQuad;    // 1 / 2 / 4(1 = 左上だけ・2 = 対角・4 = 全部)
    float varianceThreshold; // 履歴の分散がこれより大きい画素は共有せず自分の 1 本(0 = 分散がある画素は全部)
    uint varianceSrv;       // 前フレームの {分散, 標本数}(RG16F。無効 = 履歴なし)

    uint tileFlagsUav;      // 8×8 画素ごとの旗(R8_Uint。1 = SSR の画素を含む = denoiser を回すタイル)
    uint tileListUav;       // denoiser を回すタイルの一覧(uint: x | y << 16)
    uint tileArgsUav;       // { タイル数, 1, 1, 0 }(先頭 3 語が DispatchIndirect の引数)

    uint traceAblation;     // 切り分け用(r.SSR.Debug.TraceAblation。通常 0。時間の内訳を測る旗の和。画は壊れる): 1 = 走査せず全部ミス
                            // 4 = ヒット後の交点色 / 法線の取得を省く
                            // 16 = 反復数の統計を SSR 項へ書く(r = 0.25 × 反復 / 上限、g = 0.25、b = 0.25 × ヒット)
                            // 32 = 終わり方(r = 画面外・b = 歩数上限) 128 = 終わり方(r = 面の裏・b = wave 残存) 256 = ヒット後(r = 背面棄却・b = 前フレーム色なし)
                            // 512 = 壁(|N.y| < 0.5)のレイを一覧生成で除く 2048 = 床 / 水面(|N.y| >= 0.5)のレイを除く(領域ごとの走査費用の目安)
                            // 1024 = 背面棄却の切り分け(r = 幾何法線なら棄却されない・b = 交点までの画面距離 < 4 px)
                            // 8192 = 深度読み出し回数 / 128(r)と反復 / 128(b) 16384 = 画面外で終わったレイの反復 / 64(r)と画面外(b)
                            // 32768 = 実発射レイ数(トレースが r = 0.25 / (1 + コピー数) を書く。SSR 画素の平均 × 画素数 = レイ数)
                            // 4096 = 発射側(r = 発射方向が発射元の幾何法線の下・b = 背面棄却かつ発射方向が幾何法線の下)
    uint minTraversalOccupancy; // wave の残存レイ数がこれ以下なら残りを打ち切る(r.SSR.MinTraversalOccupancy。0 = 無効。鏡面は対象外)
    float roughTraceRoughness; // この粗さ以上のレイは歩数の上限を半分(r.SSR.RoughTraceRoughness。> 1 = 無効)
    uint blueNoiseSrv;      // レイ生成の乱数(ByteAddressBuffer。128×128 画素 × 2 次元の 8 bit。r.SSR.BlueNoise。無効 = IGN)

    uint mostDetailedMip;   // 鏡面以外の最詳細 mip(r.SSR.MostDetailedMip。0 = フル解像度 1 = Hi-Z の mip 0。HiZTraceParams::mostDetailedMip)
    uint thicknessFade;     // 1 = 厚みの信頼度を柔らかく(r.SSR.ThicknessFade。面の奥へ厚みの半分を超えて入った所から 0 へ)0 = 厚みの中は信頼度 1
    uint _padSsr2;          // 末尾は 16 B 境界に揃える(C++ ミラーの size 検査)
    uint _padSsr3;
};
ConstantBuffer<SsrConstants> gSsr : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp。
SamplerState gSsrLinearClamp : register(s2);

static const uint kInvalidIndex = 0xFFFFFFFF;

//----------------------------------------------------------------------
// 共通ヘルパ
//----------------------------------------------------------------------

float LoadDepth(int2 pixel)
{
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gSsr.depthSrv;
    return depthTex.Load(int3(pixel, 0));
}

float3 LoadNormal(int2 pixel)
{
    Texture2D<float2> normalTex = (DescriptorHandle<Texture2D<float2>>)gSsr.normalSrv;
    return OctDecode(normalTex.Load(int3(pixel, 0)).xy);
}

float LoadRoughness(int2 pixel)
{
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gSsr.rmSrv;
    return rmTex.Load(int3(pixel, 0)).x;
}

float3 ReconstructWorld(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 world = mul(gSsr.invViewProj, float4(ndc, depth, 1.0));
    return world.xyz / world.w;
}

/**
* unjittered 空間でのワールド復元。unjittered な prevViewProj へ再投影する経路(resolve の
* 前フレーム色取得 / temporal の履歴取得)はこちらを使わないと、ジッタ入り invViewProj との
* 混在でジッタ位相ぶんの誤差が毎フレーム振動して履歴がぼける。
*/
float3 ReconstructWorldUnjittered(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 world = mul(gSsr.invViewProjUnjittered, float4(ndc, depth, 1.0));
    return world.xyz / world.w;
}

/**
* 画素の前フレーム UV。velocity があり非ゼロならその画素は動体(メッシュ / スキン / 風の植生 / 水面)なので velocity で、
* ゼロ(静止物・空)なら prevViewProj(unjittered)のカメラ再投影で求める(TAA の使い分けと同じ)。
* 範囲外・カメラ背後は (2,2)(呼び出し側の範囲判定で必ず捨てられる値)。
*/
float2 PreviousUv(int2 pixel, float2 uv, float depth)
{
    if (gSsr.velocitySrv != kInvalidIndex)
    {
        Texture2D<float2> velocityTex = (DescriptorHandle<Texture2D<float2>>)gSsr.velocitySrv;
        const float2 velocity = velocityTex.Load(int3(pixel, 0));
        if (any(velocity != 0.0))
        {
            return uv - velocity;
        }
    }
    const float3 worldPos = ReconstructWorldUnjittered(uv, depth);
    const float4 prevClip = mul(gSsr.prevViewProj, float4(worldPos, 1.0));
    if (prevClip.w <= 1.0e-4)
    {
        return float2(2.0, 2.0);
    }
    const float2 prevNdc = prevClip.xy / prevClip.w;
    return float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
}

/** world → (uv, depth)。w <= 0(カメラ背後)は呼び出し側で先にクリップしておくこと。 */
float3 ProjectToUvDepth(float3 world)
{
    const float4 clip = mul(gSsr.viewProj, float4(world, 1.0));
    const float3 ndc = clip.xyz / clip.w;
    return float3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, ndc.z);
}

/** reverse-Z 無限遠: 深度 → view 距離(線形化)。 */
float LinearViewZ(float depth)
{
    return gSsr.nearPlane / max(depth, 1.0e-7);
}

//----------------------------------------------------------------------
// GGX VNDF サンプリング([Heitz 2018])— SampleGgxVndf / SmithG1 / BuildOrthonormalBasis は
// ZnShaders.Core.Sampling(正典)。ここに残すのは SSR 固有の D(resolve 重みの数値と一体)のみ。
//----------------------------------------------------------------------

// D と VNDF の pdf は ZnShaders.Shading.ReflectionRay(RT 反射と共有)。
float GgxD(float noh, float alpha)
{
    return ReflectionGgxD(noh, alpha);
}

//----------------------------------------------------------------------
// Hi-Z トレース
//----------------------------------------------------------------------

// 走査本体は ZnShaders.Shading.HiZTrace(水面の反射と共有の正典)。ここは SSR の定数から入力を詰めるだけ。
/** 深度から復元した幾何法線(切り分け用。+x / +y の隣との外積。縁では粗い)。 */
float3 GeometricNormalFromDepth(int2 pixel)
{
    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const int2 px = min(pixel + int2(1, 0), int2(screenSize) - 1);
    const int2 py = min(pixel + int2(0, 1), int2(screenSize) - 1);
    const float3 p0 = ReconstructWorld((float2(pixel) + 0.5) / screenSize, max(LoadDepth(pixel), 1.0e-7));
    const float3 p1 = ReconstructWorld((float2(px) + 0.5) / screenSize, max(LoadDepth(px), 1.0e-7));
    const float3 p2 = ReconstructWorld((float2(py) + 0.5) / screenSize, max(LoadDepth(py), 1.0e-7));
    float3 n = normalize(cross(p1 - p0, p2 - p0));
    return dot(n, gSsr.cameraPos - p0) < 0.0 ? -n : n; // カメラ側を表にする
}

/** 診断(旗 512 / 2048): 向きで領域を分けてレイを除く。壁 = |N.y| < 0.5。 */
bool DiagnosticExcluded(int2 pixel)
{
    if ((gSsr.traceAblation & (512u | 2048u)) == 0)
    {
        return false;
    }
    const bool wall = abs(LoadNormal(pixel).y) < 0.5;
    return (gSsr.traceAblation & 512u) != 0 ? wall : !wall;
}

HiZTraceParams SsrHiZParams(float roughness)
{
    HiZTraceParams p;
    const bool rough = roughness >= gSsr.roughTraceRoughness; // 粗い面: 歩数半分(§2-1-n ②)
    p.hzbSrv = gSsr.hzbSrv;
    p.depthSrv = gSsr.depthSrv;
    p.hzbWidth = gSsr.hzbWidth;
    p.hzbHeight = gSsr.hzbHeight;
    p.hzbMipCount = gSsr.hzbMipCount;
    p.screenSize = float2(float(gSsr.width), float(gSsr.height));
    p.maxSteps = rough ? max(gSsr.maxSteps / 2u, 8u) : gSsr.maxSteps;
    p.cameraNear = gSsr.nearPlane;
    p.thickness = gSsr.thickness;
    p.minTraversalOccupancy = roughness > 0.02 ? gSsr.minTraversalOccupancy : 0u; // 鏡面(SampleReflectionDirection のミラー帯)は打ち切らない
    p.mostDetailedMip = roughness > 0.02 ? gSsr.mostDetailedMip : 0u;             // 鏡面はフル解像度で止める(FFX と同じ)
    return p;
}

//----------------------------------------------------------------------
// 1. トレース
//----------------------------------------------------------------------

/** ヒットレコード: color = {交点の色, 信頼度}(信頼度 0 = 外れ)、world = {交点, pdf}(pdf 0 = 交点の色が取れない)。 */
struct SsrHitRecord
{
    float4 color;
    float4 world;
};

SsrHitRecord MissRecord()
{
    SsrHitRecord record;
    record.color = float4(0.0, 0.0, 0.0, 0.0);
    record.world = float4(0.0, 0.0, 0.0, 0.0);
    return record;
}

/** pixel から 1 本トレースしたヒットレコード(当たらなければ空)。 */
/** レイ生成の乱数 u ∈ [0,1)²。ブルーノイズの基底値(128×128 × 2 次元)に (frameIndex & 255) × 黄金比を足して回す(FFX SSSR の SampleRandomVector2D)。 */
float2 SsrRandom2D(int2 pixel)
{
    if (gSsr.blueNoiseSrv == kInvalidIndex)
    {
        return float2(InterleavedGradientNoise(float2(pixel), gSsr.frameIndex % 64),
            InterleavedGradientNoise(float2(pixel.yx), (gSsr.frameIndex * 3 + 1) % 64));
    }
    ByteAddressBuffer table = (DescriptorHandle<ByteAddressBuffer>)gSsr.blueNoiseSrv;
    const uint index = ((uint(pixel.y) & 127u) * 128u + (uint(pixel.x) & 127u)) * 2u; // バイト位置(2 次元が隣り合う)
    const uint word = table.Load(index & ~3u);
    const uint shift = (index & 3u) * 8u;
    const float2 base = float2(float((word >> shift) & 0xFFu), float((word >> (shift + 8u)) & 0xFFu));
    const float golden = 1.61803398875;
    return frac((base + 0.5) / 256.0 + float(gSsr.frameIndex & 0xFFu) * golden);
}

SsrHitRecord TraceRay(int2 pixel)
{
    const float depth = LoadDepth(pixel);
    const float roughness = LoadRoughness(pixel);
    if (depth <= 0.0 || roughness > gSsr.maxRoughness) // 空 or ラフすぎ(プローブ層に任せる)
    {
        return MissRecord();
    }

    const float2 uv = (float2(pixel) + 0.5) / float2(float(gSsr.width), float(gSsr.height));
    const float3 worldPos = ReconstructWorld(uv, depth);
    const float3 normal = LoadNormal(pixel);
    const float3 view = normalize(gSsr.cameraPos - worldPos);

    // レイ方向: VNDF サンプル(ミラー方向まわりの GGX ローブ)or ミラー(正典 = ZnShaders.Shading.ReflectionRay)。
    // 乱数はブルーノイズ(FFX SSSR の表。画素ごとの基底値を黄金比でフレームごとに回す)。表が無ければ IGN。
    float pdf;
    const float3 rayDir = SampleReflectionDirectionWithRandom(SsrRandom2D(pixel), gSsr.stochastic != 0, normal, view, roughness, pdf);
    if (dot(rayDir, normal) <= 1.0e-4) // 面の下へ向かうサンプルは棄却
    {
        return MissRecord();
    }
    const bool belowGeometric = dot(rayDir, GeometricNormalFromDepth(pixel)) <= 0.0; // 切り分け(旗 4096)

    // レイ終端(world)。カメラ側へ向かう場合は near 平面手前でクリップして射影を守る。
    const float kMaxDistance = 100.0;
    float rayLength = kMaxDistance;
    {
        // viewZ(深度の線形化と同じ量)= 射影行列の w。前方成分で near 到達距離を求める。
        const float4 clipDir = mul(gSsr.viewProj, float4(rayDir, 0.0));
        const float wSlope = clipDir.w; // viewZ の変化率
        const float wStart = gSsr.nearPlane / depth;
        if (wSlope < 0.0)
        {
            rayLength = min(rayLength, (gSsr.nearPlane * 1.05 - wStart) / wSlope);
        }
    }
    const float3 origin = float3(uv, depth);
    const float3 endPoint = ProjectToUvDepth(worldPos + rayDir * max(rayLength, 1.0e-3));
    const float3 direction = endPoint - origin;

    if ((gSsr.traceAblation & 1u) != 0) // 切り分け: 走査せず全部ミス(レイの準備とミスの書きの費用)
    {
        return MissRecord();
    }
    float2 hitUv;
    float hitT;
    uint iterations;
    uint endCause;
    uint depthReads;
    float surfaceDistance;
    const bool hit = TraceHiZCounted(SsrHiZParams(roughness), origin, direction, hitUv, hitT, iterations, endCause, depthReads, surfaceDistance);
    if ((gSsr.traceAblation & 8192u) != 0)
    {
        // 切り分け: 深度読み出し回数と反復数(r = 0.25 × 読み出し / 128、g = 0.25、b = 0.25 × 反復 / 128)。
        SsrHitRecord stat;
        stat.color = float4(0.25 * float(depthReads) / 128.0, 0.25, 0.25 * float(iterations) / 128.0, 1.0);
        stat.world = float4(0.0, 0.0, 0.0, 1.0);
        return stat;
    }
    if ((gSsr.traceAblation & 16384u) != 0)
    {
        // 切り分け: 画面外で終わったレイの反復数(r = 0.25 × 反復 / 64 を画面外のレイだけ、b = 0.25 × 画面外)。平均反復 = r / b × 64。
        const bool offscreen = endCause == kHiZEndOffscreen;
        SsrHitRecord stat;
        stat.color = float4(offscreen ? 0.25 * float(iterations) / 64.0 : 0.0, 0.25, offscreen ? 0.25 : 0.0, 1.0);
        stat.world = float4(0.0, 0.0, 0.0, 1.0);
        return stat;
    }
    if ((gSsr.traceAblation & (32u | 128u)) != 0)
    {
        // 切り分け: 走査の終わり方の統計(g = 0.25 が露出の基準)。32: r = 画面外・b = 歩数の上限。128: r = 面の裏で打ち切り・b = wave の残存レイ数で打ち切り。
        const bool first = (gSsr.traceAblation & 32u) != 0;
        SsrHitRecord stat;
        stat.color = float4(0.25 * ((first ? endCause == kHiZEndOffscreen : endCause == kHiZEndBehind) ? 1.0 : 0.0), 0.25,
            0.25 * ((first ? endCause == kHiZEndBudget : endCause == kHiZEndOccupancy) ? 1.0 : 0.0), 1.0);
        stat.world = float4(0.0, 0.0, 0.0, 1.0);
        return stat;
    }
    if ((gSsr.traceAblation & 16u) != 0)
    {
        // 切り分け: 反復数の統計を SSR 項へ(viewmode 27 で撮って読む)。r = 0.25 × 反復 / 上限、g = 0.25(露出の基準)、b = 0.25 × ヒット。
        // 全レコードを信頼度 1・pdf 1 にして resolve / temporal を素通りさせる(近傍の平均にはなる)。
        SsrHitRecord stat;
        stat.color = float4(0.25 * float(iterations) / float(max(gSsr.maxSteps, 1u)), 0.25, hit ? 0.25 : 0.0, 1.0); // 上限は r.SSR.MaxSteps 基準(粗い面は半分)
        stat.world = float4(0.0, 0.0, 0.0, 1.0);
        return stat;
    }
    if (!hit)
    {
        return MissRecord();
    }
    if ((gSsr.traceAblation & 4u) != 0) // 切り分け: ヒット後の交点色 / 法線の取得を省く(走査だけの費用)
    {
        SsrHitRecord bare;
        bare.color = float4(0.0, 0.0, 0.0, 1.0);
        bare.world = float4(0.0, 0.0, 0.0, 1.0);
        return bare;
    }

    // FFX の ValidateHit にある「発射元から 2 px 以内のヒットを捨てる」は入れない: 走査が発射元のセルを抜けてから始まるので自己ヒットは
    // 起きず、入れると床と壁の接線の映り込みが抜ける(SsrPassTest.MirrorReflectionHasNoHoles* で 1〜2% の穴)。
    // 信頼度: 画面端フェード × 厚みの信頼度 × 背面ヒット棄却(裏から刺さった見た目のスミア防止)。
    const float2 edge = min(hitUv, float2(1.0, 1.0) - hitUv);
    // smoothstep = フェードの両端で傾き 0(線形だと u = 0.07 で傾きが折れ、反射の縁に明暗の筋 = マッハバンドが出る。
    // RendererTests SsrPassTest.ScreenEdgeFadeHasNoStepsReversalsOrKinks)。
    float confidence = smoothstep(0.0, 1.0, min(edge.x, edge.y) / 0.07);
    // 厚みの縁を柔らかく(FFX の ValidateHit は (1 − smoothstep(0, 厚み, 面との距離))²)。二値だと映り込みが厚みの境で切れる。
    // Zen は面の奥へ厚みの半分までは 1 のまま(FFX のように 0 から落とすと、深度の段差に正面から当たる普通のヒットでも
    // セル境界で面の奥に入った分だけ暗くなり、鏡の床の反射に 2% の抜けが出た = SsrPassTest.MirrorReflectionHasNoHolesOrIsolatedOutliers)。
    if (gSsr.thicknessFade != 0)
    {
        const float thicknessConfidence = 1.0 - smoothstep(0.5 * gSsr.thickness, gSsr.thickness, surfaceDistance);
        confidence *= thicknessConfidence * thicknessConfidence;
    }
    // ラフネス上限のフェードは resolve が**各画素の**粗さで掛ける(共有したレイで 2×2 に段差を出さない)。
    const int2 hitPixel = int2(hitUv * float2(float(gSsr.width), float(gSsr.height)));
    const float3 hitNormal = LoadNormal(hitPixel);
    if (dot(hitNormal, rayDir) > 0.0)
    {
        confidence = 0.0;
    }
    if ((gSsr.traceAblation & (1024u | 4096u)) != 0)
    {
        // 切り分け: 背面棄却の原因。1024: r = 法線マップ込みの法線では背面だが幾何法線(深度)では表 = 法線マップ由来の棄却、
        // b = 交点までの画面距離 < 4 px(自己ヒットの疑い)。4096: r = 発射方向が発射元の幾何法線の下、b = 背面棄却かつ発射方向が幾何法線の下。
        const bool rejected = confidence <= 0.0;
        const bool rejectedGeometric = dot(GeometricNormalFromDepth(hitPixel), rayDir) > 0.0;
        const float screenDistance = length((hitUv - uv) * float2(float(gSsr.width), float(gSsr.height)));
        SsrHitRecord stat;
        if ((gSsr.traceAblation & 1024u) != 0)
        {
            stat.color = float4(rejected && !rejectedGeometric ? 0.25 : 0.0, 0.25, rejected && screenDistance < 4.0 ? 0.25 : 0.0, 1.0);
        }
        else
        {
            stat.color = float4(belowGeometric ? 0.25 : 0.0, 0.25, rejected && belowGeometric ? 0.25 : 0.0, 1.0);
        }
        stat.world = float4(0.0, 0.0, 0.0, 1.0);
        return stat;
    }
    if ((gSsr.traceAblation & 256u) != 0)
    {
        // 切り分け: ヒット後の棄却の統計。r = 背面で棄却、b = 交点の前フレーム色が画面外(ヒットしたレイだけが来る。ミスは上で 0)。
        const float hitDepthStat = max(LoadDepth(hitPixel), 1.0e-7);
        const float2 prevUvStat = PreviousUv(hitPixel, hitUv, hitDepthStat);
        const bool colorMissing = any(prevUvStat < float2(0.0, 0.0)) || any(prevUvStat > float2(1.0, 1.0));
        SsrHitRecord stat;
        stat.color = float4(confidence <= 0.0 ? 0.25 : 0.0, 0.25, colorMissing ? 0.25 : 0.0, 1.0);
        stat.world = float4(0.0, 0.0, 0.0, 1.0);
        return stat;
    }

    // pdf は RGBA16F 格納 — VNDF pdf のピーク ≈ 1/(4π α²) は α=1e-3(roughness≈0.032)で
    // half 最大有限値 65504 を超えて +inf になり、resolve の重み(有限/inf=0)が全タップ 0 →
    // 低ラフネス帯だけ SSR が黒落ちする。half に収まる値でクランプする(重みの比だけが意味を
    // 持つので上限クランプは結果をほぼ変えない)。
    // 交点の world を復元し(prevViewProj = unjittered と組むので unjittered で)、交点の色 = 前フレーム HDR を
    // 交点の再投影位置で引く(1 フレーム遅れの標準トリック)。レイ 1 本につき 1 回 = resolve の各タップで繰り返さない。
    // 交点が動体なら velocity で再投影する(カメラ再投影だと動く物の映り込みが前フレームの背景の色を拾う)。
    SsrHitRecord record;
    const float hitDepth = max(LoadDepth(hitPixel), 1.0e-7);
    const float3 hitWorld = ReconstructWorldUnjittered(hitUv, hitDepth);
    record.color = float4(0.0, 0.0, 0.0, confidence);
    record.world = float4(hitWorld, 0.0); // pdf 0 = 色なし(下で取れたら pdf を入れる)
    {
        const float2 prevUv = PreviousUv(hitPixel, hitUv, hitDepth);
        if (all(prevUv >= float2(0.0, 0.0)) && all(prevUv <= float2(1.0, 1.0)))
        {
            Texture2D<float4> prevColor = (DescriptorHandle<Texture2D<float4>>)gSsr.prevColorSrv;
            const float3 hitColor = prevColor.SampleLevel(gSsrLinearClamp, prevUv, 0).rgb;
            // 前フレームの色に NaN / Inf が 1 画素でもあると、反射 → 合成 → 次フレームの履歴 → 反射 … と毎フレーム広がり画面の半分を
            // 汚す(RenderCheck gpu-validation の numericCheckInjected で実測 46%)。非有限の交点色は使わない。
            if (!any(isnan(hitColor)) && !any(isinf(hitColor)))
            {
                record.color.rgb = hitColor;
                // pdf は 0 を「色なし」に使うので正の値に保つ(VNDF pdf のピークは低ラフネスで巨大 → 上限も掛ける)。
                record.world.w = clamp(pdf, 1.0e-4, 60000.0);
            }
        }
    }
    return record;
}

/**
* レイの一覧の 1 語: x(16 bit)| y(13 bit = 8191 まで)| コピー先のマスク(3 bit: bit 29 = 横(x^1)・bit 30 = 縦(y^1)・bit 31 = 対角)。
* トレースは発射元の画素と、マスクの立った隣(2×2 の中で座標を xor した画素)へ同じレコードを書く。従来の共有 = 3 bit 全部。
*/
uint PackRay(int2 pixel, uint copyMask)
{
    return uint(pixel.x) | (uint(pixel.y) << 16) | (copyMask << 29);
}

static const uint kCopyHorizontal = 1u;
static const uint kCopyVertical = 2u;
static const uint kCopyDiagonal = 4u;
static const uint kCopyAll = 7u;

/**
* denoiser の分類(FidelityFX SDK の classify_tiles と同じ規則): 2×2 の中で samplesPerQuad に応じた位置の画素が基本のレイ
* (1 = 左上、2 = 対角、4 = 全部)。鏡面(粗さ ≈ 0)は denoiser を通らないので常に自分の 1 本。
*/
bool IsBaseRay(int2 pixel)
{
    switch (gSsr.samplesPerQuad)
    {
    case 1u: return ((uint(pixel.x) & 1u) | (uint(pixel.y) & 1u)) == 0u;
    case 2u: return (uint(pixel.x) & 1u) == (uint(pixel.y) & 1u);
    default: return true;
    }
}

/** 前フレームの denoiser の分散(履歴が無ければ 0)。 */
float LoadVarianceHistory(int2 pixel)
{
    if (gSsr.varianceSrv == kInvalidIndex)
    {
        return 0.0;
    }
    Texture2D<float2> tex = (DescriptorHandle<Texture2D<float2>>)gSsr.varianceSrv;
    return tex.Load(int3(pixel, 0)).x;
}

groupshared uint gSsrTileCount[2][2]; // 分類の 1 グループ = 16×16 画素 = denoiser のタイル(8×8)4 つ

/**
* 2×2 画素(スレッド 1 本)ごとの分類。要る画素(空でなく粗さ ≤ maxRoughness)のレイを一覧へ積み、要らない画素の
* ヒットレコードを空にする。粗い面で 4 画素が同じ平面なら 1 本を共有する(粗いローブは広く、resolve が近傍のレイを
* 粗さに比例した半径で再利用するので、隣の画素から飛ばしたレイとの差は見えない)。鏡に近い面は 1 画素 1 本
* (反射がそのまま見えるので全画素で解像する)。一覧への書き込み位置は wave 単位で 1 回の atomic で確保する。
*/
/**
* denoiser(r.SSR.Denoiser 1)の分類。2×2 の needMask(SSR の要る画素)から、飛ばすレイと各レイのコピー先を決めて一覧へ積む。
* 規則(FidelityFX SDK の classify_tiles): 鏡面は自分の 1 本。それ以外は samplesPerQuad の位置(基本のレイ)だけ飛ばし、
* 残りは基本のレイのレコードをコピーする(平面の判定はしない。縁の違いは denoiser の法線 / 深度の重みが受け持つ)。
* 前フレームの分散が閾値を超えた画素は共有せず自分の 1 本(variance-guided)。
*/
void ClassifyQuadForDenoiser(int2 quad, int2 screen, uint needMask)
{
    uint rayMask = 0;     // 飛ばす画素
    uint copyMask[4] = { 0, 0, 0, 0 };
    bool mirror[4];
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        const int2 p = quad * 2 + int2(int(k & 1u), int(k >> 1));
        const bool need = (needMask & (1u << k)) != 0;
        mirror[k] = need && LoadRoughness(p) < 0.0001;
        bool needsRay = need && (mirror[k] || IsBaseRay(p));
        if (need && !needsRay && gSsr.varianceThreshold >= 0.0 && LoadVarianceHistory(p) > gSsr.varianceThreshold)
        {
            needsRay = true;
        }
        rayMask |= needsRay ? (1u << k) : 0u;
    }
    // コピー先: 要るのに飛ばさない画素は、同じ 2×2 の基本のレイからもらう。基本のレイが複数ある(2 / 4)ときは
    // 横(x^1)の相手を優先し、無ければ縦・対角(FFX の copy_horizontal / vertical / diagonal と同じ順)。
    // 基本の位置が SSR の要らない画素(空・粗すぎ)でもらえないときは自分の 1 本(FFX は黒のまま denoiser に埋めさせる。Zen のミスは
    // 信頼度 0 でプローブへ落ちるので、穴にせず飛ばす)。
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        const bool need = (needMask & (1u << k)) != 0;
        if (!need || (rayMask & (1u << k)) != 0)
        {
            continue;
        }
        const uint candidates[3] = { k ^ 1u, k ^ 2u, k ^ 3u }; // 横・縦・対角
        const uint copyBits[3] = { kCopyHorizontal, kCopyVertical, kCopyDiagonal };
        bool assigned = false;
        [unroll]
        for (uint c = 0; c < 3; ++c)
        {
            const uint s = candidates[c];
            const int2 sp = quad * 2 + int2(int(s & 1u), int(s >> 1));
            if (!assigned && (rayMask & (1u << s)) != 0 && IsBaseRay(sp))
            {
                copyMask[s] |= copyBits[c];
                assigned = true;
            }
        }
        rayMask |= assigned ? 0u : (1u << k);
    }

    const uint rayCount = countbits(rayMask);
    const uint waveTotal = WaveActiveSum(rayCount);
    const uint wavePrefix = WavePrefixSum(rayCount);
    RWByteAddressBuffer rayArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayArgsUav;
    uint waveBase = 0;
    if (WaveIsFirstLane() && waveTotal > 0)
    {
        rayArgs.InterlockedAdd(0, waveTotal, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);
    if (rayCount > 0) // 呼び手がこの後にグループ同期を置くので early return しない
    {
        RWByteAddressBuffer rayList = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayListUav;
        uint slot = waveBase + wavePrefix;
        [unroll]
        for (uint k = 0; k < 4; ++k)
        {
            if ((rayMask & (1u << k)) != 0)
            {
                rayList.Store(slot * 4, PackRay(quad * 2 + int2(int(k & 1u), int(k >> 1)), copyMask[k]));
                ++slot;
            }
        }
    }
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrClassify(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
    const int2 screen = int2(int(gSsr.width), int(gSsr.height));
    const int2 quad = int2(dispatchThreadId.xy);
    const bool inside = all(quad * 2 < screen);
    RWTexture2D<float4> intersect = (DescriptorHandle<RWTexture2D<float4>>)gSsr.intersectUav;
    const int2 localTile = int2(groupThreadId.xy) / 4; // この 2×2 が属する denoiser のタイル(グループ内 2×2 の格子)
    if (all((groupThreadId.xy & 3u) == 0u))
    {
        gSsrTileCount[localTile.y][localTile.x] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    uint needMask = 0;
    bool allRough = true;
    if (inside)
    {
        [unroll]
        for (uint k = 0; k < 4; ++k)
        {
            const int2 p = quad * 2 + int2(int(k & 1u), int(k >> 1));
            if (any(p >= screen))
            {
                allRough = false; // 画面端の欠けた 2×2 は共有しない
                continue;
            }
            const float depth = LoadDepth(p);
            const float roughness = LoadRoughness(p);
            if (depth > 0.0 && roughness <= gSsr.maxRoughness && !DiagnosticExcluded(p))
            {
                needMask |= 1u << k;
                allRough = allRough && roughness >= gSsr.quadShareRoughness;
            }
            else
            {
                intersect[p] = float4(0.0, 0.0, 0.0, 0.0);
            }
        }
    }

    if (gSsr.denoiserClassify != 0)
    {
        // タイルの旗と一覧(SSR の画素を 1 つでも含む 8×8 が denoiser の対象)。
        if (needMask != 0)
        {
            InterlockedAdd(gSsrTileCount[localTile.y][localTile.x], 1u);
        }
        ClassifyQuadForDenoiser(quad, screen, needMask);
        GroupMemoryBarrierWithGroupSync();
        if (all((groupThreadId.xy & 3u) == 0u))
        {
            const int2 tile = quad / 4; // 8×8 画素のタイル座標(= 2×2 を 4 つ束ねたもの)
            const int2 tileCount = (screen + 7) / 8;
            if (all(tile < tileCount))
            {
                const bool active = gSsrTileCount[localTile.y][localTile.x] != 0;
                RWTexture2D<uint> tileFlags = (DescriptorHandle<RWTexture2D<uint>>)gSsr.tileFlagsUav;
                tileFlags[tile] = active ? 1u : 0u;
                if (active)
                {
                    RWByteAddressBuffer tileArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.tileArgsUav;
                    uint tileSlot;
                    tileArgs.InterlockedAdd(0, 1u, tileSlot);
                    RWByteAddressBuffer tileList = (DescriptorHandle<RWByteAddressBuffer>)gSsr.tileListUav;
                    tileList.Store(tileSlot * 4, uint(tile.x) | (uint(tile.y) << 16));
                }
            }
        }
        return;
    }

    // 共有: 4 画素とも要り・粗く・**同じ 1 枚の面**。法線は法線マップ込みで画素ごとに揺れるので面の判定には使わず、
    // 深度から判定する: ① reverse-Z 深度は平面ならスクリーン上で線形 = 4 隅が平面(d00 + d11 = d10 + d01)、
    // ② 4 隅の位置から求めた幾何の法線(左上・右下を頂点とする 2 枚の三角形それぞれ)が G-Buffer の法線と大きく違わない
    // (近接した別の面の境界 = 段差では幾何の法線が視線方向へ大きく倒れる。1 枚だけだと残りの 1 隅の段差を見落とす)。粗いローブで近傍のレイを使うときの向きの違いは resolve の重み(自分の法線の D /
    // 発射元の pdf)が受け持つ。
    bool shared = false;
    const int2 source = quad * 2 + int2(int(gSsr.quadOffsetX), int(gSsr.quadOffsetY));
    if (needMask == 0xFu && allRough)
    {
        const float2 screenSize = float2(screen);
        const int2 p00 = quad * 2;
        const float d00 = LoadDepth(p00);
        const float d10 = LoadDepth(p00 + int2(1, 0));
        const float d01 = LoadDepth(p00 + int2(0, 1));
        const float d11 = LoadDepth(p00 + int2(1, 1));
        const bool planar = abs(d00 + d11 - d10 - d01) <= 0.02 * max(max(d00, d11), max(d10, d01));
        const float3 w00 = ReconstructWorld((float2(p00) + 0.5) / screenSize, d00);
        const float3 w10 = ReconstructWorld((float2(p00 + int2(1, 0)) + 0.5) / screenSize, d10);
        const float3 w01 = ReconstructWorld((float2(p00 + int2(0, 1)) + 0.5) / screenSize, d01);
        const float3 w11 = ReconstructWorld((float2(p00 + int2(1, 1)) + 0.5) / screenSize, d11);
        float3 normalUpperLeft = normalize(cross(w10 - w00, w01 - w00));
        float3 normalLowerRight = normalize(cross(w01 - w11, w10 - w11));
        normalUpperLeft = dot(normalUpperLeft, gSsr.cameraPos - w00) < 0.0 ? -normalUpperLeft : normalUpperLeft;
        normalLowerRight = dot(normalLowerRight, gSsr.cameraPos - w11) < 0.0 ? -normalLowerRight : normalLowerRight;
        const float3 sourceNormal = LoadNormal(source);
        shared = planar && dot(normalUpperLeft, sourceNormal) >= 0.7 && dot(normalLowerRight, sourceNormal) >= 0.7;
        [unroll]
        for (uint k = 0; k < 4; ++k)
        {
            shared = shared && dot(LoadNormal(quad * 2 + int2(int(k & 1u), int(k >> 1))), sourceNormal) >= 0.8;
        }
    }

    const uint rayCount = shared ? 1u : countbits(needMask);
    const uint waveTotal = WaveActiveSum(rayCount);
    const uint wavePrefix = WavePrefixSum(rayCount);
    RWByteAddressBuffer rayArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayArgsUav;
    uint waveBase = 0;
    if (WaveIsFirstLane() && waveTotal > 0)
    {
        rayArgs.InterlockedAdd(0, waveTotal, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);
    if (rayCount == 0)
    {
        return;
    }
    RWByteAddressBuffer rayList = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayListUav;
    uint slot = waveBase + wavePrefix;
    if (shared)
    {
        rayList.Store(slot * 4, PackRay(source, kCopyAll));
        return;
    }
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        if ((needMask & (1u << k)) != 0)
        {
            rayList.Store(slot * 4, PackRay(quad * 2 + int2(int(k & 1u), int(k >> 1)), 0u));
            ++slot;
        }
    }
}

/** レイ数(と denoiser のタイル数)を初期化(0)。分類の atomic の前に 1 回。 */
[numthreads(1, 1, 1)]
[shader("compute")]
void CsSsrClearRays(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    RWByteAddressBuffer rayArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayArgsUav;
    rayArgs.Store4(0, uint4(0, 0, 1, 1));
    if (gSsr.tileArgsUav != kInvalidIndex)
    {
        RWByteAddressBuffer tileArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.tileArgsUav;
        tileArgs.Store4(0, uint4(0, 1, 1, 0));
    }
}

/** レイ数から DispatchIndirect の引数(64 本 / グループ。X は 32768 で折り返して Y へ)を作る。 */
[numthreads(1, 1, 1)]
[shader("compute")]
void CsSsrBuildRayArgs(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    RWByteAddressBuffer rayArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayArgsUav;
    const uint count = rayArgs.Load(0);
    const uint groups = (count + 63) / 64;
    const uint groupsX = min(groups, 32768u);
    const uint groupsY = groupsX == 0 ? 0 : (groups + groupsX - 1) / groupsX;
    rayArgs.Store3(4, uint3(groupsX, groupsY, 1));
}

/** 一覧のレイをトレースする(1 スレッド 1 本)。共有のレイは 2×2 の全画素へ同じレコードを書く。 */
[numthreads(64, 1, 1)]
[shader("compute")]
void CsSsrTrace(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    ByteAddressBuffer rayArgs = (DescriptorHandle<ByteAddressBuffer>)gSsr.rayArgsSrv;
    const uint count = rayArgs.Load(0);
    const uint groupsX = rayArgs.Load(4);
    const uint index = (groupId.y * groupsX + groupId.x) * 64 + groupThreadId.x;
    if (index >= count)
    {
        return;
    }
    ByteAddressBuffer rayList = (DescriptorHandle<ByteAddressBuffer>)gSsr.rayListSrv;
    const uint packed = rayList.Load(index * 4);
    const int2 pixel = int2(int(packed & 0xFFFFu), int((packed >> 16) & 0x1FFFu));
    const uint copyMask = packed >> 29;
    SsrHitRecord record = TraceRay(pixel);
    if ((gSsr.traceAblation & 32768u) != 0)
    {
        // 切り分け: 実発射レイ数。レコードを受け取る画素 1 つあたり 1 / (1 + コピー数) の重みを書く(画素の総和 = レイ数)。
        record.color = float4(0.25 / float(1u + countbits(copyMask)), 0.25, 0.0, 1.0);
        record.world = float4(0.0, 0.0, 0.0, 1.0);
    }
    RWTexture2D<float4> colorOut = (DescriptorHandle<RWTexture2D<float4>>)gSsr.intersectUav;
    RWTexture2D<float4> worldOut = (DescriptorHandle<RWTexture2D<float4>>)gSsr.hitWorldUav;
    colorOut[pixel] = record.color;
    worldOut[pixel] = record.world;
    // コピー先(2×2 の中で座標を xor した隣。分類が画面内と SSR の要る画素だけを立てる)。
    const uint copyBits[3] = { kCopyHorizontal, kCopyVertical, kCopyDiagonal };
    const int2 copyXor[3] = { int2(1, 0), int2(0, 1), int2(1, 1) };
    [unroll]
    for (uint c = 0; c < 3; ++c)
    {
        if ((copyMask & copyBits[c]) != 0)
        {
            const int2 target = int2(uint2(pixel) ^ uint2(copyXor[c]));
            colorOut[target] = record.color;
            worldOut[target] = record.world;
        }
    }
}

//----------------------------------------------------------------------
// 2. 近傍レイ再利用(spatial resolve)
//----------------------------------------------------------------------

// 近傍タップ(渦巻き 8 点)。半径はラフネスでスケール(ミラーはほぼ自分のレイだけ)。
static const float2 kResolveTaps[8] = {
    float2( 1.0,  0.0), float2( 0.7,  0.7), float2( 0.0,  1.0), float2(-0.7,  0.7),
    float2(-1.0,  0.0), float2(-0.7, -0.7), float2( 0.0, -1.0), float2( 0.7, -0.7),
};

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrResolve(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.resolvedUav;
    Texture2D<float4> hitColors = (DescriptorHandle<Texture2D<float4>>)gSsr.intersectSrv;
    Texture2D<float4> hitWorlds = (DescriptorHandle<Texture2D<float4>>)gSsr.hitWorldSrv;

    const float depth = LoadDepth(pixel);
    const float roughness = LoadRoughness(pixel);
    if (depth <= 0.0 || roughness > gSsr.maxRoughness)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const float2 uv = (float2(pixel) + 0.5) / screenSize;
    const float3 worldPos = ReconstructWorld(uv, depth);
    const float3 normal = LoadNormal(pixel);
    const float3 view = normalize(gSsr.cameraPos - worldPos);
    const float alpha = max(roughness * roughness, 1.0e-3);
    const float nov = saturate(dot(normal, view));

    // タップ半径: ラフネスに比例(ミラーは実質自タップのみ)。ノイズで回転しバンディングを散らす。
    const float tapRadius = roughness * 14.0;
    const float rotation = InterleavedGradientNoise(float2(pixel), (gSsr.frameIndex * 7 + 3) % 64) * 2.0 * PI;
    const float cosR = cos(rotation);
    const float sinR = sin(rotation);

    float3 colorSum = float3(0.0, 0.0, 0.0);
    float weightSum = 0.0;
    float confidenceSum = 0.0;
    uint tapCount = 0;

    for (uint tapIndex = 0; tapIndex < 9; ++tapIndex)
    {
        int2 tapPixel = pixel;
        if (tapIndex > 0)
        {
            const float2 offset = kResolveTaps[tapIndex - 1];
            const float2 rotated = float2(offset.x * cosR - offset.y * sinR, offset.x * sinR + offset.y * cosR);
            tapPixel = pixel + int2(rotated * tapRadius);
        }
        if (any(tapPixel < int2(0, 0)) || any(tapPixel >= int2(screenSize)))
        {
            continue;
        }
        const float4 hit = hitColors.Load(int3(tapPixel, 0));
        ++tapCount;
        confidenceSum += hit.w;
        if (hit.w <= 0.0)
        {
            continue;
        }
        const float4 hitWorldPdf = hitWorlds.Load(int3(tapPixel, 0));
        if (hitWorldPdf.w <= 0.0)
        {
            continue; // 交点の色が取れなかった(前フレームの画面外・非有限)
        }

        // **このピクセルの** BRDF で重み付け(D_local / pdf_neighbor)。交点の色はトレースが前フレーム HDR から引き済み。
        const float3 lightDir = normalize(hitWorldPdf.xyz - worldPos);
        const float3 halfDir = normalize(lightDir + view);
        const float noh = saturate(dot(normal, halfDir));
        const float weight = GgxD(noh, alpha) / hitWorldPdf.w;
        const float3 hitColor = hit.rgb;
        colorSum += hitColor * weight;
        weightSum += weight;
    }

    if (weightSum <= 1.0e-6 || tapCount == 0)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    // ラフネス上限はハードカットせずフェード(閾値をまたぐ材質でのポップ防止。信頼度は
    // EvaluateAmbientIbl の lerp 係数なので、下層のプローブ反射へ滑らかに引き継がれる)。各画素の粗さで掛ける。
    const float roughnessFade = 1.0 - smoothstep(gSsr.maxRoughness * 0.8, gSsr.maxRoughness, roughness);
    const float confidence = confidenceSum / float(tapCount) * roughnessFade;
    output[pixel] = float4(colorSum / weightSum, confidence);
}

//----------------------------------------------------------------------
// 3. テンポラル蓄積(サーフェス再投影 + 近傍クランプ。雲/TAA と同型)
//----------------------------------------------------------------------

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrTemporal(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.outputUav;
    Texture2D<float4> resolved = (DescriptorHandle<Texture2D<float4>>)gSsr.resolvedSrv;
    Texture2D<float4> history = (DescriptorHandle<Texture2D<float4>>)gSsr.historySrv;

    const float4 current = resolved.Load(int3(pixel, 0));
    const float depth = LoadDepth(pixel);
    if (gSsr.historyValid == 0 || depth <= 0.0)
    {
        output[pixel] = current;
        return;
    }

    // サーフェス再投影(反射面自身の動き。映り込み内容の動きは trace 側の交点の再投影が担う)。
    // 動体は velocity、静止物は prevViewProj(unjittered)のカメラ再投影(PreviousUv)。
    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const float2 uv = (float2(pixel) + 0.5) / screenSize;
    const float2 prevUv = PreviousUv(pixel, uv, depth);
    if (any(prevUv < float2(0.0, 0.0)) || any(prevUv > float2(1.0, 1.0)))
    {
        output[pixel] = current;
        return;
    }

    // 3×3 近傍の min/max へ履歴をクランプ(ghosting 抑制)。
    float4 neighborMin = current;
    float4 neighborMax = current;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 samplePixel = clamp(pixel + int2(dx, dy), int2(0, 0), int2(screenSize) - 1);
            const float4 value = resolved.Load(int3(samplePixel, 0));
            neighborMin = min(neighborMin, value);
            neighborMax = max(neighborMax, value);
        }
    }
    const float4 historyValue = clamp(history.SampleLevel(gSsrLinearClamp, prevUv, 0), neighborMin, neighborMax);

    output[pixel] = lerp(current, historyValue, 0.9);
}

//----------------------------------------------------------------------
// 4. シーンカラー履歴コピー(フレーム末の最終 HDR → 次フレームの SSR 色ソース)
//----------------------------------------------------------------------

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrCopyColor(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    Texture2D<float4> source = (DescriptorHandle<Texture2D<float4>>)gSsr.sourceColorSrv;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.outputUav;
    output[pixel] = source.Load(int3(pixel, 0));
}
