// 環境 BRDF LUT 生成 CS(split-sum 近似の第 2 項。Karis 2013 "Real Shading in Unreal Engine 4")。
// 各テクセル = (NoV, roughness) に対する GGX スペキュラ積分の scale/bias:
//   PrefilteredColor * (F0 * lut.x + lut.y)
// SkyLight(IBL)のスペキュラ項が参照する。ビュー/シーン非依存なので一度だけ生成すればよい。
// 出力想定: 128x32 以上の RG16F(精度重視なら 256x256)。

// パス定数(b2)。C++ は生成ミラー(.g.h の gEnvBrdfConstantsCB)を充填し SetPassConstants で供給する。
struct EnvBrdfLutPassConstants
{
    uint outputUavIndex; // 出力 RWTexture2D<float2> の UAV
    uint lutWidth;       // x = NoV
    uint lutHeight;      // y = roughness
    uint pad0;           // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
};
ConstantBuffer<EnvBrdfLutPassConstants> gEnvBrdfConstants : register(b2);

static const uint kSampleCount = 1024;
import ZnShaders.Shading.EnvBrdf; // IntegrateEnvBrdf(split-sum 第 2 項の正典)


[numthreads(8, 8, 1)]
[shader("compute")]
void CsEnvBrdfLut(uint2 pixCoord : SV_DispatchThreadID)
{
    if (pixCoord.x >= gEnvBrdfConstants.lutWidth || pixCoord.y >= gEnvBrdfConstants.lutHeight)
    {
        return;
    }

    // テクセル中心でパラメータ化(NoV=0 の特異点をサンプル点から外す)。
    const float nDotV = (float(pixCoord.x) + 0.5) / float(gEnvBrdfConstants.lutWidth);
    const float roughness = (float(pixCoord.y) + 0.5) / float(gEnvBrdfConstants.lutHeight);

    DescriptorHandle<RWTexture2D<float2>> outputHandle =
        (DescriptorHandle<RWTexture2D<float2>>)gEnvBrdfConstants.outputUavIndex;
    RWTexture2D<float2> output = outputHandle;
    output[pixCoord] = IntegrateEnvBrdf(nDotV, roughness, kSampleCount);
}
