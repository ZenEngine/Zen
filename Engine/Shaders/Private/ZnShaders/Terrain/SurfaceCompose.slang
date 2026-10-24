// **地形 地表合成の純関数**(Docs/Design/TerrainSurfaceComposite.md §3)。
// 層テーブル + MaterialID の 4 近傍から「1 テクセルの地表」を決める。合成 CS(Passes/TerrainSurfaceCompose)と
// 従来のリゾルブ(Passes/TerrainResolve)が同じ関数を使う = 合成テクスチャ経路と毎ピクセル経路で同じ絵。
// C++ 参照実装 = ZnRenderer/TerrainSurfaceComposeRef.h(テクスチャ無し=パレット色の経路を厳密に鏡写し。
// RendererTests TerrainSurfaceCompose.* が GPU 出力と ±1 LSB で突き合わせる)。式を変えるときは両方を対で変える。
module "ZnShaders.Terrain.SurfaceCompose";

import ZnShaders.Core.Normal;       // UnpackNormalMap
import ZnShaders.Scene.ZenMaterial; // sampleBindless2DGrad / sampleBindless2DLevel

/** 層テーブル要素(48B。C++ TerrainLayerGpu と 1:1)。 */
public struct TerrainLayerGpu
{
    public uint albedoSrv;
    public uint normalSrv;
    public uint armSrv;
    public uint flags;                 // bit0 = 被覆ルール有効
    public float tilingMeters;
    public float heightBlendSharpness;
    public float coverageSlopeStartDeg;
    public float coverageSlopeEndDeg;
    public float coverageHeightStart;
    public float coverageHeightEnd;
    public float coverageStrength;
    public float _pad0;
};
public static const uint kTerrainLayerGpuStride = 48;
public static const uint kTerrainSurfaceInvalidSrv = 0xFFFFFFFFu;
public static const uint kTerrainSurfaceQuadsPerNode = 256;

/** 層のサンプル一式(ワールド XZ タイリング。テクスチャ無しは定数=パレット色)。 */
public struct TerrainLayerSample
{
    public float3 albedo;
    public float height;     // 高さブレンド用(ARM.a。無ければ 0.5)
    public float ao;         // ARM.r(無ければ 1)
    public float roughness;  // ARM.g(無ければ 0.9)
    public float metallic;   // ARM.b(無ければ 0)
    public float3 normalTS;  // 接空間法線(無ければ +Z)
};

/** テクスチャ無し層の識別色(層 index & 3)。参照実装 TerrainSurfaceComposeRef.h と同値。 */
public float3 TerrainLayerPaletteColor(uint layerIndex)
{
    const float3 palette[4] = {
        float3(0.32, 0.42, 0.20), float3(0.45, 0.38, 0.28), float3(0.55, 0.55, 0.52), float3(0.85, 0.85, 0.88) };
    return palette[layerIndex & 3];
}

/** 層 index 超過(cook/ペイントのミス)の可視化色。参照実装と同値。 */
public float3 TerrainLayerErrorColor(uint layerIndex)
{
    return float3(0.3 + 0.1 * float(layerIndex % 5), 0.2, 0.3 + 0.1 * float(layerIndex % 3));
}

/**
* 層 1 枚をサンプルする。
* - composeTexelMeters > 0: 合成 CS(スクリーン微分が無い)。層テクスチャの mip = log2(層テクセル/合成テクセル) を
*   SampleLevel で明示する(暗黙微分を使わない = 決定的)。
* - composeTexelMeters <= 0: リゾルブ(毎ピクセル)。worldXzDdx/Ddy の解析的勾配で SampleGrad。
*/
public TerrainLayerSample SampleTerrainLayer(ByteAddressBuffer layers, uint layerIndex, uint layerCount,
    float2 worldXz, float2 worldXzDdx, float2 worldXzDdy, float composeTexelMeters)
{
    TerrainLayerSample s;
    s.albedo = TerrainLayerErrorColor(layerIndex);
    s.height = 0.5;
    s.ao = 1.0;
    s.roughness = 0.9;
    s.metallic = 0.0;
    s.normalTS = float3(0.0, 0.0, 1.0);
    if (layerIndex >= layerCount)
    {
        return s;
    }
    const TerrainLayerGpu layer = layers.Load<TerrainLayerGpu>(layerIndex * kTerrainLayerGpuStride);
    const float invTiling = 1.0 / max(layer.tilingMeters, 0.01);
    const float2 uv = worldXz * invTiling;
    const float2 uvDdx = worldXzDdx * invTiling;
    const float2 uvDdy = worldXzDdy * invTiling;
    s.albedo = TerrainLayerPaletteColor(layerIndex);
    if (layer.albedoSrv != kTerrainSurfaceInvalidSrv)
    {
        s.albedo = SampleLayerTexture(layer.albedoSrv, uv, uvDdx, uvDdy, invTiling, composeTexelMeters).rgb;
    }
    if (layer.armSrv != kTerrainSurfaceInvalidSrv)
    {
        const float4 arm = SampleLayerTexture(layer.armSrv, uv, uvDdx, uvDdy, invTiling, composeTexelMeters);
        s.ao = arm.r;
        s.roughness = arm.g;
        s.metallic = arm.b;
        s.height = arm.a;
    }
    if (layer.normalSrv != kTerrainSurfaceInvalidSrv)
    {
        s.normalTS = UnpackNormalMap(SampleLayerTexture(layer.normalSrv, uv, uvDdx, uvDdy, invTiling, composeTexelMeters).xy);
    }
    return s;
}

float4 SampleLayerTexture(uint srv, float2 uv, float2 uvDdx, float2 uvDdy, float invTiling, float composeTexelMeters)
{
    if (composeTexelMeters <= 0.0)
    {
        return sampleBindless2DGrad(srv, uv, uvDdx, uvDdy);
    }
    // 層テクセル密度(texel/m)× 合成テクセル幅(m)= 合成 1 テクセルあたりの層テクセル数 → log2 が mip。
    // 層はテクセルごと(ID マップ由来)= nonuniform 必須(sampleBindless2DGrad 側は ZenMaterial が付ける)。
    Texture2D<float4> texture = nonuniform((DescriptorHandle<Texture2D<float4>>)(srv & 0x3FFFFFFFu));
    uint width, height;
    texture.GetDimensions(width, height);
    const float layerTexelsPerCompose = float(max(width, 1u)) * invTiling * composeTexelMeters;
    const float mip = max(log2(max(layerTexelsPerCompose, 1.0)), 0.0);
    return sampleBindless2DLevel(srv, uv, mip);
}

/** 合成済み 1 テクセル。 */
public struct TerrainSurfaceTexel
{
    public float3 albedo;
    public float height;
    public float ao;
    public float roughness;
    public float metallic;
    public float3 normalTS;
    public uint dominantLayer;
};

/**
* 4 近傍の層 ID と双一次重みから地表を決める(高さブレンド。TerrainSurfaceComposeRef.h と同式)。
* w' = w · exp((height − maxHeight) / sharpness)。最大を引いて指数を 0 以下に正規化する(exp 溢れ防止)。
*/
public TerrainSurfaceTexel BlendTerrainLayers(ByteAddressBuffer layers, uint layerCount, uint ids[4], float w[4],
    float2 worldXz, float2 worldXzDdx, float2 worldXzDdy, float composeTexelMeters)
{
    // 同一 ID の重複をまとめる(最大 4 サンプル → 実質 1〜2)。
    uint uniqueIds[4];
    float uniqueW[4];
    uint uniqueCount = 0;
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        bool merged = false;
        for (uint u = 0; u < uniqueCount; ++u)
        {
            if (uniqueIds[u] == ids[k])
            {
                uniqueW[u] += w[k];
                merged = true;
                break;
            }
        }
        if (!merged)
        {
            uniqueIds[uniqueCount] = ids[k];
            uniqueW[uniqueCount] = w[k];
            ++uniqueCount;
        }
    }

    TerrainLayerSample samples[4];
    float sharps[4];
    float maxScore = -1e30;
    for (uint u = 0; u < uniqueCount; ++u)
    {
        samples[u] = SampleTerrainLayer(layers, uniqueIds[u], layerCount, worldXz, worldXzDdx, worldXzDdy, composeTexelMeters);
        sharps[u] = 0.2;
        if (uniqueIds[u] < layerCount)
        {
            sharps[u] = max(layers.Load<TerrainLayerGpu>(uniqueIds[u] * kTerrainLayerGpuStride).heightBlendSharpness, 0.01);
        }
        maxScore = max(maxScore, samples[u].height / sharps[u]);
    }

    TerrainSurfaceTexel o;
    o.albedo = 0.0;
    o.height = 0.0;
    o.ao = 0.0;
    o.roughness = 0.0;
    o.metallic = 0.0;
    o.normalTS = 0.0;
    o.dominantLayer = ids[0];
    float total = 0.0;
    float best = -1.0;
    for (uint u = 0; u < uniqueCount; ++u)
    {
        const TerrainLayerSample s = samples[u];
        const float bw = uniqueW[u] * exp(s.height / sharps[u] - maxScore);
        o.albedo += s.albedo * bw;
        o.height += s.height * bw;
        o.ao += s.ao * bw;
        o.roughness += s.roughness * bw;
        o.metallic += s.metallic * bw;
        o.normalTS += s.normalTS * bw;
        total += bw;
        if (bw > best)
        {
            best = bw;
            o.dominantLayer = uniqueIds[u];
        }
    }
    const float inv = total > 0.0 ? 1.0 / total : 1.0;
    o.albedo *= inv;
    o.height *= inv;
    o.ao *= inv;
    o.roughness *= inv;
    o.metallic *= inv;
    const float len = length(o.normalTS);
    o.normalTS = len > 1e-6 ? o.normalTS / len : float3(0.0, 0.0, 1.0);
    return o;
}

/**
* MaterialID の読み(ノード 257² テクセル = 頂点整列)。範囲 [0,256] の外は同 LOD の隣ノード(境界列は共有:
* x=-1 ↔ 隣の x=255、x=257 ↔ 隣の x=1)。隣が無ければ clamp。両軸が外れる角は片軸だけ隣を見る(対角隣は持たない)。
*/
public uint LoadTerrainMaterialId(uint selfSrv, uint negXSrv, uint posXSrv, uint negZSrv, uint posZSrv, int x, int z)
{
    const int last = int(kTerrainSurfaceQuadsPerNode);
    uint srv = selfSrv;
    if (x < 0)
    {
        if (negXSrv != kTerrainSurfaceInvalidSrv) { srv = negXSrv; x += last; } else { x = 0; }
    }
    else if (x > last)
    {
        if (posXSrv != kTerrainSurfaceInvalidSrv) { srv = posXSrv; x -= last; } else { x = last; }
    }
    if (z < 0)
    {
        if (srv == selfSrv && negZSrv != kTerrainSurfaceInvalidSrv) { srv = negZSrv; z += last; } else { z = max(z, 0); }
    }
    else if (z > last)
    {
        if (srv == selfSrv && posZSrv != kTerrainSurfaceInvalidSrv) { srv = posZSrv; z -= last; } else { z = min(z, last); }
    }
    if (srv == kTerrainSurfaceInvalidSrv)
    {
        return 0; // ID マップ無し = 層 0
    }
    // 境界で隣接ノードへ切り替える(スレッドごと)= nonuniform 必須。ノード層 = Texture2DArray の 1 スライスビュー。
    Texture2DArray<float> idMap = nonuniform((DescriptorHandle<Texture2DArray<float>>)srv);
    return uint(round(idMap.Load(int4(clamp(x, 0, last), clamp(z, 0, last), 0, 0)) * 255.0));
}

/**
* 合成テクスチャの 1 テクセル(ガター込み座標 texel ∈ [0, texels + 2·gutter))を合成する。
* uv = (texel − gutter + 0.5) / texels(ガターは [0,1] の外 = 隣ノード側)。worldXz は uv から連続に決まるので
* 隣ノードのガターと自分の内側は同じ地点を同じ式で評価する(継ぎ目なし)。
*/
public TerrainSurfaceTexel ComposeTerrainSurfaceTexel(
    uint idSrv, uint negXSrv, uint posXSrv, uint negZSrv, uint posZSrv,
    ByteAddressBuffer layers, uint layerCount,
    float2 nodeOriginXz, float nodeSizeMeters, uint texels, uint gutter, int2 texel)
{
    const float2 uv = (float2(texel) - float(gutter) + 0.5) / float(texels);
    const float2 idTexel = uv * float(kTerrainSurfaceQuadsPerNode);
    const int2 i0 = int2(floor(idTexel));
    const float2 f = idTexel - float2(i0);
    uint ids[4];
    ids[0] = LoadTerrainMaterialId(idSrv, negXSrv, posXSrv, negZSrv, posZSrv, i0.x, i0.y);
    ids[1] = LoadTerrainMaterialId(idSrv, negXSrv, posXSrv, negZSrv, posZSrv, i0.x + 1, i0.y);
    ids[2] = LoadTerrainMaterialId(idSrv, negXSrv, posXSrv, negZSrv, posZSrv, i0.x, i0.y + 1);
    ids[3] = LoadTerrainMaterialId(idSrv, negXSrv, posXSrv, negZSrv, posZSrv, i0.x + 1, i0.y + 1);
    float w[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
    const float2 worldXz = nodeOriginXz + uv * nodeSizeMeters;
    const float composeTexelMeters = nodeSizeMeters / float(texels);
    return BlendTerrainLayers(layers, layerCount, ids, w, worldXz, float2(0.0, 0.0), float2(0.0, 0.0), composeTexelMeters);
}
