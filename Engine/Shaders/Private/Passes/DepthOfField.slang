// **被写界深度(DOF)**(Docs/Design/PostProcessDofMotionBlur.md)。scatter-as-gather の半解像度 2 層(near/far)+
// 輝点 scatter のハイブリッド。
//   CsDofScatterClear : 輝点スプライトの間接 draw 引数を初期化
//   CsDofSetup        : 物理カメラ(焦点距離 f・F 値 N・センサー幅・合焦距離 S)から符号付き CoC(px。負 = 手前)を出し、
//                       色と CoC を半解像度へ(CoC 重み付きの 2×2 縮小 = 前景/背景の混入を抑える)。
//                       輝度が閾値を超える画素は「閾値以下の分」だけ gather に残し、残差を**スプライト**として積む
//   CsDofTileMax      : 8×8 半解像度タイルの (最大 near CoC, 最大 far CoC)
//   CsDofTileDilate   : 3×3 タイル膨張(近景の散乱半径をタイル全体へ広げる = scatter を gather で近似する要)
//   CsDofGather       : 3 リング 48 タップ。**絞り羽根の多角形**と**口径食**(画面端で猫目)をカーネル形状に反映。
//                       far は自 CoC 半径で「サンプルの CoC ≥ 距離」を重みに、near はタイルの最大 near CoC 半径で
//                       同様に集め、被覆(alpha)も出す。IGN はフレームで位相を回す(テンポラル蓄積が均す)
//   VsDofScatter/Ps   : 輝点スプライト(残差 × ボケ形状 / 面積)を far/near の 2 枚へ加算描画(間接 draw)
//   CsDofTemporal     : far/near 層の時間蓄積(velocity or カメラ再投影 + 3×3 クランプ)
//   CsDofComposite    : 全解像度で sharp → far(CoC でブレンド)→ near(被覆で上書き)+ scatter 加算。
//                       |CoC| が小さい領域(slight out of focus)は**全解像度の小 gather** で再結合し、
//                       半解像度層の階段を出さない。**薄い物体レイヤー**(髪等: 被覆率 + 深度。任意入力)は自分の
//                       深度で CoC を決め、被覆率で合成に混ぜる = 深度 1 個/画素の前提を壊さない
// 参照: Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare", SIGGRAPH 2014 /
//       Abadie, "A Life of a Bokeh", SIGGRAPH 2018。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.View;
import ZnShaders.Core.Math;     // PI / TWO_PI(正典)
import ZnShaders.Core.Color;    // Luminance(正典)
import ZnShaders.Core.Sampling; // InterleavedGradientNoise(正典)

struct DepthOfFieldConstants
{
    uint colorSrv;        // Setup: 全解像度 HDR / Composite: 同左
    uint depthSrv;        // 全解像度 reverse-Z 深度
    uint thinLayerSrv;    // 薄い物体レイヤー RG16F (被覆率, reverse-Z 深度)。0xFFFFFFFF = 無し
    uint halfColorUav;    // Setup 出力: 半解像度 RGBA16F(rgb 色, a 未使用)

    uint halfCocUav;      // Setup 出力: 半解像度 R16F 符号付き CoC(半解像度 px)
    uint halfColorSrv;    // Gather 入力
    uint halfCocSrv;      // Gather / Composite 入力
    uint tileUav;         // TileMax 出力: RG16F (max near, max far)

    uint tileSrv;         // Dilate 入力 / Gather 入力(膨張後)
    uint tileDilatedUav;  // Dilate 出力
    uint farUav;          // Gather 出力: far RGBA16F(rgb, blend)
    uint nearUav;         // Gather 出力: near RGBA16F(rgb, coverage)

    uint farSrv;          // Temporal / Composite 入力
    uint nearSrv;
    uint outputUav;       // Composite 出力(全解像度 RGBA16F)
    uint width;           // 全解像度

    uint height;
    uint halfWidth;
    uint halfHeight;
    uint tileCountX;

    uint tileCountY;
    float cameraNear;     // depth → viewZ(near/depth)
    float focusDistance;  // S(m)
    float cocScale;       // CoC(px) = cocScale · |d − S| / d(全解像度 px。A·f/(S−f) · width/sensorWidth)

    float maxCocPixels;   // 全解像度 px 上限
    float debugView;      // 0 通常 / 1 CoC 可視化
    float bladeCount;     // 絞り羽根(0 or <3 = 円)
    float bladeRotation;  // 羽根の回転(rad)

    float vignetteStrength; // 口径食(0 = なし。1 で画面端のボケが半分欠ける)
    float scatterThreshold; // 輝点 scatter の輝度閾値(0 = scatter なし)
    uint spriteListUav;     // Setup 出力: スプライト配列(raw、32B/個)
    uint spriteArgsUav;     // 間接 draw 引数 {6, count, 0, 0}

    uint spriteListSrv;     // Scatter VS 入力
    uint maxSprites;
    uint velocitySrv;       // Temporal: RG16F UV 差(0xFFFFFFFF = なし → カメラ再投影のみ)
    uint historyFarSrv;     // Temporal: 前フレーム far

    uint historyNearSrv;    // Temporal: 前フレーム near
    uint temporalFarUav;    // Temporal 出力(履歴 cur)
    uint temporalNearUav;
    float temporalBlend;    // 履歴の重み(0 = 蓄積なし)

    uint frameIndex;        // IGN の位相
    float historyValid;     // 0 = 初回(履歴を読まない)
    uint scatterFarSrv;     // Composite: 輝点 scatter の far 層(0xFFFFFFFF = なし)
    uint scatterNearSrv;
};
ConstantBuffer<DepthOfFieldConstants> gDof : register(b2);

SamplerState gDofPointClamp : register(s0);
SamplerState gDofLinearClamp : register(s2);

static const uint kDofTileSize = 8; // 半解像度 px
static const float kDofSlightCocBegin = 4.0; // 全解像度 px。これ未満は全解像度の小 gather で再結合
static const float kDofSlightCocEnd = 6.0;

// 符号付き CoC(全解像度 px)。負 = 合焦面より手前(near)、正 = 奥(far)。
float DofCocFromDepth(float depth)
{
    const float viewZ = depth > 0.0 ? gDof.cameraNear / depth : 1e6;
    const float coc = gDof.cocScale * (viewZ - gDof.focusDistance) / max(viewZ, 1e-3);
    return clamp(coc, -gDof.maxCocPixels, gDof.maxCocPixels);
}

// 薄い物体レイヤー込みの CoC(被覆率で自分の深度の CoC へ寄せる)。
float DofCocAt(float2 uv)
{
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gDof.depthSrv;
    float coc = DofCocFromDepth(depthTex.SampleLevel(gDofPointClamp, uv, 0.0));
    if (gDof.thinLayerSrv != 0xFFFFFFFFu)
    {
        Texture2D<float2> thin = (DescriptorHandle<Texture2D<float2>>)gDof.thinLayerSrv;
        const float2 t = thin.SampleLevel(gDofPointClamp, uv, 0.0);
        if (t.x > 0.0)
        {
            coc = lerp(coc, DofCocFromDepth(t.y), saturate(t.x));
        }
    }
    return coc;
}

// interleaved gradient noise(Jimenez 2014)。フレームで位相を回す(temporalBlend > 0 のとき)。
float DofNoise(uint2 px)
{
    return gDof.temporalBlend > 0.0 ? InterleavedGradientNoise(float2(px), gDof.frameIndex) : InterleavedGradientNoise(float2(px));
}

// ---- ボケ形状 ----
// 絞り羽根の正多角形: 角度 angle における境界半径(外接円 = 1、内接円 = cos(π/n))。<3 は円。
float DofPolygonRadius(float angle)
{
    const float n = gDof.bladeCount;
    if (n < 3.0)
    {
        return 1.0;
    }
    const float seg = 2.0 * PI / n;
    float a = angle - gDof.bladeRotation;
    a -= floor(a / seg) * seg;      // [0, seg)
    return cos(PI / n) / max(cos(a - seg * 0.5), 1e-3);
}
// 単位円ボケの面積比(円 = π・正 n 角形 = (n/2)·sin(2π/n))。scatter の正規化用。
float DofBokehArea()
{
    const float n = gDof.bladeCount;
    return n < 3.0 ? PI : 0.5 * n * sin(2.0 * PI / n);
}
// 口径食: 画面中心からの方向に比例したオフセット円で絞り像を切る(cat-eye)。
float2 DofVignetteOffset(float2 uv)
{
    return (uv - 0.5) * 2.0 * gDof.vignetteStrength;
}
// 単位円上の正規化オフセット p がボケ形状の内側か(多角形 ∧ 口径食)。
bool DofInsideBokeh(float2 p, float2 vignette)
{
    const float len = length(p);
    if (len < 1e-4)
    {
        return true;
    }
    if (len > DofPolygonRadius(atan2(p.y, p.x)))
    {
        return false;
    }
    return length(p + vignette) <= 1.0;
}

// ---- 0. Scatter 引数の初期化 ----
[numthreads(1, 1, 1)]
[shader("compute")]
void CsDofScatterClear(uint3 dtid : SV_DispatchThreadID)
{
    RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gDof.spriteArgsUav;
    args.Store4(0, uint4(6, 0, 0, 0)); // VertexCountPerInstance, InstanceCount, StartVertex, StartInstance
}

// ---- 1. Setup: 半解像度の色と CoC(+ 輝点の残差をスプライトへ)----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsDofSetup(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDof.halfWidth || dtid.y >= gDof.halfHeight)
    {
        return;
    }
    Texture2D<float4> color = (DescriptorHandle<Texture2D<float4>>)gDof.colorSrv;
    RWTexture2D<float4> halfColor = (DescriptorHandle<RWTexture2D<float4>>)gDof.halfColorUav;
    RWTexture2D<float> halfCoc = (DescriptorHandle<RWTexture2D<float>>)gDof.halfCocUav;
    const float2 invSize = 1.0 / float2(gDof.width, gDof.height);
    // 2×2 の全解像度画素。CoC は |CoC| が最大のもの(近景の散乱を落とさない)、色は CoC の近さで重み付け
    // (前景と背景の混色 = ハローを抑える)。
    float cocs[4];
    float3 colors[4];
    float maxAbs = 0.0;
    float cocPick = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const uint2 px = dtid.xy * 2 + uint2(i & 1, i >> 1);
        const float2 uv = (float2(px) + 0.5) * invSize;
        cocs[i] = DofCocAt(uv);
        colors[i] = color.SampleLevel(gDofPointClamp, uv, 0.0).rgb;
        if (abs(cocs[i]) > maxAbs)
        {
            maxAbs = abs(cocs[i]);
            cocPick = cocs[i];
        }
    }
    float3 sum = 0.0;
    float wsum = 0.0;
    [unroll]
    for (uint j = 0; j < 4; ++j)
    {
        const float w = 1.0 / (1.0 + abs(cocs[j] - cocPick));
        sum += colors[j] * w;
        wsum += w;
    }
    float3 result = sum / max(wsum, 1e-4);
    const float cocHalf = cocPick * 0.5; // 半解像度 px へ

    // ---- 輝点 scatter: 閾値を超える分は gather から外し、スプライトへ(ボケ形状が正確に出る)。 ----
    if (gDof.scatterThreshold > 0.0 && abs(cocHalf) >= 1.5)
    {
        const float luma = Luminance(result);
        if (luma > gDof.scatterThreshold)
        {
            const float keep = gDof.scatterThreshold / luma;
            const float3 residual = result * (1.0 - keep);
            result *= keep;
            RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gDof.spriteArgsUav;
            uint index;
            args.InterlockedAdd(4, 1u, index);
            if (index < gDof.maxSprites)
            {
                RWByteAddressBuffer sprites = (DescriptorHandle<RWByteAddressBuffer>)gDof.spriteListUav;
                const float2 center = float2(dtid.xy) + 0.5;
                sprites.Store4(index * 32, asuint(float4(center, cocHalf, 0.0)));
                sprites.Store4(index * 32 + 16, asuint(float4(residual, 0.0)));
            }
            else
            {
                args.InterlockedMin(4, gDof.maxSprites); // 上限。溢れた分の残差は捨てる(暗くなるだけ)
            }
        }
    }
    halfColor[dtid.xy] = float4(result, 1.0);
    halfCoc[dtid.xy] = cocHalf;
}

// ---- 2. TileMax: (max near, max far) 半解像度 px ----
groupshared float2 gsDofTileMax[16]; // wave ごとの部分最大(64 スレッド / 最小 wave 幅 4)

[numthreads(8, 8, 1)]
[shader("compute")]
void CsDofTileMax(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint gindex : SV_GroupIndex)
{
    Texture2D<float> halfCoc = (DescriptorHandle<Texture2D<float>>)gDof.halfCocSrv;
    const uint2 px = gid.xy * kDofTileSize + gtid.xy;
    float coc = 0.0;
    if (px.x < gDof.halfWidth && px.y < gDof.halfHeight)
    {
        coc = halfCoc[px];
    }
    // group 内の最大値(near = 負の最小、far = 正の最大)。wave 縮約 → groupshared で wave 間統合。
    const float nearMax = WaveActiveMax(max(-coc, 0.0));
    const float farMax = WaveActiveMax(max(coc, 0.0));
    const uint laneCount = WaveGetLaneCount();
    const uint waveIndex = gindex / laneCount;
    if (WaveIsFirstLane())
    {
        gsDofTileMax[waveIndex] = float2(nearMax, farMax);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gindex == 0)
    {
        const uint waveCount = (kDofTileSize * kDofTileSize + laneCount - 1) / laneCount;
        float2 result = 0.0;
        for (uint i = 0; i < waveCount; ++i)
        {
            result = max(result, gsDofTileMax[i]);
        }
        RWTexture2D<float2> tile = (DescriptorHandle<RWTexture2D<float2>>)gDof.tileUav;
        tile[gid.xy] = result;
    }
}

// ---- 3. 3×3 タイル膨張 ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsDofTileDilate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDof.tileCountX || dtid.y >= gDof.tileCountY)
    {
        return;
    }
    Texture2D<float2> tile = (DescriptorHandle<Texture2D<float2>>)gDof.tileSrv;
    RWTexture2D<float2> dilated = (DescriptorHandle<RWTexture2D<float2>>)gDof.tileDilatedUav;
    float2 result = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 p = clamp(int2(dtid.xy) + int2(x, y), int2(0, 0), int2(gDof.tileCountX - 1, gDof.tileCountY - 1));
            result = max(result, tile[p]);
        }
    }
    dilated[dtid.xy] = result;
}

// ---- 4. Gather: near/far の 2 層 ----
static const uint kDofRingCount = 3;
static const uint kDofRingTaps[3] = { 8, 16, 24 };

// 半径 radius の 3 リング上でサンプルし、「サンプルの CoC ≥ 距離」を重みに(scatter-as-gather)。
// カーネルは絞り多角形に沿わせ、口径食の外は捨てる。
// near: 半径 = タイル最大 near CoC、対象 = 手前の(負の)CoC / far: 半径 = 自 CoC、対象 = 奥の(正の)CoC。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsDofGather(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDof.halfWidth || dtid.y >= gDof.halfHeight)
    {
        return;
    }
    Texture2D<float4> halfColor = (DescriptorHandle<Texture2D<float4>>)gDof.halfColorSrv;
    Texture2D<float> halfCoc = (DescriptorHandle<Texture2D<float>>)gDof.halfCocSrv;
    Texture2D<float2> tile = (DescriptorHandle<Texture2D<float2>>)gDof.tileSrv; // 膨張後
    RWTexture2D<float4> farOut = (DescriptorHandle<RWTexture2D<float4>>)gDof.farUav;
    RWTexture2D<float4> nearOut = (DescriptorHandle<RWTexture2D<float4>>)gDof.nearUav;

    const float2 invSize = 1.0 / float2(gDof.halfWidth, gDof.halfHeight);
    const float2 uv = (float2(dtid.xy) + 0.5) * invSize;
    const float centerCoc = halfCoc[dtid.xy];
    const float2 tileMax = tile[dtid.xy / kDofTileSize];
    const float farRadius = max(centerCoc, 0.0);
    const float nearRadius = tileMax.x;
    const float3 centerColor = halfColor[dtid.xy].rgb;
    const float2 vignette = DofVignetteOffset(uv);

    const float rotation = DofNoise(dtid.xy) * TWO_PI;

    float3 farSum = centerColor;
    float farWeight = 1.0;
    float3 nearSum = 0.0;
    float nearWeight = 0.0;
    float nearCoverage = 0.0;
    float nearCount = 0.0;
    const float maxRadius = max(farRadius, nearRadius);
    if (maxRadius > 0.5)
    {
        for (uint ring = 0; ring < kDofRingCount; ++ring)
        {
            const float ringFrac = float(ring + 1) / float(kDofRingCount);
            const uint taps = kDofRingTaps[ring];
            for (uint t = 0; t < taps; ++t)
            {
                const float angle = rotation + TWO_PI * (float(t) + 0.5) / float(taps);
                const float2 dir = float2(cos(angle), sin(angle));
                // ボケ形状: 多角形境界までを半径 1 として配置し、口径食の外は捨てる。
                const float polyR = DofPolygonRadius(angle);
                const float2 p = dir * ringFrac * polyR; // 単位円上の正規化位置
                if (length(p + vignette) > 1.0)
                {
                    continue;
                }
                // ---- far ----
                if (farRadius > 0.5)
                {
                    const float dist = ringFrac * polyR * farRadius;
                    const float2 suv = uv + dir * dist * invSize;
                    const float sCoc = halfCoc.SampleLevel(gDofPointClamp, suv, 0.0);
                    // 奥のサンプルだけ、かつその CoC が距離以上なら寄与(手前の鮮明な物体は背景へ滲まない)。
                    const float w = saturate(sCoc - dist + 1.0) * (sCoc > 0.0 ? 1.0 : 0.0);
                    farSum += halfColor.SampleLevel(gDofLinearClamp, suv, 0.0).rgb * w;
                    farWeight += w;
                }
                // ---- near ----
                if (nearRadius > 0.5)
                {
                    const float dist = ringFrac * polyR * nearRadius;
                    const float2 suv = uv + dir * dist * invSize;
                    const float sCoc = halfCoc.SampleLevel(gDofPointClamp, suv, 0.0);
                    const float sNear = max(-sCoc, 0.0);
                    const float w = saturate(sNear - dist + 1.0);
                    nearSum += halfColor.SampleLevel(gDofLinearClamp, suv, 0.0).rgb * w;
                    nearWeight += w;
                    nearCoverage += w;
                    nearCount += 1.0;
                }
            }
        }
    }
    const float farBlend = saturate(farRadius - 0.5); // 0.5px 未満はシャープのまま
    farOut[dtid.xy] = float4(farSum / max(farWeight, 1e-4), saturate(farBlend));
    // near の被覆 = 手前の CoC を持つサンプルの割合(中心自身も加える)。
    const float centerNear = max(-centerCoc, 0.0);
    nearSum += centerColor * saturate(centerNear);
    nearWeight += saturate(centerNear);
    nearCoverage += saturate(centerNear);
    nearCount += 1.0;
    const float coverage = nearCount > 0.0 ? saturate(nearCoverage / nearCount * 2.0) : 0.0;
    nearOut[dtid.xy] = float4(nearWeight > 1e-4 ? nearSum / nearWeight : centerColor, coverage);
}

// ---- 5. 輝点 scatter(間接 draw。スプライト = 残差 × ボケ形状 / 面積)----
struct DofScatterVsOut
{
    float4 position : SV_Position;
    float2 local : TEXCOORD0;                   // 単位円上の正規化位置
    nointerpolation float4 colorArea : TEXCOORD1; // rgb 残差 / a = 面積(半解像度 px²)
    nointerpolation float3 vignetteAndSign : TEXCOORD2; // xy 口径食オフセット / z = CoC 符号(+far −near)
};

[shader("vertex")]
DofScatterVsOut VsDofScatter(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer sprites = (DescriptorHandle<ByteAddressBuffer>)gDof.spriteListSrv;
    const float4 posCoc = asfloat(sprites.Load4(instanceId * 32));
    const float4 color = asfloat(sprites.Load4(instanceId * 32 + 16));
    static const float2 kCorners[6] = {
        float2(-1, -1), float2(1, -1), float2(1, 1),
        float2(-1, -1), float2(1, 1), float2(-1, 1),
    };
    const float2 corner = kCorners[vertexId];
    const float radius = abs(posCoc.z) + 0.5; // 半解像度 px。0.5 = 縁のカバー
    const float2 pixel = posCoc.xy + corner * radius;
    const float2 uv = pixel / float2(gDof.halfWidth, gDof.halfHeight);
    DofScatterVsOut o;
    o.position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.local = corner * radius / max(abs(posCoc.z), 1e-3);
    const float area = DofBokehArea() * posCoc.z * posCoc.z;
    o.colorArea = float4(color.rgb, max(area, 1.0));
    o.vignetteAndSign = float3(DofVignetteOffset(posCoc.xy / float2(gDof.halfWidth, gDof.halfHeight)), posCoc.z >= 0.0 ? 1.0 : -1.0);
    return o;
}

struct DofScatterPsOut
{
    float4 farLayer : SV_Target0;
    float4 nearLayer : SV_Target1;
};

[shader("pixel")]
DofScatterPsOut PsDofScatter(DofScatterVsOut input)
{
    DofScatterPsOut o;
    o.farLayer = 0.0;
    o.nearLayer = 0.0;
    if (!DofInsideBokeh(input.local, input.vignetteAndSign.xy))
    {
        discard;
    }
    const float4 value = float4(input.colorArea.rgb / input.colorArea.a, 1.0);
    if (input.vignetteAndSign.z >= 0.0)
    {
        o.farLayer = value;
    }
    else
    {
        o.nearLayer = value;
    }
    return o;
}

// ---- 6. テンポラル蓄積(far/near 同時。3×3 AABB クランプ)----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsDofTemporal(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDof.halfWidth || dtid.y >= gDof.halfHeight)
    {
        return;
    }
    Texture2D<float4> farTex = (DescriptorHandle<Texture2D<float4>>)gDof.farSrv;
    Texture2D<float4> nearTex = (DescriptorHandle<Texture2D<float4>>)gDof.nearSrv;
    RWTexture2D<float4> farOut = (DescriptorHandle<RWTexture2D<float4>>)gDof.temporalFarUav;
    RWTexture2D<float4> nearOut = (DescriptorHandle<RWTexture2D<float4>>)gDof.temporalNearUav;
    const float4 farCur = farTex[dtid.xy];
    const float4 nearCur = nearTex[dtid.xy];
    if (gDof.historyValid < 0.5 || gDof.temporalBlend <= 0.0)
    {
        farOut[dtid.xy] = farCur;
        nearOut[dtid.xy] = nearCur;
        return;
    }
    const float2 uv = (float2(dtid.xy) + 0.5) / float2(gDof.halfWidth, gDof.halfHeight);
    // prevUv: velocity 優先、0 は depth + prevViewProj のカメラ再投影(TAA と同じ unjittered 規約)。
    float2 prevUv = uv;
    float2 velocity = 0.0;
    if (gDof.velocitySrv != 0xFFFFFFFFu)
    {
        Texture2D<float2> velocityTex = (DescriptorHandle<Texture2D<float2>>)gDof.velocitySrv;
        velocity = velocityTex.SampleLevel(gDofPointClamp, uv, 0.0);
    }
    if (any(velocity != 0.0))
    {
        prevUv = uv - velocity;
    }
    else
    {
        Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gDof.depthSrv;
        const float depth = depthTex.SampleLevel(gDofPointClamp, uv, 0.0);
        if (depth > 0.0)
        {
            const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProjUnjittered, uv, depth);
            bool valid;
            const float2 reproj = UvFromWorldPosition(gViewParams.prevViewProj, worldPos, valid);
            if (valid)
            {
                prevUv = reproj;
            }
        }
    }
    if (any(prevUv < 0.0) || any(prevUv > 1.0))
    {
        farOut[dtid.xy] = farCur;
        nearOut[dtid.xy] = nearCur;
        return;
    }
    Texture2D<float4> farHist = (DescriptorHandle<Texture2D<float4>>)gDof.historyFarSrv;
    Texture2D<float4> nearHist = (DescriptorHandle<Texture2D<float4>>)gDof.historyNearSrv;
    float4 farH = farHist.SampleLevel(gDofLinearClamp, prevUv, 0.0);
    float4 nearH = nearHist.SampleLevel(gDofLinearClamp, prevUv, 0.0);
    // 3×3 AABB クランプ(ゴースト抑制)。
    float4 farMin = farCur, farMax = farCur, nearMin = nearCur, nearMax = nearCur;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 p = clamp(int2(dtid.xy) + int2(x, y), int2(0, 0), int2(gDof.halfWidth - 1, gDof.halfHeight - 1));
            const float4 f = farTex[p];
            const float4 n = nearTex[p];
            farMin = min(farMin, f); farMax = max(farMax, f);
            nearMin = min(nearMin, n); nearMax = max(nearMax, n);
        }
    }
    farH = clamp(farH, farMin, farMax);
    nearH = clamp(nearH, nearMin, nearMax);
    farOut[dtid.xy] = lerp(farCur, farH, gDof.temporalBlend);
    nearOut[dtid.xy] = lerp(nearCur, nearH, gDof.temporalBlend);
}

// ---- 7. Composite(全解像度)----
// slight out of focus: |CoC| が小さい領域を全解像度の小 gather(2 リング 24 タップ)で作る。
float3 DofSlightGather(Texture2D<float4> color, float2 uv, float coc, float3 centerColor)
{
    const float radius = abs(coc);
    if (radius < 0.5)
    {
        return centerColor;
    }
    const float2 invSize = 1.0 / float2(gDof.width, gDof.height);
    const uint2 px = uint2(uv * float2(gDof.width, gDof.height));
    const float rotation = DofNoise(px) * TWO_PI;
    const float2 vignette = DofVignetteOffset(uv);
    float3 sum = centerColor;
    float wsum = 1.0;
    static const uint kTaps[2] = { 8, 16 };
    for (uint ring = 0; ring < 2; ++ring)
    {
        const float ringFrac = float(ring + 1) / 2.0;
        for (uint t = 0; t < kTaps[ring]; ++t)
        {
            const float angle = rotation + TWO_PI * (float(t) + 0.5) / float(kTaps[ring]);
            const float2 dir = float2(cos(angle), sin(angle));
            const float polyR = DofPolygonRadius(angle);
            if (length(dir * ringFrac * polyR + vignette) > 1.0)
            {
                continue;
            }
            const float dist = ringFrac * polyR * radius;
            const float2 suv = uv + dir * dist * invSize;
            const float sCoc = DofCocAt(suv);
            // 手前(負)のサンプルはその CoC が距離以上なら被る。奥のサンプルは中心が奥なら「その CoC ≥ 距離」、
            // 中心が手前なら中心自身の CoC(縁の半透明)で透ける。合焦した手前物体は汚さない。
            float w;
            if (sCoc < 0.0)
            {
                w = saturate(-sCoc - dist + 1.0);
            }
            else if (coc > 0.0)
            {
                w = saturate(sCoc - dist + 1.0);
            }
            else
            {
                w = saturate(-coc - dist + 1.0);
            }
            sum += color.SampleLevel(gDofLinearClamp, suv, 0.0).rgb * w;
            wsum += w;
        }
    }
    return sum / wsum;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsDofComposite(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDof.width || dtid.y >= gDof.height)
    {
        return;
    }
    Texture2D<float4> color = (DescriptorHandle<Texture2D<float4>>)gDof.colorSrv;
    Texture2D<float4> farTex = (DescriptorHandle<Texture2D<float4>>)gDof.farSrv;
    Texture2D<float4> nearTex = (DescriptorHandle<Texture2D<float4>>)gDof.nearSrv;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gDof.outputUav;
    const float2 uv = (float2(dtid.xy) + 0.5) / float2(gDof.width, gDof.height);
    const float4 sharp = color[dtid.xy];
    const float coc = DofCocAt(uv); // 全解像度 px(薄い物体レイヤー込み)
    if (gDof.debugView > 0.5)
    {
        output[dtid.xy] = float4(max(-coc, 0.0) / gDof.maxCocPixels, max(coc, 0.0) / gDof.maxCocPixels, 0.0, 1.0);
        return;
    }
    float4 far = farTex.SampleLevel(gDofLinearClamp, uv, 0.0);
    float4 near = nearTex.SampleLevel(gDofLinearClamp, uv, 0.0);
    float3 scatterFar = 0.0;
    float3 scatterNear = 0.0;
    if (gDof.scatterFarSrv != 0xFFFFFFFFu)
    {
        Texture2D<float4> sf = (DescriptorHandle<Texture2D<float4>>)gDof.scatterFarSrv;
        Texture2D<float4> sn = (DescriptorHandle<Texture2D<float4>>)gDof.scatterNearSrv;
        scatterFar = sf.SampleLevel(gDofLinearClamp, uv, 0.0).rgb;
        scatterNear = sn.SampleLevel(gDofLinearClamp, uv, 0.0).rgb;
    }
    // ---- 半解像度層の合成 ----
    // far: 自画素の CoC(全解像度)でブレンド。scatter の far 残差は far 層に乗せる(同じ深度域)。
    const float farBlend = saturate((max(coc, 0.0) - 1.0) * 0.5) * far.a;
    float3 layered = lerp(sharp.rgb, far.rgb + scatterFar, farBlend);
    // near: 被覆で上書き(手前のボケが背景へ広がる = タイル膨張が半径を保証)+ near 残差を加算。
    layered = lerp(layered, near.rgb, near.a) + scatterNear;

    // ---- slight out of focus: 全解像度の小 gather で再結合(半解像度層の階段を出さない)。 ----
    const float absCoc = abs(coc);
    float3 result = layered;
    if (absCoc < kDofSlightCocEnd)
    {
        const float3 slight = DofSlightGather(color, uv, coc, sharp.rgb);
        const float t = 1.0 - smoothstep(kDofSlightCocBegin, kDofSlightCocEnd, absCoc);
        // 手前の大きなボケ(near 被覆)が被っている画素は半解像度層を優先する。
        const float keepLayered = saturate(near.a * 2.0);
        result = lerp(lerp(layered, slight + scatterNear, t), layered, keepLayered * t);
    }
    output[dtid.xy] = float4(result, sharp.a);
}
