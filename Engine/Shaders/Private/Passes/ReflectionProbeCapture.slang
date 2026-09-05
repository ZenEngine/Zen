// ReflectionProbe のキャプチャ補助パス。シーンを 6 面レンダリングした結果(lit HDR + 深度)を
// プローブのソースキューブマップの 1 面へ書き込む。深度が遠平面(reverse-Z: 0)の画素は
// ジオメトリ無し=スカイなので、SkyLight のソースキューブ(手続きスカイ)をその方向でサンプルして
// 合成する(キャプチャのミニパイプラインはスカイ合成パスを省略しているため、ここで補完する)。
// 後段(SH9 / GGX プリフィルタ)は SkyLightCapture.slang の CS を共用する。

// パス定数(b2)。C++ は生成ミラー(.g.h の gProbeFaceCopyCB)を充填し SetPassConstants で供給する。
struct ProbeFaceCopyPassConstants
{
    uint litColorIndex; // 面レンダリング結果(RGBA16F、リニア HDR)の SRV
    uint depthIndex;    // 面レンダリングの深度(R32_Float、reverse-Z)の SRV
    uint skyCubeIndex;  // SkyLight ソースキューブ(TextureCube)の SRV(0xFFFFFFFF = スカイ無し)
    uint outputUavIndex; // プローブのソースキューブ(RWTexture2DArray)の UAV
    uint faceIndex;     // 書き込み先キューブ面(0..5)
    uint faceSize;      // 面の解像度
    uint pad0;          // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<ProbeFaceCopyPassConstants> gProbeFaceCopy : register(b2);

SamplerState gProbeLinearClampSampler : register(s2);

// D3D キューブ面 index(+X,-X,+Y,-Y,+Z,-Z)と面内 uv([-1,1]、v は下向き)→ ワールド方向。
// SkyLightCapture.slang の CubeFaceDirection と同一(キューブ規約の単一定義は将来の整理)。
float3 ProbeCubeFaceDirection(uint face, float2 uv)
{
    switch (face)
    {
    case 0: return float3( 1.0, -uv.y, -uv.x);
    case 1: return float3(-1.0, -uv.y,  uv.x);
    case 2: return float3( uv.x,  1.0,  uv.y);
    case 3: return float3( uv.x, -1.0, -uv.y);
    case 4: return float3( uv.x, -uv.y,  1.0);
    default: return float3(-uv.x, -uv.y, -1.0);
    }
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsProbeFaceCopy(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint faceSize = gProbeFaceCopy.faceSize;
    if (dispatchThreadId.x >= faceSize || dispatchThreadId.y >= faceSize)
    {
        return;
    }
    // 面レンダリングは通常の右手系カメラ(right × up = back)で行う。D3D キューブ面は「内側から見て
    // 左右反転」で格納する規約(+X 面の u は -Z 向き)なので、書き込み時に x を反転して合わせる。
    // (ビュー行列側を鏡映にすると画面上の巻き順が反転し、Back カリングが表面を全部消す。)
    const int3 pixel = int3(int(faceSize - 1 - dispatchThreadId.x), int(dispatchThreadId.y), 0);

    DescriptorHandle<Texture2D<float4>> litHandle = (DescriptorHandle<Texture2D<float4>>)gProbeFaceCopy.litColorIndex;
    Texture2D<float4> lit = litHandle;
    float3 color = lit.Load(pixel).rgb;

    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gProbeFaceCopy.depthIndex;
    Texture2D<float4> depthTex = depthHandle;
    const float depth = depthTex.Load(pixel).x;

    // reverse-Z: 0 = 遠平面 = ジオメトリ無し → スカイで補完(スカイ無しなら lit のクリア値のまま)。
    if (depth <= 0.0 && gProbeFaceCopy.skyCubeIndex != 0xFFFFFFFF)
    {
        const float2 faceUv = ((float2(dispatchThreadId.xy) + 0.5) / float(faceSize)) * 2.0 - 1.0;
        const float3 dir = normalize(ProbeCubeFaceDirection(gProbeFaceCopy.faceIndex, faceUv));
        DescriptorHandle<TextureCube<float4>> skyHandle = (DescriptorHandle<TextureCube<float4>>)gProbeFaceCopy.skyCubeIndex;
        TextureCube<float4> skyCube = skyHandle;
        color = skyCube.SampleLevel(gProbeLinearClampSampler, dir, 0).rgb;
    }

    DescriptorHandle<RWTexture2DArray<float4>> outputHandle = (DescriptorHandle<RWTexture2DArray<float4>>)gProbeFaceCopy.outputUavIndex;
    RWTexture2DArray<float4> output = outputHandle;
    output[uint3(dispatchThreadId.xy, gProbeFaceCopy.faceIndex)] = float4(color, 1.0);
}
