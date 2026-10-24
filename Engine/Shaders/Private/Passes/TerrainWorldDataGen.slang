// **WorldData 派生層(Slope / Curvature)の GPU 再計算 CS**(ProceduralLandscape.md §4.3。CPU 正本 = WorldDataBuild.cpp)。
// LOD0 セクタ 1 個を、合成済み float32 高さ(自分 + 4 隣接セクタ)から計算する。全体場と同じ意味論:
//   - 隣接がある方向: 境界サンプルは共有(自分の x=-1 は隣の x=255)。
//   - 地形の縁(隣が無い): Slope は片側差分(index clamp)、Curvature は線形外挿(平面で 0)。
//   - 穴(≥ 3e38)が参照範囲にあれば 0(Slope)/ 128(Curvature)。
// 量子化: Slope = 勾配²としきい値表(TerrainSlopeGradientSqThresholds。atan 不使用 = CPU と同じ float 比較)、
// Curvature = 128 + round(clamp(c / range, −1, 1) × 127)。演算順は CPU と同一(precise)。
struct TerrainWorldDataGenConstants
{
    uint centerSrv;      // Texture2D<float> R32F 257²(合成済み高さ)
    uint negXSrv;        // 隣接セクタ(無し = 0xFFFFFFFF)
    uint posXSrv;
    uint negZSrv;

    uint posZSrv;
    uint slopeUav;       // RWTexture2D<float> R8_UNORM
    uint curvatureUav;   // RWTexture2D<float> R8_UNORM
    uint thresholdSrv;   // ByteAddressBuffer float[255](勾配²しきい値)

    float spacing;       // LOD0 サンプル間隔(m)
    float curvatureRange;
    uint samples;        // 257
    uint _pad0;
};
ConstantBuffer<TerrainWorldDataGenConstants> gWorldDataGen : register(b2);

static const float kHoleHeight = 3.0e38;
static const uint kInvalidSrv = 0xFFFFFFFFu;

// (x, z) ∈ [-1, 257] を自分/隣のテクスチャに写す。範囲外(隣無し)は clamp して valid=false。
float LoadHeightAt(int x, int z, out bool valid)
{
    const int last = int(gWorldDataGen.samples) - 1;
    uint srv = gWorldDataGen.centerSrv;
    valid = true;
    if (x < 0)
    {
        if (gWorldDataGen.negXSrv != kInvalidSrv) { srv = gWorldDataGen.negXSrv; x += last; }
        else { x = 0; valid = false; }
    }
    else if (x > last)
    {
        if (gWorldDataGen.posXSrv != kInvalidSrv) { srv = gWorldDataGen.posXSrv; x -= last; }
        else { x = last; valid = false; }
    }
    if (z < 0)
    {
        if (gWorldDataGen.negZSrv != kInvalidSrv) { srv = gWorldDataGen.negZSrv; z += last; }
        else { z = 0; valid = false; }
    }
    else if (z > last)
    {
        if (gWorldDataGen.posZSrv != kInvalidSrv) { srv = gWorldDataGen.posZSrv; z -= last; }
        else { z = last; valid = false; }
    }
    // 境界で隣接セクタへ切り替える(スレッドごと)= nonuniform 必須。
    Texture2D<float> tex = nonuniform((DescriptorHandle<Texture2D<float>>)srv);
    return tex.Load(int3(x, z, 0));
}

uint QuantizeSlopeGradientSq(float g2)
{
    ByteAddressBuffer table = (DescriptorHandle<ByteAddressBuffer>)gWorldDataGen.thresholdSrv;
    uint lo = 0, hi = 255;
    [loop]
    while (lo < hi)
    {
        const uint mid = (lo + hi) / 2u;
        if (g2 >= asfloat(table.Load(mid * 4u))) lo = mid + 1u; else hi = mid;
    }
    return lo;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainWorldDataGen(uint3 dtid : SV_DispatchThreadID)
{
    const uint n = gWorldDataGen.samples;
    if (dtid.x >= n || dtid.y >= n)
    {
        return;
    }
    const int x = int(dtid.x), z = int(dtid.y);
    bool vxm, vxp, vzm, vzp, vc;
    precise float h0 = LoadHeightAt(x, z, vc);
    precise float hxm = LoadHeightAt(x - 1, z, vxm);
    precise float hxp = LoadHeightAt(x + 1, z, vxp);
    precise float hzm = LoadHeightAt(x, z - 1, vzm);
    precise float hzp = LoadHeightAt(x, z + 1, vzp);
    const bool hole = hxm >= kHoleHeight || hxp >= kHoleHeight || hzm >= kHoleHeight || hzp >= kHoleHeight;

    // ノード層 = Texture2DArray の 1 スライスビュー(view 内 slice 0)
    RWTexture2DArray<float> slopeOut = (DescriptorHandle<RWTexture2DArray<float>>)gWorldDataGen.slopeUav;
    RWTexture2DArray<float> curvOut = (DescriptorHandle<RWTexture2DArray<float>>)gWorldDataGen.curvatureUav;

    // ---- Slope: CPU ComputeTerrainSlopeGradientSq と同じ式(境界 = 片側差分: 有効なサンプル数で割る)----
    uint slopeQ = 0;
    if (!hole)
    {
        const float spanX = float((vxm ? 1 : 0) + (vxp ? 1 : 0));
        const float spanZ = float((vzm ? 1 : 0) + (vzp ? 1 : 0));
        precise float dx = spanX > 0.0 ? (hxp - hxm) / (spanX * gWorldDataGen.spacing) : 0.0;
        precise float dz = spanZ > 0.0 ? (hzp - hzm) / (spanZ * gWorldDataGen.spacing) : 0.0;
        precise float g2 = dx * dx + dz * dz;
        slopeQ = QuantizeSlopeGradientSq(g2);
    }
    slopeOut[uint3(dtid.xy, 0)] = float(slopeQ) / 255.0;

    // ---- Curvature: CPU ComputeTerrainCurvature と同じ式(縁 = 線形外挿)----
    uint curvQ = 128;
    if (!hole && h0 < kHoleHeight)
    {
        precise float exm = vxm ? hxm : 2.0 * h0 - hxp;
        precise float exp_ = vxp ? hxp : 2.0 * h0 - exm;
        precise float ezm = vzm ? hzm : 2.0 * h0 - hzp;
        precise float ezp = vzp ? hzp : 2.0 * h0 - ezm;
        precise float c = (exm + exp_ + ezm + ezp - 4.0 * h0) / gWorldDataGen.spacing;
        precise float t = clamp(c / gWorldDataGen.curvatureRange, -1.0, 1.0);
        // CPU: int32(t × 127 ± 0.5)(0 方向へ切り捨て = 0 から遠い方へ丸める)。
        precise float qf = t * 127.0 + (t >= 0.0 ? 0.5 : -0.5);
        curvQ = uint(int(128) + int(qf));
    }
    curvOut[uint3(dtid.xy, 0)] = float(curvQ) / 255.0;
}
