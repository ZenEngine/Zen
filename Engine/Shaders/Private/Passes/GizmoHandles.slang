// トランスフォームギズモのハンドル描画。GizmoPass が CPU テッセレートした三角形群を transient バッファ
// (raw SRV)から SV_VertexID で pull し、tonemap 後の LDR へ深度無視(常に手前)で合成する。
// 立体感は面法線を ddx/ddy から復元したヘッドライトシェーディング(shade=0 のハンドルは無陰影のフラット)。
import ZnShaders.Scene.PerView;

// パス定数(b2)。C++ は生成ミラー(.g.h の gGizmoHandlesCB)を充填し SetPassConstants で供給する。
struct GizmoHandlesPassConstants
{
    uint vertexBufferSrv;    // 頂点 raw バッファ(ByteAddressBuffer)の bindless SRV
    uint vertexBufferOffset; // バッファ先頭からこの draw の頂点範囲までのバイトオフセット
    uint pad0;               // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<GizmoHandlesPassConstants> gGizmoHandles : register(b2);

// GPU 頂点レイアウト(32B)。C++ GizmoPass の GizmoGpuVertex と一致させること。
// [0..11]=position(float3)、[12..15]=shade(float 0..1)、[16..31]=color(float4)。
struct GizmoVsOut
{
    float4 position : SV_Position;
    float3 positionWS : TEXCOORD0;
    float4 color : COLOR0;
    float shade : TEXCOORD1;
};

[shader("vertex")]
GizmoVsOut VsGizmoHandles(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gGizmoHandles.vertexBufferSrv;
    ByteAddressBuffer vertices = handle;
    const uint base = gGizmoHandles.vertexBufferOffset + vertexId * 32;
    const float3 positionWS = asfloat(vertices.Load3(base));
    const float shade = asfloat(vertices.Load(base + 12));
    const float4 color = asfloat(vertices.Load4(base + 16));

    GizmoVsOut output;
    output.position = mul(gViewParams.viewProj, float4(positionWS, 1.0));
    output.positionWS = positionWS;
    output.color = color;
    output.shade = shade;
    return output;
}

[shader("pixel")]
float4 PsGizmoHandles(GizmoVsOut input) : SV_Target0
{
    // 面法線をスクリーン微分から復元(頂点法線なしのフラットシェーディング)。abs で両面扱い。
    const float3 n = normalize(cross(ddx(input.positionWS), ddy(input.positionWS)));
    const float3 l = normalize(gViewParams.cameraWorldPos - input.positionWS);
    const float lit = 0.62 + 0.38 * abs(dot(n, l));
    const float3 rgb = input.color.rgb * lerp(1.0, lit, input.shade);
    return float4(rgb, input.color.a);
}
