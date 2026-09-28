// **地形 編集レイヤー合成 CS**(ProceduralLandscape.md §3.2。CPU 正本 = ZnTerrainCook/EditLayerCompose.h)。
// LOD0 セクタ 1 個: composed = base(float32 = 取り込み高さ m)+ heightAlpha × heightUnit × delta(int16)。
// 出力 (1) composed R32F(WorldData 再計算・親ノードの間引き・読み戻し用)(2) ノードの R16_UNORM 高さ
// (= cook の QuantizeTerrainHeights と同じ式: round(saturate((h − offset) / scale) × 65535))。
// 演算順・丸めは CPU と同一(precise = FMA 縮約禁止)なので量子化後にバイト一致する(RendererTests が固定)。
// 穴(base ≥ 3e38)は穴のまま(R16 は cook と同じく min = 0 に落とす)。
struct TerrainEditComposeConstants
{
    uint baseSrv;        // Texture2D<float> R32F 257²(取り込み高さ m。穴 = FLT_MAX)
    uint deltaSrv;       // Texture2D<int> R16_SINT 257²(Paint 層の差分。0xFFFFFFFF = 無し)
    uint composedUav;    // RWTexture2D<float> R32F 257²
    uint heightUav;      // RWTexture2D<float> R16_UNORM 257²(ノードの高さテクスチャ本体)

    float heightAlpha;   // 層の強さ(−1..1)
    float heightUnit;    // int16 1 単位 = m
    float heightOffset;  // 量子化 offset(product 全体 min)
    float heightScale;   // 量子化 scale(product 全体 max − min)

    uint samples;        // 257
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<TerrainEditComposeConstants> gEditCompose : register(b2);

static const float kHoleHeight = 3.0e38;

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainEditCompose(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gEditCompose.samples || dtid.y >= gEditCompose.samples)
    {
        return;
    }
    Texture2D<float> baseTex = (DescriptorHandle<Texture2D<float>>)gEditCompose.baseSrv;
    RWTexture2D<float> composed = (DescriptorHandle<RWTexture2D<float>>)gEditCompose.composedUav;
    RWTexture2DArray<float> heightOut = (DescriptorHandle<RWTexture2DArray<float>>)gEditCompose.heightUav; // ノード層の 1 スライスビュー

    const int3 p = int3(dtid.xy, 0);
    precise float h = baseTex.Load(p);
    if (h < kHoleHeight && gEditCompose.deltaSrv != 0xFFFFFFFFu)
    {
        Texture2D<int> deltaTex = (DescriptorHandle<Texture2D<int>>)gEditCompose.deltaSrv;
        // CPU: scale = alpha × unit; contribution = scale × float(delta); h = h + contribution。
        precise float scale = gEditCompose.heightAlpha * gEditCompose.heightUnit;
        precise float contribution = scale * float(deltaTex.Load(p));
        h = h + contribution;
    }
    composed[dtid.xy] = h;

    // QuantizeTerrainHeights と同じ: 穴は min(= offset → 0)、t = clamp((h − offset) × inv, 0, 1)、round(t × 65535)。
    precise float inv = gEditCompose.heightScale != 0.0 ? 1.0 / gEditCompose.heightScale : 0.0;
    precise float hq = h >= kHoleHeight ? gEditCompose.heightOffset : h;
    precise float t = clamp((hq - gEditCompose.heightOffset) * inv, 0.0, 1.0);
    // CPU: uint16(t × 65535 + 0.5)(切り捨て)。HLSL round は偶数丸めなので使わない。
    precise float qf = t * 65535.0 + 0.5;
    const uint q = uint(qf);
    heightOut[uint3(dtid.xy, 0)] = float(q) / 65535.0;
}
