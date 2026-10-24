// **真 SDSM: カスケードフィットの GPU 化(遅延ゼロ)**。今フレームの深度リダクション(min/max)を
// そのまま同一フレームで消費し、カスケード行列一式を GPU バッファへ書く(CPU readback なし =
// 「可視レンジ急変の瞬間に古いレンジで描く」問題クラスが構造的に消える。原典 [Lauritzen 2011] SDSM の
// 本来形)。CPU 実装(ShadowCascadeFit.cpp FitCascades)の忠実移植 — 変更時は両方を一致させること
// (等価性は RendererTests の CPU/GPU 比較テストが凍結)。
//
// 出力バッファレイアウト(カスケード毎 256B・**256 アライン = レガシー packet の b1 root CBV を
// このブロックへ直接向ける**。VsShadowDepth は viewProj(offset 0)しか読まない):
//   +0   float4x4 viewProj(Matrix44f 互換 = 列 4 本連続)
//   +64  float texelWorldSize / +68 float split(この cascade の far 分割) / +72 float lodScale(=1/texel)
//   +76  float splitNear(この cascade の near 分割 = 前段の far。cascade 0 は rangeNear。ディザ帯域の基準)
//   +80  float4 planes[6](ライト空間フラスタム・法線内向き。**near(index4)は常時通過** =
//        パンケーキング整合。meshlet カリングが読む)
//   +176 予約
// カスケード 4 個(1024B)の後ろにヒステリシス状態(+1024: smoothedMin/Max/valid)。

struct ShadowCascadeFitConstants
{
    float3 cameraPosition;
    float nearPlane;
    float3 cameraForward;
    float tanHalfFovX;
    float3 cameraRight;
    float tanHalfFovY;
    float3 cameraUp;
    float farPlane;          // シャドウ距離(ガードカスケードの guardFar)
    float3 lightDirection;   // 光の進行方向(正規化済みを渡す)
    float splitLambda;

    float casterMargin;
    float resolution;        // カスケード 1 枚の解像度
    uint minMaxSrv;          // 深度リダクション結果([0]=minBits, [4]=maxBits)。今フレームの深度
    uint fitUav;             // 出力(上記レイアウト)

    uint resetHistory;       // 1 = ヒステリシス状態を無視して上書き(バッファ生成フレーム = 中身は未定義)
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<ShadowCascadeFitConstants> gCascadeFit : register(b2);

static const uint kCascadeCount = 4;
static const uint kCascadeBlockBytes = 256;
static const uint kStateOffsetBytes = kCascadeCount * kCascadeBlockBytes; // ヒステリシス状態

// フィットは軽い直列計算(4 カスケード×球フィット)なので 1 スレッドで実行する。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsShadowCascadeFit()
{
    RWByteAddressBuffer fit = (DescriptorHandle<RWByteAddressBuffer>)gCascadeFit.fitUav;
    ByteAddressBuffer minMax = (DescriptorHandle<ByteAddressBuffer>)gCascadeFit.minMaxSrv;

    // ---- 可視レンジ(reverse-Z: view 距離 = near/depth)。CPU 版 TryReadVisibleRange と同じ規約。 ----
    const float nearPlane = gCascadeFit.nearPlane;
    const float farPlane = gCascadeFit.farPlane;
    float rangeNear = nearPlane;
    float rangeFar = farPlane;
    {
        const uint minBits = minMax.Load(0);
        const uint maxBits = minMax.Load(4);
        float smoothedMin = asfloat(fit.Load(kStateOffsetBytes + 0));
        float smoothedMax = asfloat(fit.Load(kStateOffsetBytes + 4));
        // 生成フレームはバッファ中身が未定義 = 状態を信用しない(resetHistory で上書きから開始)。
        const bool rangeValid = gCascadeFit.resetHistory == 0 && fit.Load(kStateOffsetBytes + 8) != 0;
        // maxBits==0 / min が初期値 = ジオメトリ無し → 全レンジ(ヒステリシス状態は温存)。
        if (maxBits != 0 && minBits != 0x7F7FFFFF)
        {
            const float minDepth = asfloat(minBits);
            const float maxDepth = asfloat(maxBits);
            if (minDepth > 0.0 && maxDepth > 0.0)
            {
                float visibleMin = nearPlane / maxDepth;
                float visibleMax = nearPlane / minDepth;
                // ヒステリシス: 拡大は即時・縮小は 10%/frame(CPU 版と同一)。
                if (rangeValid)
                {
                    visibleMin = min(visibleMin, smoothedMin * 1.10);
                    visibleMax = max(visibleMax, smoothedMax * 0.90);
                }
                fit.Store(kStateOffsetBytes + 0, asuint(visibleMin));
                fit.Store(kStateOffsetBytes + 4, asuint(visibleMax));
                fit.Store(kStateOffsetBytes + 8, 1);

                // 指数ステップ(×1.2)量子化(テクセルスナップと併せたレンジ安定化。CPU 版と同一)。
                const float step = log(1.2);
                visibleMin = exp(floor(log(max(visibleMin, nearPlane)) / step) * step);
                visibleMax = exp(ceil(log(max(visibleMax, visibleMin)) / step) * step);
                rangeNear = max(visibleMin, nearPlane);
                rangeFar = min(max(visibleMax, rangeNear * 1.5), farPlane);
                if (rangeFar <= rangeNear)
                {
                    rangeNear = nearPlane;
                    rangeFar = farPlane; // クランプ衝突のフォールバック
                }
            }
        }
    }

    // ---- ライトの正規直交基底(CPU 版と同一のシード規則)。 ----
    const float3 lightForward = gCascadeFit.lightDirection;
    const float3 seed = (abs(lightForward.y) > 0.99) ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0);
    const float3 lightRight = normalize(cross(lightForward, seed)); // right × up = back(右手系。CPU 版と同じ)
    const float3 lightUp = cross(lightRight, lightForward);

    // ---- practical split + ガードカスケード(最終段 = [rangeFar, farPlane])。CPU 版と同一。 ----
    const bool useGuard = farPlane > rangeFar * 1.001;
    const uint fittedCount = useGuard ? kCascadeCount - 1 : kCascadeCount;
    float splits[kCascadeCount + 1];
    splits[0] = rangeNear;
    for (uint i = 1; i <= fittedCount; ++i)
    {
        const float t = float(i) / float(fittedCount);
        const float logSplit = rangeNear * pow(rangeFar / rangeNear, t);
        const float uniformSplit = rangeNear + (rangeFar - rangeNear) * t;
        splits[i] = gCascadeFit.splitLambda * logSplit + (1.0 - gCascadeFit.splitLambda) * uniformSplit;
    }
    if (useGuard)
    {
        splits[kCascadeCount] = farPlane;
    }

    const float tanHalfX = gCascadeFit.tanHalfFovX;
    const float tanHalfY = gCascadeFit.tanHalfFovY;
    const float k2 = tanHalfX * tanHalfX + tanHalfY * tanHalfY;

    for (uint cascade = 0; cascade < kCascadeCount; ++cascade)
    {
        const float sliceNear = splits[cascade];
        const float sliceFar = splits[cascade + 1];

        // ---- スライスのバウンディングスフィア(CPU 版と同一の式)。 ----
        const float centerZ = clamp(0.5 * (sliceNear + sliceFar) * (1.0 + k2), sliceNear, sliceFar);
        const float3 centerRaw = gCascadeFit.cameraPosition + gCascadeFit.cameraForward * centerZ;
        float radius = 0.0;
        for (uint corner = 0; corner < 8; ++corner)
        {
            const float d = (corner & 4u) != 0 ? sliceFar : sliceNear;
            const float sx = (corner & 1u) != 0 ? 1.0 : -1.0;
            const float sy = (corner & 2u) != 0 ? 1.0 : -1.0;
            const float3 pointWorld = gCascadeFit.cameraPosition + gCascadeFit.cameraForward * d
                + gCascadeFit.cameraRight * (sx * d * tanHalfX) + gCascadeFit.cameraUp * (sy * d * tanHalfY);
            radius = max(radius, length(pointWorld - centerRaw));
        }
        radius = ceil(radius * 16.0) / 16.0;

        // ---- テクセルスナップ(ライト基底 XY をテクセルグリッドへ)。 ----
        const float texelWorldSize = (2.0 * radius) / gCascadeFit.resolution;
        float3 center = centerRaw;
        {
            const float cx = dot(lightRight, center);
            const float cy = dot(lightUp, center);
            const float snappedX = floor(cx / texelWorldSize) * texelWorldSize;
            const float snappedY = floor(cy / texelWorldSize) * texelWorldSize;
            center += lightRight * (snappedX - cx) + lightUp * (snappedY - cy);
        }

        // ---- viewProj = ortho(標準 Z) × lightView。列を直接合成し Matrix44f レイアウトで書く。 ----
        const float3 eye = center - lightForward * (radius + gCascadeFit.casterMargin);
        const float farZ = 2.0 * radius + gCascadeFit.casterMargin;
        const float3 lightBack = -lightForward;
        // view の列 c(= 基底成分)へ ortho 対角(1/r, 1/r, -1/farZ, 1)を掛けるだけで合成が済む。
        const uint blockOffset = cascade * kCascadeBlockBytes;
        for (uint c = 0; c < 3; ++c)
        {
            // world 軸 c に対する view 列 = (right[c], up[c], back[c])。ortho 対角を掛けて合成列に。
            const float3 basis = float3(
                c == 0 ? lightRight.x : (c == 1 ? lightRight.y : lightRight.z),
                c == 0 ? lightUp.x : (c == 1 ? lightUp.y : lightUp.z),
                c == 0 ? lightBack.x : (c == 1 ? lightBack.y : lightBack.z));
            fit.Store4(blockOffset + c * 16, uint4(
                asuint(basis.x / radius), asuint(basis.y / radius), asuint(-basis.z / farZ), asuint(0.0)));
        }
        const float3 translate = float3(-dot(lightRight, eye), -dot(lightUp, eye), -dot(lightBack, eye));
        fit.Store4(blockOffset + 48, uint4(
            asuint(translate.x / radius), asuint(translate.y / radius), asuint(-translate.z / farZ), asuint(1.0)));

        // ---- 付随データ(texel / split / lodScale)。 ----
        fit.Store(blockOffset + 64, asuint(texelWorldSize));
        fit.Store(blockOffset + 68, asuint(splits[cascade + 1]));
        fit.Store(blockOffset + 72, asuint(1.0 / texelWorldSize));
        fit.Store(blockOffset + 76, asuint(splits[cascade]));

        // ---- ライト空間フラスタム平面(法線内向き・world 空間)。行列抽出でなく幾何から直構築。 ----
        // 側面 4 枚 = スナップ済み中心 ± radius、far = eye + forward·farZ。**near は常時通過**
        // (パンケーキング整合 = BuildMeshletShadowFrustumPlanes と同じ契約)。
        fit.Store4(blockOffset + 80 + 0 * 16, uint4(asuint(-lightRight.x), asuint(-lightRight.y), asuint(-lightRight.z),
            asuint(dot(lightRight, center) + radius)));
        fit.Store4(blockOffset + 80 + 1 * 16, uint4(asuint(lightRight.x), asuint(lightRight.y), asuint(lightRight.z),
            asuint(radius - dot(lightRight, center))));
        fit.Store4(blockOffset + 80 + 2 * 16, uint4(asuint(-lightUp.x), asuint(-lightUp.y), asuint(-lightUp.z),
            asuint(dot(lightUp, center) + radius)));
        fit.Store4(blockOffset + 80 + 3 * 16, uint4(asuint(lightUp.x), asuint(lightUp.y), asuint(lightUp.z),
            asuint(radius - dot(lightUp, center))));
        fit.Store4(blockOffset + 80 + 4 * 16, uint4(asuint(0.0), asuint(0.0), asuint(0.0), asuint(1.0e30))); // near = 常時通過
        fit.Store4(blockOffset + 80 + 5 * 16, uint4(asuint(-lightForward.x), asuint(-lightForward.y), asuint(-lightForward.z),
            asuint(dot(lightForward, eye) + farZ)));
    }
}
