// **コンピュートスキニング(pre-skinning cache)**。ソースの 16B パック頂点(MeshVertexPack.h と
// 1 バイト契約)を palette(float3x4 row-major)で変形し、**同一フォーマット**の per-instance
// バッファへ再量子化して書く。以降の全読みパス(カリング/VisBuffer/シャドウ/velocity/RT SNORM
// 直読み)は vertexBufferSrv の差し替えだけで無改造(id Tech の統一スキニングプリパスと同型)。
//
// レイアウト契約(MeshVertexPack.h / ZnShaders.Scene.MeshVertex と 1:1):
//   ヘッダ 32B: float3 bias @0 / float step @12 / 予約
//   頂点 16B : int16 pos[3]+pad @0 / oct-snorm16 normal @8 / half2 uv @12
// dst のヘッダは CPU が確保時に書き込み済み(cook の quantBounds 由来・毎フレーム不変=velocity の
// 格子が跳ばない)。CS はヘッダを書かない。
// 範囲超過(cook validation をすり抜けたポーズ)は clamp した上で overflow counter へ加算し、
// CPU が読み出して警告する(黙って壊れない)。

// パス定数(b2)。C++ は生成ミラー(Skinning.CsSkinning.g.h)を充填する。
struct SkinningConstants
{
    uint srcVertexSrv;  // ByteAddressBuffer(ソース頂点。32B ヘッダ+16B×N)
    uint weightsSrv;    // ByteAddressBuffer(SkinWeight 16B×N: u16 joints[4] + u16 weights[4])
    uint paletteSrv;    // ByteAddressBuffer(float3x4 = 48B × 総 skin joint)
    uint dstUav;        // RWByteAddressBuffer(スキン済み頂点。同レイアウト)
    uint overflowUav;   // RWByteAddressBuffer(uint @0 = 量子化範囲超過の頂点数)
    uint paletteOffset; // palette 配列内のこのインスタンスの先頭 joint index
    uint vertexCount;
    uint _pad0;
    float3 dstBias;     // dst ヘッダと同値(再量子化用)
    float dstStep;
};
ConstantBuffer<SkinningConstants> gSkinning : register(b2);

// oct デコード(格納は snorm16。ZnShaders.Scene.MeshVertex と対称)。
float3 DecodeOctNormal(uint packed)
{
    const int nx16 = (int)(packed << 16) >> 16;
    const int ny16 = (int)packed >> 16;
    float2 e = float2(nx16, ny16) / 32767.0;
    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0)
    {
        const float ox = (1.0 - abs(n.y)) * (n.x >= 0.0 ? 1.0 : -1.0);
        const float oy = (1.0 - abs(n.x)) * (n.y >= 0.0 ? 1.0 : -1.0);
        n.x = ox;
        n.y = oy;
    }
    return normalize(n);
}

// oct エンコード(MeshVertexPack.h EncodeOctNormalSnorm16 と対称。round(clamped·32767))。
uint EncodeOctNormal(float3 n)
{
    const float absSum = abs(n.x) + abs(n.y) + abs(n.z);
    const float inv = absSum > 0.0 ? 1.0 / absSum : 0.0;
    float ex = n.x * inv;
    float ey = n.y * inv;
    if (n.z < 0.0)
    {
        const float ox = (1.0 - abs(ey)) * (ex >= 0.0 ? 1.0 : -1.0);
        const float oy = (1.0 - abs(ex)) * (ey >= 0.0 ? 1.0 : -1.0);
        ex = ox;
        ey = oy;
    }
    const int sx = (int)round(clamp(ex, -1.0, 1.0) * 32767.0);
    const int sy = (int)round(clamp(ey, -1.0, 1.0) * 32767.0);
    return (uint(sx) & 0xFFFF) | (uint(sy) << 16);
}

// palette の 1 行(float4)を読む。base = joint の 48B 先頭。
float4 LoadPaletteRow(ByteAddressBuffer palette, uint baseBytes, uint row)
{
    return asfloat(palette.Load4(baseBytes + row * 16));
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsSkinning(uint3 dispatchThreadId: SV_DispatchThreadID)
{
    const uint vertexIndex = dispatchThreadId.x;
    if (vertexIndex >= gSkinning.vertexCount)
    {
        return;
    }
    ByteAddressBuffer src = (DescriptorHandle<ByteAddressBuffer>)gSkinning.srcVertexSrv;
    ByteAddressBuffer weights = (DescriptorHandle<ByteAddressBuffer>)gSkinning.weightsSrv;
    ByteAddressBuffer palette = (DescriptorHandle<ByteAddressBuffer>)gSkinning.paletteSrv;
    RWByteAddressBuffer dst = (DescriptorHandle<RWByteAddressBuffer>)gSkinning.dstUav;

    // --- ソース逆量子化 ---
    const float3 srcBias = asfloat(src.Load3(0));
    const float srcStep = asfloat(src.Load(12));
    const uint4 raw = src.Load4(32 + vertexIndex * 16);
    const int sx = (int)(raw.x << 16) >> 16;
    const int sy = (int)raw.x >> 16;
    const int sz = (int)(raw.y << 16) >> 16;
    const float3 position = srcBias + float3(sx, sy, sz) * srcStep;
    const float3 normal = DecodeOctNormal(raw.z);

    // --- 4 影響ブレンド(unorm16 重み。位置は行ごと、法線は 3x3 部)---
    const uint2 weightRaw = weights.Load2(vertexIndex * 16);      // joints[4]
    const uint2 weightRaw2 = weights.Load2(vertexIndex * 16 + 8); // weights[4]
    const uint joints[4] = {
        weightRaw.x & 0xFFFF, weightRaw.x >> 16, weightRaw.y & 0xFFFF, weightRaw.y >> 16 };
    const uint weightBits[4] = {
        weightRaw2.x & 0xFFFF, weightRaw2.x >> 16, weightRaw2.y & 0xFFFF, weightRaw2.y >> 16 };

    float3 skinnedPosition = float3(0.0, 0.0, 0.0);
    float3 skinnedNormal = float3(0.0, 0.0, 0.0);
    [unroll]
    for (uint influence = 0; influence < 4; ++influence)
    {
        if (weightBits[influence] == 0)
        {
            continue;
        }
        const float w = float(weightBits[influence]) / 65535.0;
        const uint baseBytes = (gSkinning.paletteOffset + joints[influence]) * 48;
        const float4 row0 = LoadPaletteRow(palette, baseBytes, 0);
        const float4 row1 = LoadPaletteRow(palette, baseBytes, 1);
        const float4 row2 = LoadPaletteRow(palette, baseBytes, 2);
        const float4 p = float4(position, 1.0);
        skinnedPosition += w * float3(dot(row0, p), dot(row1, p), dot(row2, p));
        skinnedNormal += w * float3(
            dot(row0.xyz, normal), dot(row1.xyz, normal), dot(row2.xyz, normal));
    }

    // --- dst 再量子化(s = round((p - bias)/step)。範囲超過は clamp+カウント)---
    const float3 sFloat = round((skinnedPosition - gSkinning.dstBias) / gSkinning.dstStep);
    const bool overflow = any(sFloat < -32768.0) || any(sFloat > 32767.0);
    if (overflow)
    {
        RWByteAddressBuffer counter = (DescriptorHandle<RWByteAddressBuffer>)gSkinning.overflowUav;
        uint previous;
        counter.InterlockedAdd(0, 1, previous);
    }
    const int3 s = int3(clamp(sFloat, -32768.0, 32767.0));
    const uint packedXY = (uint(s.x) & 0xFFFF) | (uint(s.y) << 16);
    const uint packedZ = uint(s.z) & 0xFFFF; // 上位 16bit = 接線フレーム 0 =「接線なし」(スキンドは cotangent フォールバック)
    const uint packedNormal = EncodeOctNormal(normalize(skinnedNormal));

    dst.Store4(32 + vertexIndex * 16, uint4(packedXY, packedZ, packedNormal, raw.w));
}
