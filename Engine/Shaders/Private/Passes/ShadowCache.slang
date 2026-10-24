// 太陽の影のキャッシュ(Docs/Design/ShadowCache.md §3.3・§5)。世界固定のクリップマップの段ごとに、静的なキャスターだけを描いた
// 深度を R32_Float のトーラス状キャッシュに持つ(物理テクセル = 世界テクセル mod 解像度 = 窓が動いても中身を動かさない)。
// 毎フレームの深度(D32。ライティングが読むのはこれだけ)は段ごとに:
//   1. 展開(VsShadowCacheExpand / PsShadowCacheExpand): クリア(1.0)の後、きれいなタイルだけキャッシュを折り返して読み SV_Depth で書く。
//   2. 静的の描き直し: 汚れたタイルだけ(CsShadowCacheTileHzb の合成 HZB でカリング)今のラスタで描く。
//   3. 書き戻し(CsShadowCacheWriteback): 汚れたタイルだけ毎フレームの深度からキャッシュへ折り返して写す。
//   4. 動的: 動的なキャスターと従来経路の packet を描く。
// 深度ステンシルの資源は部分コピーできず UAV も付けられない(D3D12)ので、キャッシュは別の資源(R32_Float UAV + SRV)にし、
// 深度ターゲットへの書き込みはラスタ(PS の SV_Depth)、キャッシュへの書き込みは CS にする。
import ZnShaders.Core.FullscreenTriangle;

// タイル = 窓の一辺の 1/16(2048 なら 128 テクセル)。C++ kShadowClipmapTilesPerSide と同じ値。
static const uint kShadowCacheTilesPerSide = 16;
// 合成 HZB の値: 汚れたタイル = 何も隠さない(FLT_MAX)/ きれいなタイル = 全部隠す(-1。受光面カリングと同じ判定 nearest > farthest)。
static const float kShadowCacheHzbDirty = 3.402823e38;
static const float kShadowCacheHzbClean = -1.0;

struct ShadowCacheConstants
{
    // 汚れたタイルのビット(窓のタイル t = y × 16 + x。256 ビット)。
    uint4 dirtyBits[2];
    // 書き戻しの一覧: 汚れたタイルの番号を 1 バイトずつ詰める(4 個 / uint。最大 256 個)。groupId.z が一覧の位置。
    uint4 dirtyTiles[16];
    // 窓の画素 p の物理テクセル = (physOffset + p) mod resolution(physOffset = 窓の原点(世界テクセル)mod resolution)。
    uint2 physOffset;
    uint resolution;
    uint tileTexels;   // = resolution / 16
    uint cacheSrv;     // Texture2D<float>(展開が読む)
    uint cacheUav;     // RWTexture2D<float>(書き戻しが書く)
    uint depthSrv;     // Texture2D<float>(書き戻しが読む毎フレームの深度)
    uint dirtyTileCount;
    uint4 hzbUavs;     // 合成 HZB の mip 0..3(RWTexture2D<float>)
    uint hzbUav4;      // mip 4(1×1)
    uint hzbMipCount;
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<ShadowCacheConstants> gShadowCache : register(b2);

bool IsTileDirty(uint tile)
{
    return ((gShadowCache.dirtyBits[tile >> 7][(tile >> 5) & 3] >> (tile & 31)) & 1u) != 0;
}

uint DirtyTileAt(uint index)
{
    const uint word = gShadowCache.dirtyTiles[index >> 4][(index >> 2) & 3];
    return (word >> ((index & 3) * 8)) & 0xFFu;
}

uint2 PhysicalTexel(uint2 pixel)
{
    return (gShadowCache.physOffset + pixel) % gShadowCache.resolution;
}

[shader("vertex")]
FullscreenVsOut VsShadowCacheExpand(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// 展開: きれいなタイルの画素だけキャッシュの値を書く(汚れたタイルと、キャッシュが空 = 1.0 の画素はクリアのまま)。
// 深度テストは ALWAYS(PSO)。キャッシュは静的なキャスターを描いた深度そのもの(バイアス込み)= 描き直した深度とビット一致する。
[shader("pixel")]
float PsShadowCacheExpand(FullscreenVsOut input) : SV_Depth
{
    const uint2 pixel = uint2(input.position.xy);
    const uint2 tile = pixel / gShadowCache.tileTexels;
    if (IsTileDirty(tile.y * kShadowCacheTilesPerSide + tile.x))
    {
        discard;
    }
    Texture2D<float> cache = (DescriptorHandle<Texture2D<float>>)gShadowCache.cacheSrv;
    const float depth = cache.Load(int3(int2(PhysicalTexel(pixel)), 0));
    if (depth >= 1.0)
    {
        discard; // クリア値と同じ = 書かない(ROP の書き込みを減らす)
    }
    return depth;
}

// 書き戻し: 1 グループ = 汚れたタイル 1 枚の 8×8 テクセル(groupId.xy = タイル内のブロック、groupId.z = 一覧の位置)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsShadowCacheWriteback(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    if (groupId.z >= gShadowCache.dirtyTileCount)
    {
        return;
    }
    const uint2 local = groupId.xy * 8 + groupThreadId.xy;
    if (local.x >= gShadowCache.tileTexels || local.y >= gShadowCache.tileTexels)
    {
        return;
    }
    const uint tileIndex = DirtyTileAt(groupId.z);
    const uint2 tile = uint2(tileIndex % kShadowCacheTilesPerSide, tileIndex / kShadowCacheTilesPerSide);
    const uint2 pixel = tile * gShadowCache.tileTexels + local;
    Texture2D<float> depth = (DescriptorHandle<Texture2D<float>>)gShadowCache.depthSrv;
    RWTexture2D<float> cache = (DescriptorHandle<RWTexture2D<float>>)gShadowCache.cacheUav;
    cache[PhysicalTexel(pixel)] = depth.Load(int3(int2(pixel), 0));
}

// 合成 HZB(16×16 + mip): 汚れたタイル = FLT_MAX、きれいなタイル = -1。mip k の 1 テクセル = 2^k × 2^k タイルの最大
// (= どれか汚れていれば FLT_MAX)。1 グループ(16×16 スレッド)で全 mip を書く。
void StoreHzb(uint mip, uint2 texel, float value)
{
    uint uav = gShadowCache.hzbUav4;
    if (mip < 4)
    {
        uav = gShadowCache.hzbUavs[mip];
    }
    RWTexture2D<float> hzb = (DescriptorHandle<RWTexture2D<float>>)uav;
    hzb[texel] = value;
}

[numthreads(16, 16, 1)]
[shader("compute")]
void CsShadowCacheTileHzb(uint3 groupThreadId : SV_GroupThreadID)
{
    for (uint mip = 0; mip < gShadowCache.hzbMipCount; ++mip)
    {
        const uint size = kShadowCacheTilesPerSide >> mip;
        if (groupThreadId.x >= size || groupThreadId.y >= size)
        {
            continue;
        }
        const uint span = 1u << mip;
        bool dirty = false;
        for (uint y = 0; y < span; ++y)
        {
            for (uint x = 0; x < span; ++x)
            {
                const uint2 tile = groupThreadId.xy * span + uint2(x, y);
                dirty = dirty || IsTileDirty(tile.y * kShadowCacheTilesPerSide + tile.x);
            }
        }
        StoreHzb(mip, groupThreadId.xy, dirty ? kShadowCacheHzbDirty : kShadowCacheHzbClean);
    }
}
