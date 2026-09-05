// **地形の VisBuffer マテリアルリゾルブ**(エンジン組み込み。1 バケット)。
// 幾何は共通テンプレート(VisBufferResolvePixelStage)が復元し、ここは地表マテリアル =
// ノードの MaterialID マップ(R8 257²)から 4 近傍のマテリアル index を引き、層テーブル(bindless)の
// albedo/normal/ARM をワールド XZ タイリングでサンプルして高さブレンドする(FC5 型。VT は後段)。
// サンプルは ctx.positionDdxWS/DdyWS から作った**明示勾配**(SampleGrad)。層のノーマルマップは接空間で
// ブレンドしてから、ワールド XZ タイリングの接空間(T = +X、B = +Z を法線に射影)で幾何法線を摂動する。
// パラメータブロックは MeshMaterialBinding.paramOffset が指す 32B(C++ TerrainNodeParamsGpu と 1:1)。
import ZnShaders.Core.Normal; // UnpackNormalMap(BC5 の z 再構成を 1 箇所に集約)
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;

/** ノード別パラメータ(32B。C++ TerrainNodeParamsGpu と 1:1)。 */
public struct TerrainNodeParams
{
    public uint materialIdSrv;
    public uint layerTableSrv;
    public uint layerCount;
    public uint flags;
    public float originX;
    public float originZ;
    public float sizeMeters;
    public float _pad;
};

/** 層テーブル要素(32B。C++ TerrainLayerGpu と 1:1)。 */
struct TerrainLayerGpu
{
    uint albedoSrv;
    uint normalSrv;
    uint armSrv;
    uint _pad0;
    float tilingMeters;
    float heightBlendSharpness;
    float _pad1;
    float _pad2;
};

static const uint kTerrainQuadsPerNode = 256;
static const uint kInvalidSrv = 0xFFFFFFFFu;

// 層のサンプル一式(ワールド XZ タイリング。テクスチャ無しは定数)。
struct LayerSample
{
    float3 albedo;
    float height;    // 高さブレンド用(ARM.a。無ければ 0.5)
    float roughness;
    float metallic;
    float3 normalTS; // 接空間法線(ノーマルマップ無しは +Z)
};

// worldXz = ワールド XZ、ddx/ddy = そのスクリーン微分(1px あたり)。
LayerSample SampleLayer(ByteAddressBuffer layers, uint layerIndex, uint layerCount, float2 worldXz, float2 worldXzDdx, float2 worldXzDdy)
{
    LayerSample s;
    s.albedo = float3(0.35, 0.40, 0.25);
    s.height = 0.5;
    s.roughness = 0.9;
    s.metallic = 0.0;
    s.normalTS = float3(0.0, 0.0, 1.0);
    if (layerIndex >= layerCount)
    {
        // 層 index 超過 = ID を色相へ落として可視化(cook/ペイントのミス検出)。
        s.albedo = float3(0.3 + 0.1 * float(layerIndex % 5), 0.2, 0.3 + 0.1 * float(layerIndex % 3));
        return s;
    }
    const TerrainLayerGpu layer = layers.Load<TerrainLayerGpu>(layerIndex * 32);
    const float invTiling = 1.0 / max(layer.tilingMeters, 0.01);
    const float2 uv = worldXz * invTiling;
    const float2 uvDdx = worldXzDdx * invTiling;
    const float2 uvDdy = worldXzDdy * invTiling;
    if (layer.albedoSrv != kInvalidSrv)
    {
        s.albedo = sampleBindless2DGrad(layer.albedoSrv, uv, uvDdx, uvDdy).rgb;
    }
    else
    {
        // テクスチャ無し: 層ごとに区別できる自然色。
        const float3 palette[4] = {
            float3(0.32, 0.42, 0.20), float3(0.45, 0.38, 0.28), float3(0.55, 0.55, 0.52), float3(0.85, 0.85, 0.88) };
        s.albedo = palette[layerIndex & 3];
    }
    if (layer.armSrv != kInvalidSrv)
    {
        const float4 arm = sampleBindless2DGrad(layer.armSrv, uv, uvDdx, uvDdy);
        s.roughness = arm.g;
        s.metallic = arm.b;
        s.height = arm.a;
    }
    if (layer.normalSrv != kInvalidSrv)
    {
        s.normalTS = UnpackNormalMap(sampleBindless2DGrad(layer.normalSrv, uv, uvDdx, uvDdy).xy);
    }
    return s;
}

struct TerrainMaterial : IMaterial
{
    typedef TerrainNodeParams ParameterType;

    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, TerrainNodeParams params)
    {
        // ノードローカル [0,1]² → MaterialID テクセル座標(頂点=テクセル。257 サンプル/256 quad)。
        // 頂点 uv0 = (x,z)/256 をそのまま使う(TerrainVertexGen が書く)。ワールド位置から originX/Z を引く方式は
        // entity の transform(配置・回転)を無視して層マップがずれる(パラメータブロックは全インスタンス共有)。
        const float2 local = saturate(ctx.uv0);
        const float2 texel = local * float(kTerrainQuadsPerNode);
        const int2 i0 = int2(clamp(floor(texel), 0.0, float(kTerrainQuadsPerNode - 1)));
        const float2 f = saturate(texel - float2(i0));

        uint ids[4] = { 0, 0, 0, 0 };
        if (params.materialIdSrv != kInvalidSrv)
        {
            Texture2D<float> idMap = (DescriptorHandle<Texture2D<float>>)params.materialIdSrv;
            ids[0] = uint(round(idMap.Load(int3(i0.x, i0.y, 0)) * 255.0));
            ids[1] = uint(round(idMap.Load(int3(i0.x + 1, i0.y, 0)) * 255.0));
            ids[2] = uint(round(idMap.Load(int3(i0.x, i0.y + 1, 0)) * 255.0));
            ids[3] = uint(round(idMap.Load(int3(i0.x + 1, i0.y + 1, 0)) * 255.0));
        }
        const float w[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };

        ByteAddressBuffer layers = (DescriptorHandle<ByteAddressBuffer>)params.layerTableSrv;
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

        // 高さブレンド: w' = w * exp((height - maxHeight) / sharpness)。最大高さを引いて指数を 0 以下に
        // 正規化する(sharpness が小さいと exp が float を溢れて inf/NaN になる)。
        LayerSample samples[4];
        float sharps[4];
        float maxScore = -1e30;
        for (uint u = 0; u < uniqueCount; ++u)
        {
            samples[u] = SampleLayer(layers, uniqueIds[u], params.layerCount, ctx.positionWS.xz, ctx.positionDdxWS.xz, ctx.positionDdyWS.xz);
            sharps[u] = 0.2;
            if (uniqueIds[u] < params.layerCount)
            {
                sharps[u] = max(layers.Load<TerrainLayerGpu>(uniqueIds[u] * 32).heightBlendSharpness, 0.01);
            }
            maxScore = max(maxScore, samples[u].height / sharps[u]);
        }
        float3 albedo = 0.0;
        float roughness = 0.0;
        float metallic = 0.0;
        float3 normalTS = 0.0;
        float total = 0.0;
        for (uint u = 0; u < uniqueCount; ++u)
        {
            const LayerSample s = samples[u];
            const float bw = uniqueW[u] * exp(s.height / sharps[u] - maxScore);
            albedo += s.albedo * bw;
            roughness += s.roughness * bw;
            metallic += s.metallic * bw;
            normalTS += s.normalTS * bw;
            total += bw;
        }
        const float inv = total > 0.0 ? 1.0 / total : 1.0;

        // ワールド XZ タイリングの接空間: u は +X、v は +Z 方向(uv = worldXZ / tiling)。幾何法線に射影して
        // Gram-Schmidt。頂点接線(uv0 基準)ではなくサンプル UV の基準で組む=タイリングと法線の向きが常に一致。
        const float3 n = normalize(ctx.normalWS);
        float3 t = float3(1.0, 0.0, 0.0) - n * n.x;
        float3 b = float3(0.0, 0.0, 1.0) - n * n.z;
        t = dot(t, t) > 1e-12 ? normalize(t) : float3(1.0, 0.0, 0.0);
        b = dot(b, b) > 1e-12 ? normalize(b) : float3(0.0, 0.0, 1.0);
        const float3 nts = normalTS * inv;
        const float3 perturbed = t * nts.x + b * nts.y + n * max(nts.z, 1e-4);

        MaterialSurface surface;
        surface.baseColor = albedo * inv;
        surface.normalWS = normalize(perturbed);
        surface.roughness = roughness * inv;
        surface.metallic = metallic * inv;
        surface.emissive = 0.0;
        surface.alpha = 1.0;
        return surface;
    }
};

[shader("pixel")]
GBufferOut PsTerrainResolve(VisBufferResolveVsOut input)
{
    return VisBufferResolvePixelStage<TerrainMaterial>(input);
}
