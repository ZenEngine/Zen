// 環境 BRDF LUT 生成 CS(split-sum 近似の第 2 項。Karis 2013 "Real Shading in Unreal Engine 4")。
// 各テクセル = (NoV, roughness) に対する GGX スペキュラ積分の scale/bias:
//   PrefilteredColor * (F0 * lut.x + lut.y)
// SkyLight(IBL)のスペキュラ項が参照する。ビュー/シーン非依存なので一度だけ生成すればよい。
// 出力想定: 128x32 以上の RG16F(UE は 128x32、精度重視なら 256x256)。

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
static const float PI = 3.1415926535897932384626433832795;

// Van der Corput 基数反転 + Hammersley 点列(準モンテカルロの低食い違い量列)。
float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    bits = ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
    return float(bits) * 2.3283064365386963e-10; // / 0x100000000
}

float2 Hammersley(uint i, uint count)
{
    return float2(float(i) / float(count), RadicalInverseVdC(i));
}

// GGX(Trowbridge-Reitz)の重点サンプリング。接空間(N = +Z)のハーフベクトルを返す。
float3 ImportanceSampleGGX(float2 xi, float roughness)
{
    const float a = roughness * roughness;

    const float phi = 2.0 * PI * xi.x;
    const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    const float sinTheta = sqrt(1.0 - cosTheta * cosTheta);

    return float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
}

// Smith 幾何減衰(IBL 用: k = a / 2。Karis の解析照明用 k=(r+1)^2/8 とは異なることに注意)。
float GSmithIbl(float roughness, float nDotV, float nDotL)
{
    const float a = roughness * roughness;
    const float k = a * 0.5;
    const float gV = nDotV / (nDotV * (1.0 - k) + k);
    const float gL = nDotL / (nDotL * (1.0 - k) + k);
    return gV * gL;
}

// (NoV, roughness) に対する環境 BRDF の積分。x = F0 スケール、y = バイアス。
float2 IntegrateEnvBrdf(float nDotV, float roughness)
{
    // 接空間: N = +Z。V は xz 平面に置く(等方 BRDF なので一般性を失わない)。
    const float3 v = float3(sqrt(1.0 - nDotV * nDotV), 0.0, nDotV);

    float scale = 0.0;
    float bias = 0.0;
    for (uint i = 0; i < kSampleCount; ++i)
    {
        const float2 xi = Hammersley(i, kSampleCount);
        const float3 h = ImportanceSampleGGX(xi, roughness);
        const float3 l = 2.0 * dot(v, h) * h - v;

        const float nDotL = saturate(l.z);
        const float nDotH = saturate(h.z);
        const float vDotH = saturate(dot(v, h));
        if (nDotL > 0.0)
        {
            const float g = GSmithIbl(roughness, nDotV, nDotL);
            // pdf 打ち消し済みの可視性項: G * VoH / (NoH * NoV)
            const float gVis = g * vDotH / (nDotH * nDotV);
            const float fresnelComplement = pow(1.0 - vDotH, 5.0); // Schlick の (1 - VoH)^5

            scale += (1.0 - fresnelComplement) * gVis;
            bias += fresnelComplement * gVis;
        }
    }
    return float2(scale, bias) / float(kSampleCount);
}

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
    output[pixCoord] = IntegrateEnvBrdf(nDotV, roughness);
}
