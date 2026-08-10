// ビューポート右上のワールド座標軸ナビ表示(ViewAxesPass)。CPU が NDC 直書きでテッセレートした
// 三角形群を transient バッファ(raw SRV)から SV_VertexID で pull し、tonemap 後の LDR へ
// 深度無視(常に手前)のストレートアルファで合成する。ビュー行列は使わない(頂点は NDC 確定済み)。

// パス定数(b2)。C++ は生成ミラー(.g.h の gViewAxesCB)を充填し SetPassConstants で供給する。
struct ViewAxesPassConstants
{
    uint vertexBufferSrv;    // 頂点 raw バッファ(ByteAddressBuffer)の bindless SRV
    uint vertexBufferOffset; // バッファ先頭からこの draw の頂点範囲までのバイトオフセット
    uint pad0;               // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<ViewAxesPassConstants> gViewAxes : register(b2);

// GPU 頂点レイアウト(24B)。C++ ViewAxesPass の ViewAxesGpuVertex と一致させること。
// [0..7]=position(float2 NDC)、[8..23]=color(float4 ストレートアルファ)。
struct ViewAxesVsOut
{
    float4 position : SV_Position;
    float4 color : COLOR0;
};

[shader("vertex")]
ViewAxesVsOut VsViewAxes(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gViewAxes.vertexBufferSrv;
    ByteAddressBuffer vertices = handle;
    const uint base = gViewAxes.vertexBufferOffset + vertexId * 24;
    const float2 ndc = asfloat(vertices.Load2(base));
    const float4 color = asfloat(vertices.Load4(base + 8));

    ViewAxesVsOut output;
    output.position = float4(ndc, 0.0, 1.0);
    output.color = color;
    return output;
}

[shader("pixel")]
float4 PsViewAxes(ViewAxesVsOut input) : SV_Target0
{
    return input.color;
}
