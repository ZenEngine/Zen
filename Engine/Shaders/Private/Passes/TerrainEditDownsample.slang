// **地形ノードの 2:1 間引き CS**(cook の DownsampleTerrainNode と同じ規則。ZnTerrainCook/TerrainBuild.h)。
// 親 (i,j) = 子格子の (2i, 2j)。i ≤ 128 は左の子、それ以外は右の子(境界 i=128 は両者で共有)。
// 欠けた象限(地形範囲外)は「同じ行の隣 → 同じ列の隣 → 対角」の順で代替(cook と同一)。
// UNORM の Load/Store は値をそのまま運ぶ(R16: v/65535 は float32 で往復しても同じ整数へ戻る。R8 も同様)。
// 高さ(R16_UNORM)も WorldData(R8_UNORM)も同じシェーダで間引く(フォーマット非依存の float 経路)。
struct TerrainEditDownsampleConstants
{
    uint child00Srv;     // (x, z)
    uint child10Srv;     // (x+1, z)
    uint child01Srv;     // (x, z+1)
    uint child11Srv;     // (x+1, z+1)。無し = 0xFFFFFFFF
    uint dstUav;         // RWTexture2D<float> 257²
    uint samples;        // 257
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<TerrainEditDownsampleConstants> gDownsample : register(b2);

static const uint kInvalidSrv = 0xFFFFFFFFu;

uint ResolveQuadrant(uint q)
{
    const uint quads[4] = { gDownsample.child00Srv, gDownsample.child10Srv, gDownsample.child01Srv, gDownsample.child11Srv };
    const uint fallback[4] = { quads[1], quads[0], quads[3], quads[2] };
    const uint fallback2[4] = { quads[2], quads[3], quads[0], quads[1] };
    const uint fallback3[4] = { quads[3], quads[2], quads[1], quads[0] };
    uint srv = quads[q];
    if (srv == kInvalidSrv) srv = fallback[q];
    if (srv == kInvalidSrv) srv = fallback2[q];
    if (srv == kInvalidSrv) srv = fallback3[q];
    return srv;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainEditDownsample(uint3 dtid : SV_DispatchThreadID)
{
    const uint n = gDownsample.samples;
    if (dtid.x >= n || dtid.y >= n)
    {
        return;
    }
    const uint half = (n - 1u) / 2u; // 128
    const uint quads = n - 1u;       // 256
    const uint i = dtid.x, j = dtid.y;
    const uint cx = i <= half ? 0u : 1u;
    const uint cz = j <= half ? 0u : 1u;
    const uint lx = 2u * i - cx * quads;
    const uint lz = 2u * j - cz * quads;
    const uint srv = ResolveQuadrant(cz * 2u + cx);
    // ノード層 = Texture2DArray の 1 スライスビュー(親も子も view 内 slice 0)
    RWTexture2DArray<float> dst = (DescriptorHandle<RWTexture2DArray<float>>)gDownsample.dstUav;
    float v = 0.0;
    if (srv != kInvalidSrv)
    {
        // 象限(= 子ノード)はスレッドごとに違う = nonuniform 必須。
        Texture2DArray<float> child = nonuniform((DescriptorHandle<Texture2DArray<float>>)srv);
        v = child.Load(int4(lx, lz, 0, 0));
    }
    dst[uint3(i, j, 0)] = v;
}
