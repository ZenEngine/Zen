// 髪が落とす影(受ける側。Docs/Design/StrandHair.md §6.4)。太陽の層付きシャドウタイル(Passes/HairShadow.slang が作る)を引く。
// 受光点から見て「手前にある髪の不透明度」を返す。タイル数 0 なら分岐 1 つで従来どおり(影なし)。
// タイルの表(HairShadowTileGpu × 最大 16)はパス定数の SRV。アトラスは 1 枚 = DescriptorHandle は一様。
module "ZnShaders.Shading.HairShadow";

public static const uint kHairShadowMaxTiles = 16;
public static const uint kHairShadowNoInstance = 0xFFFFFFFFu;

// C++ の HairShadowTileGpu(HairSunShadowPass.h)と同じ並び(96B)。
public struct HairShadowTileGpu
{
    public float3 origin;        // タイルの原点(ワールド)
    public float invExtentWs;    // 1 / 一辺
    public float3 axisU;
    public float layerDepthWs;   // 層 0 の厚み(境界は × 1, 2, 4, 8)
    public float3 axisV;
    public float strength;       // 影の濃さ(0..1)
    public float3 axisW;         // 光の進行方向
    public uint instance;        // このタイルのインスタンス(髪が自分の影を除くため)
    public float2 atlasUvOffset; // アトラス上の位置(uv)
    public float2 atlasUvScale;  // タイル 1 枚ぶんの uv の大きさ
    public float2 atlasTexelSize; // アトラスの 1 テクセルの uv
    public float2 _pad;
};
public static const uint kHairShadowTileStride = 96;

// 表は一時割り当て(raw SRV + チャンク先頭からのオフセット)。
public HairShadowTileGpu LoadHairShadowTile(uint tilesSrv, uint tilesOffsetBytes, uint index)
{
    ByteAddressBuffer tiles = (DescriptorHandle<ByteAddressBuffer>)tilesSrv;
    return tiles.Load<HairShadowTileGpu>(tilesOffsetBytes + index * kHairShadowTileStride);
}

// 層の不透明度(累積。層 k = 最前面から layerDepth × 2^k まで)を受光点の奥行きで補間する。
float InterpolateLayers(float4 layers, float relativeDepth, float layerDepth)
{
    const float t = relativeDepth / max(layerDepth, 1e-6);
    if (t <= 0.0)
    {
        return 0.0;
    }
    if (t < 1.0)
    {
        return layers.x * t;
    }
    if (t < 2.0)
    {
        return lerp(layers.x, layers.y, t - 1.0);
    }
    if (t < 4.0)
    {
        return lerp(layers.y, layers.z, (t - 2.0) * 0.5);
    }
    if (t < 8.0)
    {
        return lerp(layers.z, layers.w, (t - 4.0) * 0.25);
    }
    return layers.w;
}

/**
* 自分のインスタンスのタイルで、受光点より手前にある髪の光学的厚み Σα(= 不透明度 1 − exp(−Σα) の逆)。多重散乱の入力(手前の本数)。
* 自分のタイルが無ければ found = false(密度ボリュームへ落とす)。
*/
public float HairSunOpticalDepth(uint tileCount, uint tilesSrv, uint tilesOffsetBytes, uint depthAtlasSrv, uint layersAtlasSrv,
    SamplerState linearClamp, float3 worldPos, uint instance, out bool found)
{
    found = false;
    for (uint i = 0; i < min(tileCount, kHairShadowMaxTiles); ++i)
    {
        const HairShadowTileGpu tile = LoadHairShadowTile(tilesSrv, tilesOffsetBytes, i);
        if (tile.instance != instance)
        {
            continue;
        }
        found = true;
        const float3 relative = worldPos - tile.origin;
        const float2 local = float2(dot(relative, tile.axisU), dot(relative, tile.axisV)) * tile.invExtentWs;
        if (any(local < 0.0) || any(local > 1.0))
        {
            return 0.0;
        }
        Texture2D<float> depthAtlas = (DescriptorHandle<Texture2D<float>>)depthAtlasSrv;
        Texture2D<float4> layersAtlas = (DescriptorHandle<Texture2D<float4>>)layersAtlasSrv;
        const float2 uv = tile.atlasUvOffset + local * tile.atlasUvScale;
        const float front = depthAtlas.Load(int3(int2(uv / tile.atlasTexelSize), 0)).x;
        const float relativeDepth = dot(relative, tile.axisW) - front;
        if (relativeDepth <= 0.0)
        {
            return 0.0;
        }
        const float opacity = saturate(InterpolateLayers(layersAtlas.SampleLevel(linearClamp, uv, 0.0), relativeDepth, tile.layerDepthWs));
        return -log(max(1.0 - opacity, 1e-4));
    }
    return 0.0;
}

/**
* 受光点 worldPos が太陽から受ける光のうち、髪に遮られずに届く割合(0..1)。
* tileCount = 0 なら 1。excludeInstance = 自分のインスタンス(髪が自分のタイルを除くため。無しは kHairShadowNoInstance)。
* 最前面の深度は点で(双線形は無限遠の番兵と混ざるため)、層は双線形で引く。
*/
public float HairSunShadow(uint tileCount, uint tilesSrv, uint tilesOffsetBytes, uint depthAtlasSrv, uint layersAtlasSrv,
    SamplerState linearClamp, float3 worldPos, uint excludeInstance)
{
    float visibility = 1.0;
    if (tileCount == 0u)
    {
        return visibility;
    }
    Texture2D<float> depthAtlas = (DescriptorHandle<Texture2D<float>>)depthAtlasSrv;
    Texture2D<float4> layersAtlas = (DescriptorHandle<Texture2D<float4>>)layersAtlasSrv;
    for (uint i = 0; i < min(tileCount, kHairShadowMaxTiles); ++i)
    {
        const HairShadowTileGpu tile = LoadHairShadowTile(tilesSrv, tilesOffsetBytes, i);
        if (tile.instance == excludeInstance)
        {
            continue;
        }
        const float3 relative = worldPos - tile.origin;
        const float2 local = float2(dot(relative, tile.axisU), dot(relative, tile.axisV)) * tile.invExtentWs;
        if (any(local < 0.0) || any(local > 1.0))
        {
            continue;
        }
        const float depth = dot(relative, tile.axisW);
        const float2 uv = tile.atlasUvOffset + local * tile.atlasUvScale;
        // 最前面(最も近いテクセル。双線形は無限遠の番兵と混ざる)。
        const float front = depthAtlas.Load(int3(int2(uv / tile.atlasTexelSize), 0)).x;
        const float relativeDepth = depth - front;
        if (relativeDepth <= 0.0)
        {
            continue; // 髪より手前(または髪の無いテクセル = 深度は無限遠)
        }
        const float4 layers = layersAtlas.SampleLevel(linearClamp, uv, 0.0);
        const float opacity = InterpolateLayers(layers, relativeDepth, tile.layerDepthWs);
        visibility *= 1.0 - saturate(opacity) * tile.strength;
    }
    return visibility;
}
