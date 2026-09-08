// **FFT 海洋: 逆 FFT + 変位/微分の書き出し CS**(Docs/Design/Ocean.md §2)。
//  - CsOceanIfftRows / CsOceanIfftCols: radix-2 Stockham(自動整列)。1 グループ = 1 行(列)、groupshared 内で
//    完結(ping-pong 2 面)。実行時 N(≤512)。正規化なし・符号 +(逆変換)。RG32F の複素テクスチャ 1 枚を処理。
//  - CsOceanFinalize: (-1)^(x+y) 符号補正 → 2 枚書き:
//      displacement(RGBA16F)= (Dx·λ, h·A, Dz·λ, ∂Dx/∂z·λ)
//      derivs      (RGBA16F)= (∂h/∂x·A, ∂h/∂z·A, ∂Dx/∂x·λ, ∂Dz/∂z·λ)
//    微分は全てスペクトル厳密値(OceanSpectrum.slang z1..z3)。∂Dx/∂z = ∂Dz/∂x(非回転場)なので
//    Jacobian J = (1+dxx)(1+dzz) - dxz² が displacement.w + derivs.zw から作れる(foam は OceanFoam.slang)。
//  - CsOceanVelocityFinalize: z4(表面水平速度)→ RG16F(velX·λ, velZ·λ)。foam 移流用。
//  - CsOceanMip: 2×2 平均(mip l-1 → l。周期境界なので端も単純平均)。
import ZnShaders.Core.Math; // PI(正典)

struct OceanFftConstants
{
    uint resolution;      // N
    uint srcSrv;          // 読み(z0 / Mip: 上位 mip)
    uint srcSrv1;         // Finalize: z1
    uint srcSrv2;         // Finalize: z2
    uint srcSrv3;         // Finalize: z3
    uint dstUav;          // 書き(displacement / velocity / mip)
    uint dstUav1;         // Finalize: derivs
    float amplitude;      // 高さ倍率 A
    float choppiness;     // 横変位倍率 λ
    uint mipSize;         // Mip: 出力 mip(最初の段)の辺長
    uint mipCount;        // MipChain: この dispatch が書く段数(1..5)
    uint dstUav2;         // MipChain: 出力 mip +2
    uint dstUav3;         // MipChain: 出力 mip +3
    uint dstUav4;         // MipChain: 出力 mip +4
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<OceanFftConstants> gOceanFft : register(b2);

static const uint kOceanFftMaxN = 512;
static const uint kOceanFftThreads = 256;

groupshared float2 gsOceanFft[2][kOceanFftMaxN];

float2 OceanFftComplexMul(float2 a, float2 b)
{
    return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

// 1 行(列)の逆 FFT を groupshared 上で回す。line = 処理する行/列 index、horizontal = 行方向か。
void OceanIfftLine(uint line, uint tid, bool horizontal)
{
    const uint n = gOceanFft.resolution;
    Texture2D<float2> src = (DescriptorHandle<Texture2D<float2>>)gOceanFft.srcSrv;
    RWTexture2D<float2> dst = (DescriptorHandle<RWTexture2D<float2>>)gOceanFft.dstUav;

    for (uint i = tid; i < n; i += kOceanFftThreads)
    {
        const int2 texel = horizontal ? int2(i, line) : int2(line, i);
        gsOceanFft[0][i] = src.Load(int3(texel, 0));
    }
    GroupMemoryBarrierWithGroupSync();

    uint readBuf = 0;
    for (uint ns = 1; ns < n; ns <<= 1)
    {
        const uint writeBuf = readBuf ^ 1u;
        for (uint j = tid; j < n / 2; j += kOceanFftThreads)
        {
            const uint k = j & (ns - 1);
            const uint outIndex = ((j - k) << 1) + k;
            const float angle = PI * float(k) / float(ns); // +2π k / (2 ns) = 逆変換
            const float2 w = float2(cos(angle), sin(angle));
            const float2 a = gsOceanFft[readBuf][j];
            const float2 b = OceanFftComplexMul(w, gsOceanFft[readBuf][j + n / 2]);
            gsOceanFft[writeBuf][outIndex] = a + b;
            gsOceanFft[writeBuf][outIndex + ns] = a - b;
        }
        GroupMemoryBarrierWithGroupSync();
        readBuf = writeBuf;
    }

    for (uint i = tid; i < n; i += kOceanFftThreads)
    {
        const int2 texel = horizontal ? int2(i, line) : int2(line, i);
        dst[texel] = gsOceanFft[readBuf][i];
    }
}

[numthreads(kOceanFftThreads, 1, 1)]
[shader("compute")]
void CsOceanIfftRows(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    OceanIfftLine(groupId.x, gtid.x, true);
}

[numthreads(kOceanFftThreads, 1, 1)]
[shader("compute")]
void CsOceanIfftCols(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    OceanIfftLine(groupId.x, gtid.x, false);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanFinalize(uint3 dtid : SV_DispatchThreadID)
{
    const uint n = gOceanFft.resolution;
    if (dtid.x >= n || dtid.y >= n)
    {
        return;
    }
    Texture2D<float2> spec0 = (DescriptorHandle<Texture2D<float2>>)gOceanFft.srcSrv;
    Texture2D<float2> spec1 = (DescriptorHandle<Texture2D<float2>>)gOceanFft.srcSrv1;
    Texture2D<float2> spec2 = (DescriptorHandle<Texture2D<float2>>)gOceanFft.srcSrv2;
    Texture2D<float2> spec3 = (DescriptorHandle<Texture2D<float2>>)gOceanFft.srcSrv3;
    RWTexture2D<float4> dstDisp = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav;
    RWTexture2D<float4> dstDerivs = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav1;
    const float sign = ((dtid.x + dtid.y) & 1u) != 0 ? -1.0 : 1.0;
    const float a = gOceanFft.amplitude;
    // e^{+ik·x} 合成では D̂ = -i·k̂·ĥ が h = A cos(kx) に対して D = +A sin(kx) を与え、点が波頭から**離れる**
    // (谷が尖る = Gerstner の逆。J > 1 が波頭、J < 1 が谷 = 泡が谷に出る)。λ の符号を反転して
    // D = -A sin(kx)(波頭へ寄せる)にする。Dx/Dz/∂D は全て D に線形なので Finalize での反転で足りる。
    const float lambda = -gOceanFft.choppiness;
    const float2 z0 = spec0.Load(int3(dtid.xy, 0)) * sign; // (h, Dx)
    const float2 z1 = spec1.Load(int3(dtid.xy, 0)) * sign; // (Dz, ∂Dx/∂z)
    const float2 z2 = spec2.Load(int3(dtid.xy, 0)) * sign; // (∂h/∂x, ∂h/∂z)
    const float2 z3 = spec3.Load(int3(dtid.xy, 0)) * sign; // (∂Dx/∂x, ∂Dz/∂z)
    dstDisp[dtid.xy] = float4(z0.y * lambda, z0.x * a, z1.x * lambda, z1.y * lambda);
    dstDerivs[dtid.xy] = float4(z2.x * a, z2.y * a, z3.x * lambda, z3.y * lambda);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanVelocityFinalize(uint3 dtid : SV_DispatchThreadID)
{
    const uint n = gOceanFft.resolution;
    if (dtid.x >= n || dtid.y >= n)
    {
        return;
    }
    Texture2D<float2> spec = (DescriptorHandle<Texture2D<float2>>)gOceanFft.srcSrv;
    RWTexture2D<float2> dst = (DescriptorHandle<RWTexture2D<float2>>)gOceanFft.dstUav;
    const float sign = ((dtid.x + dtid.y) & 1u) != 0 ? -1.0 : 1.0;
    dst[dtid.xy] = spec.Load(int3(dtid.xy, 0)) * (sign * -gOceanFft.choppiness); // λ の符号は Finalize と同じ理由で反転
}

// ---- 1 ディスパッチで 5 段の mip(2×2 平均)を書く。1 グループ = 出力 mip+0 の 16×16 タイル(= 入力 32×32)で、
//      groupshared の縮約で +1..+4 段を続けて書く。旧 CsOceanMip(1 段 1 dispatch)は 4 カスケード×2 枚×8 段 = 64 回の
//      dispatch+バリアで N=128 でも 0.27ms かかっていた(GPU 実測)。こちらは 1 枚 2 回(N=512)で済む。 ----
groupshared float4 gsOceanMipTile[16][16];

[numthreads(16, 16, 1)]
[shader("compute")]
void CsOceanMipChain(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    Texture2D<float4> src = (DescriptorHandle<Texture2D<float4>>)gOceanFft.srcSrv;
    RWTexture2D<float4> dst0 = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav;
    RWTexture2D<float4> dst1 = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav1;
    RWTexture2D<float4> dst2 = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav2;
    RWTexture2D<float4> dst3 = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav3;
    RWTexture2D<float4> dst4 = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav4;
    const uint size0 = gOceanFft.mipSize;
    const uint count = gOceanFft.mipCount;

    // 段 +0: 入力 2×2 → 16×16 タイル
    const int2 p0 = int2(gid.xy) * 16 + int2(gtid.xy);
    float4 v = float4(0.0, 0.0, 0.0, 0.0);
    if (all(uint2(p0) < uint2(size0, size0)))
    {
        const int2 s = p0 * 2;
        v = (src.Load(int3(s, 0)) + src.Load(int3(s + int2(1, 0), 0))
            + src.Load(int3(s + int2(0, 1), 0)) + src.Load(int3(s + int2(1, 1), 0))) * 0.25;
        dst0[p0] = v;
    }
    gsOceanMipTile[gtid.y][gtid.x] = v;
    GroupMemoryBarrierWithGroupSync();

    // 段 +1..+4: タイル内縮約(8×8 → 4×4 → 2×2 → 1×1 スレッドが担当)
    [unroll]
    for (uint level = 1; level < 5; ++level)
    {
        if (count <= level)
        {
            break;
        }
        const uint tile = 16u >> level;          // このレベルでタイルが持つ出力テクセル数(辺)
        const uint size = size0 >> level;        // 出力 mip の辺長
        float4 r = float4(0.0, 0.0, 0.0, 0.0);
        const bool active = gtid.x < tile && gtid.y < tile;
        if (active)
        {
            const uint2 q = gtid.xy * 2;
            r = (gsOceanMipTile[q.y][q.x] + gsOceanMipTile[q.y][q.x + 1]
                + gsOceanMipTile[q.y + 1][q.x] + gsOceanMipTile[q.y + 1][q.x + 1]) * 0.25;
            const int2 p = int2(gid.xy) * int(tile) + int2(gtid.xy);
            if (all(uint2(p) < uint2(size, size)))
            {
                if (level == 1) { dst1[p] = r; }
                else if (level == 2) { dst2[p] = r; }
                else if (level == 3) { dst3[p] = r; }
                else { dst4[p] = r; }
            }
        }
        GroupMemoryBarrierWithGroupSync();      // 全スレッドが読み終えてから上書き
        if (active)
        {
            gsOceanMipTile[gtid.y][gtid.x] = r;
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanMip(uint3 dtid : SV_DispatchThreadID)
{
    const uint size = gOceanFft.mipSize;
    if (dtid.x >= size || dtid.y >= size)
    {
        return;
    }
    Texture2D<float4> src = (DescriptorHandle<Texture2D<float4>>)gOceanFft.srcSrv;
    RWTexture2D<float4> dst = (DescriptorHandle<RWTexture2D<float4>>)gOceanFft.dstUav;
    const int2 s = int2(dtid.xy) * 2;
    const float4 sum = src.Load(int3(s, 0)) + src.Load(int3(s + int2(1, 0), 0))
        + src.Load(int3(s + int2(0, 1), 0)) + src.Load(int3(s + int2(1, 1), 0));
    dst[dtid.xy] = sum * 0.25;
}
