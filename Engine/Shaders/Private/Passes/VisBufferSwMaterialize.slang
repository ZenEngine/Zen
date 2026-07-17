// VisBuffer SW ラスタの materialize パス。SW ラスタが書いた 64bit バッファ(depth<<32 | payload)を
// **既存の R32_UINT VisBuffer + D32 深度**へ展開する(= 既存リゾルブ・下流は SW 経路を意識しない。凍結契約)。
// payload を SV_Target0(R32_UINT)、depth を SV_Depth(D32 reverse-Z)へ。

struct VisBufferSwMaterializeConstants
{
    uint swVisBufferSrv; // raw: uint64 × width*height(SW ラスタ出力)
    uint outputWidth;
    uint outputHeight;
    uint discardEmpty;   // 1 = ハイブリッドマージ(SW 未書き画素は discard = HW を保持)。0 = Stage1(depth=0 で背景)
};
ConstantBuffer<VisBufferSwMaterializeConstants> gMaterialize : register(b2);

struct MaterializeVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
MaterializeVsOut VsVisBufferSwMaterialize(uint vertexId : SV_VertexID)
{
    MaterializeVsOut output;
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

struct MaterializeOut
{
    uint payload : SV_Target0;
    float depth : SV_Depth;
};

[shader("pixel")]
MaterializeOut PsVisBufferSwMaterialize(MaterializeVsOut input)
{
    const uint2 pixel = uint2(input.position.xy);
    ByteAddressBuffer swVisBuffer = (DescriptorHandle<ByteAddressBuffer>)gMaterialize.swVisBufferSrv;
    const uint pixelIndex = (pixel.y * gMaterialize.outputWidth + pixel.x) * 8;
    const uint2 packed = swVisBuffer.Load2(pixelIndex); // {payload(low 32), depthBits(high 32)}

    if (packed.x == 0 && gMaterialize.discardEmpty != 0)
    {
        discard; // ハイブリッドマージ: SW が書いていない画素は HW の結果を保持(上書きしない)
    }

    MaterializeOut output;
    output.payload = packed.x;        // 下位 32bit = payload(0 = 無効 = クリア値)
    output.depth = asfloat(packed.y); // 上位 32bit = reverse-Z 深度ビット
    if (packed.x == 0)
    {
        output.depth = 0.0; // SW が 1 画素も書いていない = 背景(far。Stage1 = Clear_Store 経路)
    }
    return output;
}
