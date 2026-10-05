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

float GgxD(float noh, float alpha)
{
    const float a2 = alpha * alpha;
    const float d = noh * noh * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1.0e-7);
}

/** VNDF サンプルの L 方向 pdf = D·G1 / (4·NoV)。 */
float VndfPdf(float noh, float nov, float alpha)
{
    return GgxD(noh, alpha) * SmithG1(alpha, nov) / max(4.0 * nov, 1.0e-7);
}

//----------------------------------------------------------------------
// Hi-Z トレース
//----------------------------------------------------------------------

// 走査本体は ZnShaders.Shading.HiZTrace(水面の反射と共有の正典)。ここは SSR の定数から入力を詰めるだけ。
HiZTraceParams SsrHiZParams()
{
    HiZTraceParams p;
    p.hzbSrv = gSsr.hzbSrv;
    p.depthSrv = gSsr.depthSrv;
    p.hzbWidth = gSsr.hzbWidth;
    p.hzbHeight = gSsr.hzbHeight;
    p.hzbMipCount = gSsr.hzbMipCount;
    p.screenSize = float2(float(gSsr.width), float(gSsr.height));
    p.maxSteps = gSsr.maxSteps;
    p.cameraNear = gSsr.nearPlane;
    p.thickness = gSsr.thickness;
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

    // レイ方向: VNDF サンプル(ミラー方向まわりの GGX ローブ)or ミラー。
    float3 rayDir;
    float pdf = 1.0;
    if (gSsr.stochastic != 0 && roughness > 0.02)
    {
        const float alpha = max(roughness * roughness, 1.0e-3);
        float3 tangent;
        float3 bitangent;
        BuildOrthonormalBasis(normal, tangent, bitangent);
        const float3 viewTangent = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
        const float2 u = float2(InterleavedGradientNoise(float2(pixel), gSsr.frameIndex % 64),
            InterleavedGradientNoise(float2(pixel.yx), (gSsr.frameIndex * 3 + 1) % 64));
        const float3 halfTangent = SampleGgxVndf(viewTangent, alpha, u);
        const float3 halfWorld = tangent * halfTangent.x + bitangent * halfTangent.y + normal * halfTangent.z;
        rayDir = reflect(-view, halfWorld);
        const float noh = saturate(dot(normal, halfWorld));
        const float nov = saturate(dot(normal, view));
        pdf = VndfPdf(noh, nov, alpha);
    }
    else
    {
        rayDir = reflect(-view, normal);
    }
    if (dot(rayDir, normal) <= 1.0e-4) // 面の下へ向かうサンプルは棄却
    {
        return MissRecord();
    }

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

    float2 hitUv;
    float hitT;
    if (!TraceHiZ(SsrHiZParams(), origin, direction, hitUv, hitT))
    {
        return MissRecord();
    }

    // 信頼度: 画面端フェード × 背面ヒット棄却(裏から刺さった見た目のスミア防止)。
    const float2 edge = min(hitUv, float2(1.0, 1.0) - hitUv);
    // smoothstep = フェードの両端で傾き 0(線形だと u = 0.07 で傾きが折れ、反射の縁に明暗の筋 = マッハバンドが出る。
    // RendererTests SsrPassTest.ScreenEdgeFadeHasNoStepsReversalsOrKinks)。
    float confidence = smoothstep(0.0, 1.0, min(edge.x, edge.y) / 0.07);
    // ラフネス上限のフェードは resolve が**各画素の**粗さで掛ける(共有したレイで 2×2 に段差を出さない)。
    const int2 hitPixel = int2(hitUv * float2(float(gSsr.width), float(gSsr.height)));
    const float3 hitNormal = LoadNormal(hitPixel);
    if (dot(hitNormal, rayDir) > 0.0)
    {
        confidence = 0.0;
    }

    // pdf は RGBA16F 格納 — VNDF pdf のピーク ≈ 1/(4π α²) は α=1e-3(roughness≈0.032)で
    // half 最大有限値 65504 を超えて +inf になり、resolve の重み(有限/inf=0)が全タップ 0 →
    // 低ラフネス帯だけ SSR が黒落ちする。half に収まる値でクランプする(重みの比だけが意味を
    // 持つので上限クランプは結果をほぼ変えない)。
    // 交点の world を復元し(prevViewProj = unjittered と組むので unjittered で)、交点の色 = 前フレーム HDR を
    // 交点の再投影位置で引く(1 フレーム遅れの標準トリック)。レイ 1 本につき 1 回 = resolve の各タップで繰り返さない。
    SsrHitRecord record;
    const float hitDepth = LoadDepth(hitPixel);
    const float3 hitWorld = ReconstructWorldUnjittered(hitUv, max(hitDepth, 1.0e-7));
    record.color = float4(0.0, 0.0, 0.0, confidence);
    record.world = float4(hitWorld, 0.0); // pdf 0 = 色なし(下で取れたら pdf を入れる)
    const float4 prevClip = mul(gSsr.prevViewProj, float4(hitWorld, 1.0));
    if (prevClip.w > 1.0e-4)
    {
        const float2 prevNdc = prevClip.xy / prevClip.w;
        const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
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

uint PackRay(int2 pixel, bool shared)
{
    return uint(pixel.x) | (uint(pixel.y) << 16) | (shared ? 0x80000000u : 0u);
}

/**
* 2×2 画素(スレッド 1 本)ごとの分類。要る画素(空でなく粗さ ≤ maxRoughness)のレイを一覧へ積み、要らない画素の
* ヒットレコードを空にする。粗い面で 4 画素が同じ平面なら 1 本を共有する(粗いローブは広く、resolve が近傍のレイを
* 粗さに比例した半径で再利用するので、隣の画素から飛ばしたレイとの差は見えない)。鏡に近い面は 1 画素 1 本
* (反射がそのまま見えるので全画素で解像する)。一覧への書き込み位置は wave 単位で 1 回の atomic で確保する。
*/
[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrClassify(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 screen = int2(int(gSsr.width), int(gSsr.height));
    const int2 quad = int2(dispatchThreadId.xy);
    const bool inside = all(quad * 2 < screen);
    RWTexture2D<float4> intersect = (DescriptorHandle<RWTexture2D<float4>>)gSsr.intersectUav;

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
            if (depth > 0.0 && roughness <= gSsr.maxRoughness)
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
        rayList.Store(slot * 4, PackRay(source, true));
        return;
    }
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        if ((needMask & (1u << k)) != 0)
        {
            rayList.Store(slot * 4, PackRay(quad * 2 + int2(int(k & 1u), int(k >> 1)), false));
            ++slot;
        }
    }
}

/** レイ数を初期化(0)。分類の atomic の前に 1 回。 */
[numthreads(1, 1, 1)]
[shader("compute")]
void CsSsrClearRays(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    RWByteAddressBuffer rayArgs = (DescriptorHandle<RWByteAddressBuffer>)gSsr.rayArgsUav;
    rayArgs.Store4(0, uint4(0, 0, 1, 1));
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
    const int2 pixel = int2(int(packed & 0xFFFFu), int((packed >> 16) & 0x7FFFu));
    const SsrHitRecord record = TraceRay(pixel);
    RWTexture2D<float4> colorOut = (DescriptorHandle<RWTexture2D<float4>>)gSsr.intersectUav;
    RWTexture2D<float4> worldOut = (DescriptorHandle<RWTexture2D<float4>>)gSsr.hitWorldUav;
    if ((packed & 0x80000000u) == 0)
    {
        colorOut[pixel] = record.color;
        worldOut[pixel] = record.world;
        return;
    }
    const int2 quadOrigin = (pixel / 2) * 2;
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        const int2 target = quadOrigin + int2(int(k & 1u), int(k >> 1)); // 共有は 4 画素とも画面内のときだけ(分類が保証)
        colorOut[target] = record.color;
        worldOut[target] = record.world;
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

    // サーフェス再投影(反射面自身の動き。映り込み内容の動きまでは追わない = 標準の妥協点)。
    // prevViewProj(unjittered)と揃えるため unjittered 空間で復元する。
    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const float2 uv = (float2(pixel) + 0.5) / screenSize;
    const float3 worldPos = ReconstructWorldUnjittered(uv, depth);
    const float4 prevClip = mul(gSsr.prevViewProj, float4(worldPos, 1.0));
    if (prevClip.w <= 1.0e-4)
    {
        output[pixel] = current;
        return;
    }
    const float2 prevNdc = prevClip.xy / prevClip.w;
    const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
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
