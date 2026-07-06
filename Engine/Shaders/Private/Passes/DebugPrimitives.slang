// デバッグプリミティブ(ライン)描画。DebugDrawQueue が積んだ線分を LineList で 1 パス描く。
// 頂点はフレームリングの transient バッファ(raw SRV)から SV_VertexID で pull する
// (IA/InputLayout は無い=vertex pulling 規約)。tonemap 後の LDR へ合成。深度テストは PS で手動
// (シーン深度 SRV を Load して reverse-Z 比較。enableDepthTest=0 は常に手前)。
import ZnShaders.Scene.PerView;

// パス定数(b2)。C++ は生成ミラー(.g.h の gDebugPrimitivesCB)を充填し SetPassConstants で供給する。
struct DebugPrimitivesPassConstants
{
    uint vertexBufferSrv;   // 頂点 raw バッファ(ByteAddressBuffer)の bindless SRV
    uint vertexBufferOffset; // バッファ先頭からこの draw の頂点範囲までのバイトオフセット
    uint depthTextureIndex; // シーン深度(R32_Float, reverse-Z)の SRV
    uint enableDepthTest;   // 0 = 常に手前 / 1 = シーン深度で隠す
};
ConstantBuffer<DebugPrimitivesPassConstants> gDebugPrimitives : register(b2);

// GPU 頂点レイアウト(32B)。C++ DebugDrawPass の DebugGpuVertex と一致させること。
// [0..11]=position(float3)、[12..15]=pad、[16..31]=color(float4)。
struct DebugVsOut
{
    float4 position : SV_Position;
    float4 color : COLOR0;
};

[shader("vertex")]
DebugVsOut VsDebugPrimitives(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gDebugPrimitives.vertexBufferSrv;
    ByteAddressBuffer vertices = handle;
    const uint base = gDebugPrimitives.vertexBufferOffset + vertexId * 32;
    const float3 positionWS = asfloat(vertices.Load3(base));
    const float4 color = asfloat(vertices.Load4(base + 16));

    DebugVsOut output;
    output.position = mul(gViewParams.viewProj, float4(positionWS, 1.0));
    output.color = color;
    return output;
}

[shader("pixel")]
float4 PsDebugPrimitives(DebugVsOut input) : SV_Target0
{
    if (gDebugPrimitives.enableDepthTest != 0)
    {
        const int2 pixel = int2(input.position.xy);
        DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gDebugPrimitives.depthTextureIndex;
        Texture2D<float4> depthTex = depthHandle;
        const float sceneDepth = depthTex.Load(int3(pixel, 0)).x;
        // reverse-Z: 大きいほど手前。線の深度がシーンより奥(小さい)なら隠す。
        if (input.position.z < sceneDepth)
        {
            discard;
        }
    }
    return input.color;
}
