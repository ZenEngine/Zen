// 雲の時間再構成(Nubis Evolved 2022 p81 の同型: 低解像度マーチ 4x4 ブロック中 1 画素/フレームをフル解像度履歴へ合流)。
//   CsCloudTemporalResolve : 担当画素は今フレームのサンプルを履歴へ混合、非担当画素は再投影した履歴を通す。
//                            画素ごとの雲の代表距離も履歴として持ち(2022 p155: cloud attribute buffer の距離)、
//                            再投影とジオメトリ遮蔽判定に使う(ブロック代表レイの距離に依存しない)。
//   Vs/PsCloudComposite    : 蓄積結果を premultiplied alpha でシーンカラーへ合成する。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;
import ZnShaders.Scene.PerView;
import ZnShaders.VolumetricClouds.CloudMath; // CloudSubPixelOffset
import ZnShaders.SkyAtmosphere.Common;    // gSkyLinearClampSampler
import ZnShaders.Core.Sampling;            // SampleCatmullRom9(TAA と共有)

struct CloudTemporalPassConstants
{
    uint currentIndex;     // 今フレームの散乱(RGBA16F、低解像度)の SRV
    uint distanceIndex;    // 今フレームの代表距離(R16F, km、低解像度)の SRV
    uint historyIndex;     // 色履歴(前フレーム)の SRV(historyValid==0 のとき読まない)
    uint outputUavIndex;   // 色履歴(cur)の UAV

    uint resolvedIndex;    // 合成パス用: 蓄積結果の SRV
    uint historyValid;     // 0 = 履歴なし(初回/リサイズ/カメラカット)
    float blendFactor;     // 履歴の混合率(毎フレーム換算)
    uint width;

    uint height;
    float kmPerWorldUnit;
    uint resolutionDivisor;
    uint subPixelIndex;

    float3 windDeltaWorld; // 前フレームからの風の移流(ワールド単位)
    uint depthIndex;       // シーン深度(フル解像度・reverse-Z)

    uint distanceHistoryIndex;   // 画素ごとの代表距離履歴(前フレーム, R16F km)の SRV
    uint distanceOutputUavIndex; // 同(cur)の UAV
    float farFilterStartKm;      // 遠景の空間フィルタ開始距離(km)。遠い雲は 1 サンプル/画素の粒立ちが目立つので 3x3 平均へ寄せる
    float farFilterRangeKm;      // 開始距離から全強度までの距離(km)

    float farFilterStrength;     // 全強度時の 3x3 平均への混合率(0 = 無効)
    uint pad1;
    uint pad2;
    uint pad3;
};
ConstantBuffer<CloudTemporalPassConstants> gCloudTemporalConstants : register(b2);

// LinearClamp(s2)は SkyAtmosphere.Common の gSkyLinearClampSampler(単一宣言)を使う。

float3 GeometryPositionWs(float2 uv, float depth)
{
    return WorldPositionFromNdc(gViewParams.invViewProjUnjittered, UvToNdc(uv), depth);
}

// 低解像度(今フレーム)を bilinear で引く。ただし雲情報の無いブロック(距離が負 = 全画素ジオメトリ)は重み 0 にして
// 残りで正規化する(空の premultiplied 0 を混ぜると輪郭に暗い縁/ノイズ)。有効タップが無ければ valid=false。
// samplePos = 低解像度テクセル空間の連続座標(整数 = そのテクセルのレイ位置)。UV ではなくこの座標を
// 受けるのは、レイがテクセル中心ではなく毎フレーム変わるサブピクセル位置に飛ぶため。
float4 SampleCurrentValid(Texture2D<float4> current, Texture2D<float4> distanceTex, float2 samplePos, float2 lowDims, out bool valid, out float distKm)
{
    const float2 base = floor(samplePos);
    const float2 f = samplePos - base;
    const int2 maxPixel = int2(lowDims) - 1;
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    float dsum = 0.0;
    float wsum = 0.0;
    [unroll] for (int dy = 0; dy <= 1; ++dy)
    {
        [unroll] for (int dx = 0; dx <= 1; ++dx)
        {
            const int2 p = clamp(int2(base) + int2(dx, dy), int2(0, 0), maxPixel);
            const float w = (dx == 0 ? 1.0 - f.x : f.x) * (dy == 0 ? 1.0 - f.y : f.y);
            const float d = distanceTex.Load(int3(p, 0)).x;
            const float ok = (d > 0.0) ? 1.0 : 0.0;
            sum += current.Load(int3(p, 0)) * (w * ok);
            dsum += d * (w * ok);
            wsum += w * ok;
        }
    }
    valid = wsum > 1.0e-4;
    distKm = valid ? dsum / wsum : -1.0; // 有効タップの距離(自ブロックが情報なしでも隣の雲の距離で再投影できる)
    return valid ? sum / wsum : float4(0.0, 0.0, 0.0, 0.0);
}


float2 ReprojectPrevUv(float3 dirW, float distKm, out bool valid)
{
    const float distWorld = distKm / max(gCloudTemporalConstants.kmPerWorldUnit, 0.0000001);
    // 雲はサンプル位置 - 風オフセット(t) を読むので、今 worldPos に見える物質は前フレームには worldPos - 風×dt にあった。
    const float3 worldPos = gViewParams.cameraWorldPos + dirW * distWorld - gCloudTemporalConstants.windDeltaWorld;
    const float2 prevUv = UvFromWorldPosition(gViewParams.prevViewProj, worldPos, valid);
    valid = valid && all(prevUv >= 0.0) && all(prevUv <= 1.0);
    return prevUv;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudTemporalResolve(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= gCloudTemporalConstants.width || pixel.y >= gCloudTemporalConstants.height)
    {
        return; // 範囲内は必ず末尾で書く(履歴 cur は discard import)
    }

    Texture2D<float4> current = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.currentIndex;
    Texture2D<float4> distanceTex = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.distanceIndex;
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.depthIndex;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gCloudTemporalConstants.outputUavIndex;
    RWTexture2D<float4> distanceOutput = (DescriptorHandle<RWTexture2D<float4>>)gCloudTemporalConstants.distanceOutputUavIndex;

    const uint divisor = max(gCloudTemporalConstants.resolutionDivisor, 1u);
    const uint2 lowPixel = pixel / divisor;
    const float2 lowDims = float2(float((gCloudTemporalConstants.width + divisor - 1u) / divisor),
        float((gCloudTemporalConstants.height + divisor - 1u) / divisor));
    const uint2 subPixel = CloudSubPixelOffset(gCloudTemporalConstants.subPixelIndex, divisor);
    // 低解像度テクセル L のレイはブロック中心ではなく、フル解像度画素 L*divisor + subPixel の中心を通る
    // (subPixel はフレームごとに変わる)。ブロック中心にあるとして補間座標を作ると divisor=4 で
    // 軸あたり -1.0～+2.0 画素、しかもフレームごとに変化するずれになる。
    const float2 lowSamplePos = (float2(pixel) - float2(subPixel)) / float(divisor);

    const float4 currentSample = current.Load(int3(lowPixel, 0));
    const float currentDistKm = distanceTex.Load(int3(lowPixel, 0)).x;
    // ブロック全体がジオメトリ(距離が負)のフレームは雲情報が無いので、担当画素でも非担当と同じ扱い(履歴を通す)。
    // 履歴は「ジオメトリの裏にある雲層」も持ち続ける(遮蔽は合成で画素ごとに行う)ので、物体が退いた画素は
    // 即座に正しい雲になり、輪郭で 0 が混ざらない。
    const bool currentValid = currentDistKm > 0.0;
    const bool ownsPixel = currentValid
        && all((pixel - lowPixel * divisor) == subPixel);
    float4 resolved = currentSample;
    float pixelDistKm = currentValid ? currentDistKm : 10000.0; // 担当画素は自分のレイの距離。非担当は履歴で置き換える
    // 収束度(履歴 .y): 画面外から現れた画素は低解像度のフォールバック(1 レイ/ブロック)で埋まる。そのまま担当まで
    // 待つと、フレームごとに現れた帯が別のブロック値で固定され縦縞になる。収束度が 1 未満の非担当画素は毎フレーム
    // 今の低解像度 bilinear を混ぜ続け、8 フレームで 1 に達する(担当画素の確定は 1)。
    float confidence = 1.0;

    const float2 uv = (float2(pixel) + 0.5) / float2(gCloudTemporalConstants.width, gCloudTemporalConstants.height);
    const float3 dirW = CameraRayDirection(gViewParams.invViewProjUnjittered, uv);

    if (gCloudTemporalConstants.historyValid != 0)
    {
        Texture2D<float4> history = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.historyIndex;
        Texture2D<float4> distanceHistory = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.distanceHistoryIndex;

        bool valid;
        float2 prevUv = ReprojectPrevUv(dirW, pixelDistKm, valid);
        if (!ownsPixel && valid)
        {
            // 非担当画素: ブロック代表レイの距離で仮に再投影し、そこで読んだ「自分の画素の履歴距離」で
            // もう一度再投影する(近距離雲と遠景、山稜と雲の境界で 4x4 単位の穴/ハローを防ぐ)。
            // 距離履歴は最近傍で読む(雲の縁と空 10000km、遮蔽マーカー(負)が bilinear で混ざると意味の無い距離になる)。
            const float2 fullDims = float2(gCloudTemporalConstants.width, gCloudTemporalConstants.height);
            const int2 prevPixel = clamp(int2(prevUv * fullDims), int2(0, 0), int2(fullDims) - 1);
            const float2 histDist = distanceHistory.Load(int3(prevPixel, 0)).xy;
            const float histDistKm = histDist.x;
            confidence = histDist.y;
            if (histDistKm < 0.0)
            {
                // 前フレームは雲情報が無かった画素(負 = 情報なしマーカー: 全画素ジオメトリのブロックで履歴も無かった)。
                // 履歴の色は 0 なので有効扱いすると穴/尾になる。無効にして今フレームの低解像度サンプルへフォールバックする。
                valid = false;
            }
            else if (histDistKm > 0.0)
            {
                bool valid2;
                const float2 prevUv2 = ReprojectPrevUv(dirW, histDistKm, valid2);
                if (valid2)
                {
                    prevUv = prevUv2;
                    pixelDistKm = histDistKm;
                }
            }
        }
        if (valid)
        {
            const float2 texelSize = 1.0 / float2(gCloudTemporalConstants.width, gCloudTemporalConstants.height);
            // Catmull-Rom 9 タップ(Core.Sampling。TAA と共有)。bilinear だとカメラ移動中のサブピクセル再サンプルが毎フレーム
            // 積み重なって雲がぼやける(更新が 1/16 なので TAA より顕著)。
            const float4 hist = SampleCatmullRom9(history, gSkyLinearClampSampler, prevUv, texelSize);
            if (ownsPixel)
            {
                // 分散クリップ(平均 ± γσ。min/max だと外れ値で毎フレーム値域が跳ねる)。
                float4 m1 = float4(0.0, 0.0, 0.0, 0.0);
                float4 m2 = float4(0.0, 0.0, 0.0, 0.0);
                float n = 0.0;
                float4 tentSum = float4(0.0, 0.0, 0.0, 0.0); // 遠景の空間平滑化用(1-2-1 の山形。下の filteredSample)
                float tentWeight = 0.0;
                const int2 maxPixel = int2(lowDims) - 1;
                [unroll] for (int dy = -1; dy <= 1; ++dy)
                {
                    [unroll] for (int dx = -1; dx <= 1; ++dx)
                    {
                        const int2 np = clamp(int2(lowPixel) + int2(dx, dy), int2(0, 0), maxPixel);
                        const float neighborDistKm = distanceTex.Load(int3(np, 0)).x;
                        if (neighborDistKm <= 0.0)
                        {
                            continue; // 雲情報の無いブロック(全画素ジオメトリ)は統計に入れない
                        }
                        const float4 cur = current.Load(int3(np, 0));
                        m1 += cur;
                        m2 += cur * cur;
                        n += 1.0;
                        // 距離が大きく違う隣(雲の無いレイ = 無限遠、手前の雲)は混ぜない(地平線の際に暗い点が出る)。
                        const float tent = (abs(neighborDistKm - currentDistKm) < 0.5 * currentDistKm)
                            ? float((2 - abs(dx)) * (2 - abs(dy))) : 0.0;
                        tentSum += cur * tent;
                        tentWeight += tent;
                    }
                }
                const float4 mean = m1 / n; // 担当画素自身は有効なので n ≥ 1
                const float4 stddev = sqrt(max(m2 / n - mean * mean, 0.0));
                // 遠景(地平線帯)は最小ステップが 0.3km 級でフレームごとのジッタ差が大きく、4x4 の各位相が別フレームの
                // サンプルで確定するので、粒立ちが位相パターンとして履歴に固定される(計測: 位相ごとの平均が 136〜147)。
                // 距離に応じて (a) 今サンプルを 3x3 平均へ寄せ、(b) 履歴の重みを上げ、(c) 分散クリップを緩める。
                // 遠い雲は画素あたり数百 m で変化も遅いので、実解像度も応答も落ちない。
                const float farT = saturate((currentDistKm - gCloudTemporalConstants.farFilterStartKm)
                    / max(gCloudTemporalConstants.farFilterRangeKm, 1.0e-3));
                const float farWeight = farT * gCloudTemporalConstants.farFilterStrength;
                const float kGamma = lerp(1.25, 3.0, farWeight);
                const float4 histClamped = clamp(hist, mean - stddev * kGamma, mean + stddev * kGamma);
                // 今サンプルを、隣の低解像度サンプルとの 1-2-1 の山形平均へ寄せる。担当画素のレイは低解像度テクセルの
                // 位置そのもの(pixel = lowPixel × divisor + subPixel)なので、ここを「この画素の位置での bilinear」で
                // 引くと隣の重みが全部 0 になり、何も平滑化しない(以前の実装)。山形はこの画素自身のレイが中心になる。
                const float4 smoothSample = tentSum / tentWeight; // 自分自身は有効なので tentWeight ≥ 4
                const float4 filteredSample = lerp(currentSample, smoothSample, farWeight);
                // 担当画素は divisor² フレームに 1 回しか更新されないので、混合率はその回数ぶん累乗する。
                const float newWeight = (1.0 - pow(gCloudTemporalConstants.blendFactor, float(divisor * divisor)))
                    * lerp(1.0, 0.3, farWeight);
                resolved = lerp(histClamped, filteredSample, newWeight);
            }
            else
            {
                // 2022 p81: 新サンプルは担当画素だけ。非担当は再投影履歴をそのまま(隣レイを混ぜると解像度が落ちる)。
                // ただし収束度が 1 未満(フォールバック直後)の間は低解像度 bilinear を混ぜて縦縞を均す。
                resolved = hist;
                if (confidence < 1.0)
                {
                    bool smoothValid;
                    float smoothDistKm;
                    const float4 smoothC = SampleCurrentValid(current, distanceTex, lowSamplePos, lowDims, smoothValid, smoothDistKm);
                    if (smoothValid)
                    {
                        resolved = lerp(smoothC, hist, confidence);
                        confidence = min(confidence + 0.125, 1.0);
                    }
                }
            }
        }
        else if (!ownsPixel)
        {
            // 再投影不能(画面外から現れた画素 / 情報なしマーカー): 低解像度の今フレームを **bilinear** で引いてフォールバック
            // (2015 p95 の低解像度バッファ代用)。ブロック代表値のままだとカメラ回転の先端に 4x4 のブロック帯が出る。
            bool fallbackValid;
            float fallbackDistKm;
            resolved = SampleCurrentValid(current, distanceTex, lowSamplePos, lowDims, fallbackValid, fallbackDistKm);
            pixelDistKm = fallbackDistKm; // 有効タップの距離(周囲にも雲情報が無ければ負 = 「情報なし」)
            confidence = 0.0;
        }
    }
    else if (!ownsPixel)
    {
        // 履歴なし(初回/カット)の非担当画素: 有効な隣ブロックで埋める。情報が無ければマーカー。
        bool fallbackValid;
        float fallbackDistKm;
        resolved = SampleCurrentValid(current, distanceTex, lowSamplePos, lowDims, fallbackValid, fallbackDistKm);
        pixelDistKm = fallbackDistKm;
        confidence = 0.0;
    }
    if (ownsPixel)
    {
        confidence = 1.0;
    }
    // ジオメトリ遮蔽はここでは行わない(履歴には「ジオメトリの裏の雲層」を保持し、合成が画素ごとに深度で切る)。

    output[pixel] = resolved;
    distanceOutput[pixel] = float4(pixelDistKm, confidence, 0.0, 0.0);
}

[shader("vertex")]
FullscreenVsOut VsCloudComposite(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsCloudComposite(FullscreenVsOut input) : SV_Target0
{
    Texture2D<float4> resolved = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.resolvedIndex;
    Texture2D<float4> distanceTex = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.distanceIndex; // 蓄積距離(cur)
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.depthIndex;
    const int2 pixel = int2(input.position.xy);
    // 遮蔽は合成で画素ごとに: 自分の画素の雲距離より手前にジオメトリがあれば雲なし。履歴には雲層を残しておく
    // (物体が退いた画素が即座に正しい雲になる)。
    const float depth = depthTex.Load(int3(pixel, 0)).x;
    if (depth > 0.0)
    {
        const float2 uv = (float2(pixel) + 0.5) / float2(gCloudTemporalConstants.width, gCloudTemporalConstants.height);
        const float geoDistKm = length(GeometryPositionWs(uv, depth) - gViewParams.cameraWorldPos) * gCloudTemporalConstants.kmPerWorldUnit;
        const float cloudDistKm = distanceTex.Load(int3(pixel, 0)).x;
        if (cloudDistKm < 0.0 || geoDistKm <= cloudDistKm)
        {
            return float4(0.0, 0.0, 0.0, 0.0);
        }
    }
    return resolved.Load(int3(pixel, 0)); // premultiplied(SrcBlend=One, DestBlend=InvSrcAlpha)
}
