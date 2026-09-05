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

import ZnShaders.Scene.MeshVertex; // oct-snorm16 法線・量子化・16B パック(正典。Core.Normal を再公開)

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

    // --- ソース逆量子化(MeshVertex の正典デコード。raw.w = half2 uv はそのまま dst へ写す)---
    const uint offsetBytes = vertexIndex * kMeshVertexStrideBytes;
    const uint4 raw = src.Load4(kMeshVertexHeaderBytes + offsetBytes);
    const MeshVertex srcVertex = LoadMeshVertex(src, offsetBytes);
    const float3 position = srcVertex.position;
    const float3 normal = srcVertex.normal;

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
    const float3 sRaw = QuantizeMeshVertexPositionRaw(skinnedPosition, gSkinning.dstBias, gSkinning.dstStep);
    if (MeshVertexQuantizedOverflows(sRaw))
    {
        RWByteAddressBuffer counter = (DescriptorHandle<RWByteAddressBuffer>)gSkinning.overflowUav;
        uint previous;
        counter.InterlockedAdd(0, 1, previous);
    }
    const int3 s = ClampMeshVertexQuantized(sRaw);
    const uint packedNormal = EncodeOctNormalSnorm16(normalize(skinnedNormal));
    // 接線フレーム 0 =「接線なし」(スキンドは cotangent フォールバック)。uv(raw.w)はソースのまま。
    StoreMeshVertexWords(dst, vertexIndex, PackMeshVertexWords(s, packedNormal, 0u, raw.w));
}
