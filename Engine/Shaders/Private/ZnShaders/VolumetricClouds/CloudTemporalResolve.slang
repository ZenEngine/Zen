// 雲の時間再構成(Nubis Evolved 2022 p81 の同型: 低解像度マーチ 4x4 ブロック中 1 画素/フレームをフル解像度履歴へ合流)。
//   CsCloudTemporalResolve : 担当画素は今フレームのサンプルを履歴へ混合、非担当画素は再投影した履歴を通す。
//                            画素ごとの雲の代表距離も履歴として持ち(2022 p155: cloud attribute buffer の距離)、
//                            再投影とジオメトリ遮蔽判定に使う(ブロック代表レイの距離に依存しない)。
//   Vs/PsCloudComposite    : 蓄積結果を premultiplied alpha でシーンカラーへ合成する。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;
import ZnShaders.Scene.PerView;
import ZnShaders.VolumetricClouds.Common; // CloudSubPixelOffset
import ZnShaders.SkyAtmosphere.Common;    // gSkyLinearClampSampler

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
    const bool ownsPixel = all((pixel - lowPixel * divisor) == CloudSubPixelOffset(gCloudTemporalConstants.subPixelIndex, divisor));

    const float4 currentSample = current.Load(int3(lowPixel, 0));
    const float currentDistKm = distanceTex.Load(int3(lowPixel, 0)).x;
    float4 resolved = currentSample;
    float pixelDistKm = currentDistKm; // 担当画素は自分のレイの距離。非担当は履歴で置き換える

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
            const float histDistKm = distanceHistory.SampleLevel(gSkyLinearClampSampler, prevUv, 0.0).x;
            if (histDistKm < 0.0)
            {
                // 前フレームはジオメトリに遮蔽されていた画素(負 = 遮蔽マーカー)。履歴の色は雲ではなく 0 なので
                // 有効扱いすると、物体が退いた後も担当になるまで(最大 15 フレーム)黒い穴/尾が残る。無効にして
                // 今フレームの低解像度サンプルへフォールバックする。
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
            const float4 hist = history.SampleLevel(gSkyLinearClampSampler, prevUv, 0.0);
            if (ownsPixel)
            {
                // 分散クリップ(平均 ± γσ。min/max だと外れ値で毎フレーム値域が跳ねる)。
                float4 m1 = float4(0.0, 0.0, 0.0, 0.0);
                float4 m2 = float4(0.0, 0.0, 0.0, 0.0);
                const int2 maxPixel = int2(int((gCloudTemporalConstants.width + divisor - 1u) / divisor) - 1,
                    int((gCloudTemporalConstants.height + divisor - 1u) / divisor) - 1);
                [unroll] for (int dy = -1; dy <= 1; ++dy)
                {
                    [unroll] for (int dx = -1; dx <= 1; ++dx)
                    {
                        const int2 np = clamp(int2(lowPixel) + int2(dx, dy), int2(0, 0), maxPixel);
                        const float4 cur = current.Load(int3(np, 0));
                        m1 += cur;
                        m2 += cur * cur;
                    }
                }
                const float4 mean = m1 * (1.0 / 9.0);
                const float4 stddev = sqrt(max(m2 * (1.0 / 9.0) - mean * mean, 0.0));
                // 遠景(地平線帯)は最小ステップが 0.3km 級でフレームごとのジッタ差が大きく、4x4 の各位相が別フレームの
                // サンプルで確定するので、粒立ちが位相パターンとして履歴に固定される(計測: 位相ごとの平均が 136〜147)。
                // 距離に応じて (a) 今サンプルを 3x3 平均へ寄せ、(b) 履歴の重みを上げ、(c) 分散クリップを緩める。
                // 遠い雲は画素あたり数百 m で変化も遅いので、実解像度も応答も落ちない。
                const float farT = saturate((currentDistKm - gCloudTemporalConstants.farFilterStartKm)
                    / max(gCloudTemporalConstants.farFilterRangeKm, 1.0e-3));
                const float farWeight = farT * gCloudTemporalConstants.farFilterStrength;
                const float kGamma = lerp(1.25, 3.0, farWeight);
                const float4 histClamped = clamp(hist, mean - stddev * kGamma, mean + stddev * kGamma);
                // 平均は低解像度 3x3 のブロック平均ではなく、低解像度テクスチャを**この画素の位置で bilinear** に
                // 引いた値へ寄せる。ブロック平均だと 4x4 ブロック内の担当画素が同じ値に揃い、地平線帯(1 行ごとに
                // 距離が大きく変わる)で 4 行単位の横縞(ブロックノイズ)になる。bilinear なら画素ごとに連続。
                const float2 lowDims = float2(float((gCloudTemporalConstants.width + divisor - 1u) / divisor),
                    float((gCloudTemporalConstants.height + divisor - 1u) / divisor));
                const float2 lowUv = (float2(pixel) + 0.5) / (lowDims * float(divisor)); // 低解像度は切り上げ幅なので正規化はそれで
                const float4 smoothSample = current.SampleLevel(gSkyLinearClampSampler, lowUv, 0.0);
                const float4 filteredSample = lerp(currentSample, smoothSample, farWeight);
                // 担当画素は divisor² フレームに 1 回しか更新されないので、混合率はその回数ぶん累乗する。
                const float newWeight = (1.0 - pow(gCloudTemporalConstants.blendFactor, float(divisor * divisor)))
                    * lerp(1.0, 0.3, farWeight);
                resolved = lerp(histClamped, filteredSample, newWeight);
            }
            else
            {
                // 2022 p81: 新サンプルは担当画素だけ。非担当は再投影履歴をそのまま(隣レイを混ぜると解像度が落ちる)。
                resolved = hist;
            }
        }
        else if (!ownsPixel)
        {
            // 再投影不能(画面外から現れた画素): 低解像度の今フレームを **bilinear** で引いてフォールバック
            // (2015 p95 の低解像度バッファ代用)。ブロック代表値のままだとカメラ回転の先端に 4x4 のブロック帯が出る。
            const float2 lowDims = float2(float((gCloudTemporalConstants.width + divisor - 1u) / divisor),
                float((gCloudTemporalConstants.height + divisor - 1u) / divisor));
            const float2 lowUv = (float2(pixel) + 0.5) / (lowDims * float(divisor));
            resolved = current.SampleLevel(gSkyLinearClampSampler, lowUv, 0.0);
            pixelDistKm = currentDistKm;
        }
    }

    // ジオメトリ遮蔽(非担当画素): 自分の画素の雲距離より手前にジオメトリがあれば雲なしで確定する
    // (履歴の有無に関わらず。担当画素はマーチ側で深度を見ている)。
    if (!ownsPixel)
    {
        const float depth = depthTex.Load(int3(pixel, 0)).x;
        if (depth > 0.0)
        {
            const float geoDistWorld = length(GeometryPositionWs(uv, depth) - gViewParams.cameraWorldPos);
            const float geoDistKm = geoDistWorld * gCloudTemporalConstants.kmPerWorldUnit;
            if (geoDistKm <= pixelDistKm)
            {
                resolved = float4(0.0, 0.0, 0.0, 0.0);
                pixelDistKm = -geoDistKm; // 負 = 遮蔽による 0(次フレームの再投影で「雲の履歴」と誤認しない)
            }
        }
    }

    output[pixel] = resolved;
    distanceOutput[pixel] = float4(pixelDistKm, 0.0, 0.0, 0.0);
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
    return resolved.Load(int3(int2(input.position.xy), 0)); // premultiplied(SrcBlend=One, DestBlend=InvSrcAlpha)
}
