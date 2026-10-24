// 解像度変換(内部解像度 → 出力解像度)のフルスクリーンリサンプル。
// - PsResampleColor: 色(HDR/LDR)をバイリニアで出力サイズへ(アップスケーラ不在時のフォールバック)。
// - PsResampleDepth: 深度(reverse-Z)をポイントで出力サイズへ(出力解像度で動くオーバーレイの深度テスト用。
//   Load(pixel) で読むパスがあるため、深度も出力サイズに揃える)。
// サンプラは GlobalRootSignature の静的サンプラ(s0 = PointClamp / s2 = LinearClamp)。

import ZnShaders.Core.FullscreenTriangle;

// パス定数(b2)。C++ は生成ミラー(.g.h の gResampleConstantsCB)を充填する。
struct ResamplePassConstants
{
    uint sourceIndex;  // 入力テクスチャの SRV
    float outputTexelSizeX; // 1 / 出力幅
    float outputTexelSizeY; // 1 / 出力高さ
    uint pad0;         // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
};
ConstantBuffer<ResamplePassConstants> gResampleConstants : register(b2);

SamplerState gResamplePointClampSampler : register(s0);
SamplerState gResampleLinearClampSampler : register(s2);

[shader("vertex")]
FullscreenVsOut VsResample(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

float2 OutputUv(FullscreenVsOut input)
{
    // SV_Position はピクセル中心(+0.5)済み。入力と出力の画角は同じ = 正規化 uv をそのまま対応させる。
    return input.position.xy * float2(gResampleConstants.outputTexelSizeX, gResampleConstants.outputTexelSizeY);
}

[shader("pixel")]
float4 PsResampleColor(FullscreenVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float4>> sourceHandle = (DescriptorHandle<Texture2D<float4>>)gResampleConstants.sourceIndex;
    Texture2D<float4> source = sourceHandle;
    return source.SampleLevel(gResampleLinearClampSampler, OutputUv(input), 0);
}

[shader("pixel")]
float PsResampleDepth(FullscreenVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float>> sourceHandle = (DescriptorHandle<Texture2D<float>>)gResampleConstants.sourceIndex;
    Texture2D<float> source = sourceHandle;
    return source.SampleLevel(gResamplePointClampSampler, OutputUv(input), 0);
}
