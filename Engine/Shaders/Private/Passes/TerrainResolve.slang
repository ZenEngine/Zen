// **地形の VisBuffer マテリアルリゾルブ**(エンジン組み込み。1 バケット)。
// 幾何は共通テンプレート(VisBufferResolveComputeStage)が復元し、ここは地表マテリアル =
// ノード別の**地表合成テクスチャ**(TerrainSurfaceComposite.md。合成 CS が 514² × 3 面へ事前評価済み)を
// 読むだけ。param block(不変・全インスタンス共有)には地表テーブルの SRV とこのノードの行 index があり、
// 行(TerrainSurfaceRowGpu 16B)に 3 面の bindless SRV が入る(cut の出入りで TerrainFeature が書く)。
// uv はノードローカル uv0 をガター補正(uvT = uv0 * texels/size + gutter/size)し、勾配は ctx.uv0Ddx/Ddy を
// 同じ係数で変換して SampleGrad(VisBuffer リゾルブでは暗黙 ddx/ddy が三角形境界で破綻するため)。
// 法線は合成の接空間法線(T = +X、B = +Z を幾何法線に射影)で幾何法線を摂動する。
// 行が無効(flags=0)= 合成が無い(未対応の多重インスタンス等)はエラー色で目立たせる。
// パラメータブロックは MeshMaterialBinding.paramOffset が指す 48B(C++ TerrainNodeParamsGpu と 1:1)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;
import ZnShaders.Terrain.SurfaceCompose; // TerrainLayerErrorColor

/** ノード別パラメータ(48B。C++ TerrainNodeParamsGpu と 1:1)。 */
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
    // 地表合成テクスチャ(TerrainSurfaceComposite.md §4.1)。
    public uint surfaceTableSrv;  // TerrainSurfaceRowGpu[nodeCount](raw SRV・stride 16)
    public uint surfaceIndex;     // このノードの行
    public float surfaceUvScale;  // uvT = uv0 * scale + offset
    public float surfaceUvOffset;
};

static const uint kSurfaceRowStride = 16;
static const uint kInvalidSrv = 0xFFFFFFFFu;

struct TerrainMaterial : IMaterial
{
    typedef TerrainNodeParams ParameterType;

    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, TerrainNodeParams params)
    {
        const float3 n = normalize(ctx.normalWS);
        MaterialSurface surface;
        surface.normalWS = n;
        surface.roughness = 1.0;
        surface.metallic = 0.0;
        surface.emissive = 0.0;
        surface.alpha = 1.0;

        uint4 row = uint4(kInvalidSrv, kInvalidSrv, kInvalidSrv, 0);
        if (params.surfaceTableSrv != kInvalidSrv)
        {
            // params は quad ごとのパラメータブロック(リゾルブ)= wave 内で一様とは限らない(nonuniform 必須)。
            ByteAddressBuffer table = nonuniform((DescriptorHandle<ByteAddressBuffer>)params.surfaceTableSrv);
            row = table.Load4(params.surfaceIndex * kSurfaceRowStride);
        }
        if ((row.w & 1u) == 0 || row.x == kInvalidSrv)
        {
            surface.baseColor = TerrainLayerErrorColor(params.surfaceIndex);
            return surface;
        }

        // ノードローカル uv0 = (x,z)/256(TerrainVertexGen が書く。entity の transform に依存しない)→ ガター補正。
        const float2 uvT = saturate(ctx.uv0) * params.surfaceUvScale + params.surfaceUvOffset;
        const float2 duvDx = ctx.uv0Ddx * params.surfaceUvScale;
        const float2 duvDy = ctx.uv0Ddy * params.surfaceUvScale;
        const float4 albedo = sampleBindless2DGrad(row.x, uvT, duvDx, duvDy);
        const float2 nxy = sampleBindless2DGrad(row.y, uvT, duvDx, duvDy).xy * 2.0 - 1.0;
        const float4 sp = sampleBindless2DGrad(row.z, uvT, duvDx, duvDy);
        const float3 nts = float3(nxy, sqrt(saturate(1.0 - dot(nxy, nxy))));

        // ワールド XZ 基準の接空間(合成 CS と同じ規約: u = +X、v = +Z)。幾何法線に射影して Gram-Schmidt。
        float3 t = float3(1.0, 0.0, 0.0) - n * n.x;
        float3 b = float3(0.0, 0.0, 1.0) - n * n.z;
        t = dot(t, t) > 1e-12 ? normalize(t) : float3(1.0, 0.0, 0.0);
        b = dot(b, b) > 1e-12 ? normalize(b) : float3(0.0, 0.0, 1.0);
        const float3 perturbed = t * nts.x + b * nts.y + n * max(nts.z, 1e-4);

        surface.baseColor = albedo.rgb;
        surface.normalWS = normalize(perturbed);
        surface.roughness = sp.y;
        surface.metallic = sp.z;
        return surface;
    }
};

[numthreads(64, 1, 1)] // = kVisBufferResolveGroupSize(16 quad)
[shader("compute")]
void CsTerrainResolve(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<TerrainMaterial>(groupId.x, groupThreadId.x);
}
