// **地形 地表合成 CS**(Docs/Design/TerrainSurfaceComposite.md §3)。1 dispatch = 1 ノード。
// ガター込み (texels + 2·gutter)² のテクセルを ZnShaders.Terrain.SurfaceCompose の純関数で合成し、
// Albedo(RGBA8: rgb=線形アルベド, a=代表高さ)/ Normal(RG8: 接空間 xy)/ Surface(RGBA8: AO, roughness, metallic, 優勢層/255)
// の 3 面へ書く。カメラに依存しない(再合成のトリガは新規ノード / 層テーブル変更 / ID 編集 / 解像度変更のみ)。
import ZnShaders.Terrain.SurfaceCompose;

struct TerrainSurfaceComposeConstants
{
    uint materialIdSrv;   // 自ノードの R8 257²(無効 = 全 0)
    uint neighbourNegX;   // 同 LOD の隣ノードの ID マップ(ガター用。無効 = clamp)
    uint neighbourPosX;
    uint neighbourNegZ;
    uint neighbourPosZ;
    uint layerTableSrv;   // TerrainLayerGpu[layerCount](raw SRV・stride 48)
    uint layerCount;
    uint texels;          // 内側テクセル数(512)
    uint gutter;          // ガター幅(1)
    uint albedoUav;
    uint normalUav;
    uint paramsUav;
    float nodeOriginX;    // ノード (-x,-z) 角(地形ローカル m)
    float nodeOriginZ;
    float nodeSizeMeters; // ノード辺長
    float _pad0;
};
ConstantBuffer<TerrainSurfaceComposeConstants> gTerrainSurfaceCompose : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainSurfaceCompose(uint3 dtid : SV_DispatchThreadID)
{
    const uint size = gTerrainSurfaceCompose.texels + 2u * gTerrainSurfaceCompose.gutter;
    if (dtid.x >= size || dtid.y >= size)
    {
        return;
    }
    ByteAddressBuffer layers = (DescriptorHandle<ByteAddressBuffer>)gTerrainSurfaceCompose.layerTableSrv;
    const TerrainSurfaceTexel t = ComposeTerrainSurfaceTexel(
        gTerrainSurfaceCompose.materialIdSrv,
        gTerrainSurfaceCompose.neighbourNegX, gTerrainSurfaceCompose.neighbourPosX,
        gTerrainSurfaceCompose.neighbourNegZ, gTerrainSurfaceCompose.neighbourPosZ,
        layers, gTerrainSurfaceCompose.layerCount,
        float2(gTerrainSurfaceCompose.nodeOriginX, gTerrainSurfaceCompose.nodeOriginZ),
        gTerrainSurfaceCompose.nodeSizeMeters, gTerrainSurfaceCompose.texels, gTerrainSurfaceCompose.gutter,
        int2(dtid.xy));

    RWTexture2D<float4> albedo = (DescriptorHandle<RWTexture2D<float4>>)gTerrainSurfaceCompose.albedoUav;
    RWTexture2D<float4> normal = (DescriptorHandle<RWTexture2D<float4>>)gTerrainSurfaceCompose.normalUav;
    RWTexture2D<float4> params = (DescriptorHandle<RWTexture2D<float4>>)gTerrainSurfaceCompose.paramsUav;
    albedo[dtid.xy] = float4(saturate(t.albedo), saturate(t.height));
    normal[dtid.xy] = float4(t.normalTS.xy * 0.5 + 0.5, 0.0, 0.0);
    params[dtid.xy] = float4(saturate(t.ao), saturate(t.roughness), saturate(t.metallic), float(min(t.dominantLayer, 255u)) / 255.0);
}
