// **モーションブラー**(Docs/Design/PostProcessDofMotionBlur.md)。McGuire et al. 2012 "A Reconstruction Filter for
// Plausible Motion Blur"(I3D 2012)の TileMax → NeighborMax → 深度を見た再構成、Jimenez 2014 のタイル境界処理。
//   CsMbVelocitySetup : velocity(RG16F・UV 差 = cur − prev。0 = 静的)を全画素で「画面 px・シャッター開放分」に変換。
//                       0 の画素は depth + prevViewProj のカメラ再投影で埋める(カメラが動けば背景も流れる)。
//                       上限 maxRadius で長さをクランプ。出力 RG16F(px)+ B に深度(reverse-Z)を同居 = RGBA16F
//   CsMbTileMax       : kTile×kTile の最大速度(長さ最大のベクトル)
//   CsMbNeighborMax   : 3×3 の最大(隣のタイルの速度が自タイルへはみ出せる)
//   CsMbReconstruct   : NeighborMax 方向に N サンプル(ジッタ付き)。各サンプルの深度と速度で前景/背景を分類し、
//                       「手前の動く物体が背景へ被る」「背景の動きが手前の静止物へ滲まない」を cone/cylinder 重みで表現。
// 髪: 薄い物体は velocity バッファへ自分の速度を書けば(被覆合成込み)そのまま流れる。深度が無くても velocity の
//      存在で分類されるので、深度 1 個/画素の前提と衝突しない。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.View;
import ZnShaders.Core.Sampling; // InterleavedGradientNoise(正典)

struct MotionBlurConstants
{
    uint colorSrv;         // 全解像度 HDR
    uint depthSrv;         // 全解像度 reverse-Z
    uint velocitySrv;      // RG16F UV 差
    uint velocityPxUav;    // Setup 出力 RGBA16F (vx, vy px, depth, 0)

    uint velocityPxSrv;    // TileMax / Reconstruct 入力
    uint tileUav;          // TileMax 出力 RG16F
    uint tileSrv;          // NeighborMax 入力 / Reconstruct 入力(NeighborMax 後)
    uint neighborUav;      // NeighborMax 出力

    uint outputUav;        // 全解像度 RGBA16F
    uint width;
    uint height;
    uint tileCountX;

    uint tileCountY;
    uint sampleCount;      // 再構成サンプル数(偶数)
    float shutterScale;    // シャッター開放割合(0.5 = 180°)。velocity(1 フレーム分) × これ
    float maxRadius;       // px

    float cameraNear;
    float debugView;       // 1 = 速度可視化
    float _pad0;
    float _pad1;
};
ConstantBuffer<MotionBlurConstants> gMb : register(b2);

SamplerState gMbPointClamp : register(s0);
SamplerState gMbLinearClamp : register(s2);

static const uint kMbTileSize = 20; // px(= 既定 maxRadius 相当。タイル ≥ maxRadius が NeighborMax の前提)

// ---- 1. 速度 → px(シャッター込み・クランプ)+ 静的画素のカメラ再投影 ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsMbVelocitySetup(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gMb.width || dtid.y >= gMb.height)
    {
        return;
    }
    Texture2D<float2> velocityTex = (DescriptorHandle<Texture2D<float2>>)gMb.velocitySrv;
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gMb.depthSrv;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gMb.velocityPxUav;
    const float2 size = float2(gMb.width, gMb.height);
    const float2 uv = (float2(dtid.xy) + 0.5) / size;
    const float depth = depthTex[dtid.xy];
    float2 velocityUv = velocityTex[dtid.xy];
    if (all(velocityUv == 0.0) && depth > 0.0)
    {
        const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProjUnjittered, uv, depth);
        bool valid;
        const float2 prevUv = UvFromWorldPosition(gViewParams.prevViewProj, worldPos, valid);
        if (valid)
        {
            velocityUv = uv - prevUv;
        }
    }
    float2 v = velocityUv * size * gMb.shutterScale;
    const float len = length(v);
    if (len > gMb.maxRadius)
    {
        v *= gMb.maxRadius / len;
    }
    // 0.5px 未満はゼロ扱い(TAA ジッタ残差・数値ノイズを流さない)
    if (len < 0.5)
    {
        v = 0.0;
    }
    output[dtid.xy] = float4(v, depth, 0.0);
}

// ---- 2. TileMax ----
// wave ごとの部分最大。要素数 = 400 スレッド / D3D12 の最小 wave 幅 4 = 100(wave 幅は GPU 次第で 4〜128。
// 32 を前提にすると wave16 の GPU で範囲外へ書く)。
static const uint kMbMaxWaves = (kMbTileSize * kMbTileSize + 3u) / 4u;
groupshared float gsMbLen[kMbMaxWaves];
groupshared float2 gsMbVec[kMbMaxWaves];

[numthreads(kMbTileSize, kMbTileSize, 1)]
[shader("compute")]
void CsMbTileMax(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint gindex : SV_GroupIndex)
{
    Texture2D<float4> velocityPx = (DescriptorHandle<Texture2D<float4>>)gMb.velocityPxSrv;
    const uint2 px = gid.xy * kMbTileSize + gtid.xy;
    float2 v = 0.0;
    if (px.x < gMb.width && px.y < gMb.height)
    {
        v = velocityPx[px].xy;
    }
    // 長さが最大のベクトル(方向も保つ)。wave 内: 最大長の lane を投票して読む → wave 間: groupshared。
    const float len = dot(v, v);
    const float best = WaveActiveMax(len);
    const uint winnerLane = WaveActiveMin((len == best) ? WaveGetLaneIndex() : 0xFFFFFFFFu);
    const float2 bestV = WaveReadLaneAt(v, winnerLane);
    const uint laneCount = WaveGetLaneCount();
    const uint waveIndex = gindex / laneCount;
    if (WaveIsFirstLane())
    {
        gsMbLen[waveIndex] = best;
        gsMbVec[waveIndex] = bestV;
    }
    GroupMemoryBarrierWithGroupSync();
    if (gindex == 0)
    {
        const uint waveCount = (kMbTileSize * kMbTileSize + laneCount - 1) / laneCount;
        float2 result = 0.0;
        float resultLen = -1.0;
        for (uint i = 0; i < waveCount; ++i)
        {
            if (gsMbLen[i] > resultLen)
            {
                resultLen = gsMbLen[i];
                result = gsMbVec[i];
            }
        }
        RWTexture2D<float2> tile = (DescriptorHandle<RWTexture2D<float2>>)gMb.tileUav;
        tile[gid.xy] = result;
    }
}

// ---- 3. NeighborMax ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsMbNeighborMax(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gMb.tileCountX || dtid.y >= gMb.tileCountY)
    {
        return;
    }
    Texture2D<float2> tile = (DescriptorHandle<Texture2D<float2>>)gMb.tileSrv;
    RWTexture2D<float2> neighbor = (DescriptorHandle<RWTexture2D<float2>>)gMb.neighborUav;
    float2 result = 0.0;
    float best = -1.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 p = clamp(int2(dtid.xy) + int2(x, y), int2(0, 0), int2(gMb.tileCountX - 1, gMb.tileCountY - 1));
            const float2 v = tile[p];
            const float len = dot(v, v);
            // 隣タイルは「その速度が自タイルへ向いている」時だけ採用(McGuire 2012 §3 / Jimenez 2014)。
            // 中心タイルは無条件。
            bool accept = (x == 0 && y == 0);
            if (!accept && len > 0.0)
            {
                const float2 toCenter = -float2(x, y);
                accept = dot(normalize(v), normalize(toCenter)) > -0.5 || abs(x) + abs(y) == 1;
            }
            if (accept && len > best)
            {
                best = len;
                result = v;
            }
        }
    }
    neighbor[dtid.xy] = result;
}

// ---- 4. 再構成 ----
float MbCone(const float dist, const float speed)
{
    return saturate(1.0 - dist / max(speed, 1e-3));
}
float MbCylinder(const float dist, const float speed)
{
    return 1.0 - smoothstep(0.95 * speed, 1.05 * speed, dist);
}
// reverse-Z 深度(大 = 手前)。za が zb より手前なら 1 へ。
float MbSoftDepthCompare(const float za, const float zb)
{
    const float viewA = za > 0.0 ? gMb.cameraNear / za : 1e6;
    const float viewB = zb > 0.0 ? gMb.cameraNear / zb : 1e6;
    const float extent = max(0.05 * min(viewA, viewB), 0.02);
    return saturate(1.0 - (viewA - viewB) / extent);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsMbReconstruct(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gMb.width || dtid.y >= gMb.height)
    {
        return;
    }
    Texture2D<float4> color = (DescriptorHandle<Texture2D<float4>>)gMb.colorSrv;
    Texture2D<float4> velocityPx = (DescriptorHandle<Texture2D<float4>>)gMb.velocityPxSrv;
    Texture2D<float2> neighbor = (DescriptorHandle<Texture2D<float2>>)gMb.tileSrv; // NeighborMax 後
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gMb.outputUav;

    const float4 centerColor = color[dtid.xy];
    const float4 centerVd = velocityPx[dtid.xy];
    const float2 vMax = neighbor[dtid.xy / kMbTileSize];
    const float vMaxLen = length(vMax);
    if (gMb.debugView > 0.5)
    {
        output[dtid.xy] = float4(abs(centerVd.xy) / gMb.maxRadius, vMaxLen / gMb.maxRadius, 1.0);
        return;
    }
    if (vMaxLen < 0.5)
    {
        output[dtid.xy] = centerColor;
        return;
    }
    const float2 size = float2(gMb.width, gMb.height);
    const float2 uv = (float2(dtid.xy) + 0.5) / size;
    const float2 centerV = centerVd.xy;
    const float centerLen = length(centerV);
    const float centerZ = centerVd.z;
    // 自画素の速度方向と近傍最大方向を交互に使う(Jimenez 2014: 中心が動く画素で方向の誤りを減らす)
    const float2 dirMax = vMax / vMaxLen;
    const float2 dirCenter = centerLen > 0.5 ? centerV / centerLen : dirMax;

    const float noise = InterleavedGradientNoise(float2(dtid.xy));
    const float jitter = noise - 0.5;

    // 中心サンプルの重み = 1/|v|(速い画素ほど自分の寄与が薄い)
    float weightSum = 1.0 / max(centerLen, 1.0);
    float3 sum = centerColor.rgb * weightSum;
    const uint n = max(gMb.sampleCount, 2u);
    for (uint i = 0; i < n; ++i)
    {
        // [-1,1] を n 分割し jitter を足す(0 は中心なので除く)
        const float t = lerp(-1.0, 1.0, (float(i) + jitter + 1.0) / float(n + 1));
        const float2 dir = ((i & 1u) != 0u) ? dirCenter : dirMax;
        const float dist = t * vMaxLen;
        const float2 suv = uv + dir * dist / size;
        if (any(suv < 0.0) || any(suv > 1.0))
        {
            continue;
        }
        const float4 sVd = velocityPx.SampleLevel(gMbPointClamp, suv, 0.0);
        const float sLen = length(sVd.xy);
        const float sZ = sVd.z;
        const float absDist = abs(dist);
        // 手前(f)/奥(b)の分類
        const float f = MbSoftDepthCompare(centerZ, sZ); // 中心が手前
        const float b = MbSoftDepthCompare(sZ, centerZ); // サンプルが手前
        // サンプルが手前で動いている → 中心へ被る(cone(dist, |v_s|))
        // 中心が手前で動いている → 背景が透ける(cone(dist, |v_c|))
        // 同じ物体(両方動いている)→ cylinder
        float w = b * MbCone(absDist, sLen)
                + f * MbCone(absDist, centerLen)
                + MbCylinder(absDist, sLen) * MbCylinder(absDist, centerLen) * 2.0;
        // サンプルの速度方向が自分の進行方向とずれていれば寄与を落とす(交差する動き)
        if (sLen > 0.5)
        {
            w *= saturate(abs(dot(sVd.xy / sLen, dir)));
        }
        sum += color.SampleLevel(gMbLinearClamp, suv, 0.0).rgb * w;
        weightSum += w;
    }
    output[dtid.xy] = float4(sum / max(weightSum, 1e-4), centerColor.a);
}
