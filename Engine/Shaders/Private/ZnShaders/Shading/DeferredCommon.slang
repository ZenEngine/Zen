// Deferred ライティングの共有ヘルパ(ブルートフォースの DeferredLighting.slang と
// クラスタ版 ClusteredLighting.slang が共有する)。グローバル(b2/b1)へは依存しない純関数のみ。
module "ZnShaders.Shading.DeferredCommon";
import ZnShaders.Shading.Brdf;

// G-Buffer 法線の octahedral デコード(RG16F → ワールド法線)。
public float3 OctDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

// C++ ZnRenderer/GpuLight.h と一致(各 32B)。
public struct GpuDirectionalLight
{
    public float3 color;
    public float intensity;
    public float3 direction; // 進行方向
};

public struct GpuPointLight
{
    public float3 color;
    public float intensity;
    public float3 position;
    public float radius; // 減衰半径
};

public GpuDirectionalLight LoadDirectionalLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 32;
    GpuDirectionalLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.direction = asfloat(buffer.Load3(base + 16));
    return l;
}

public GpuPointLight LoadPointLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 32;
    GpuPointLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.position = asfloat(buffer.Load3(base + 16));
    l.radius = asfloat(buffer.Load(base + 28));
    return l;
}

// ポイントライトの距離減衰(半径でフェード、逆二乗の代替の簡易 falloff^2)。
public float PointAttenuation(float dist, float radius)
{
    const float falloff = saturate(1.0 - dist / max(radius, 1e-4));
    return falloff * falloff;
}

// C++ ZnRenderer/GpuLight.h の GpuSpotLight と一致(64B)。
public struct GpuSpotLight
{
    public float3 color;
    public float intensity;
    public float3 position;
    public float radius;
    public float3 direction; // 円錐の進行方向
    public float cosInner;
    public float cosOuter;
};

public GpuSpotLight LoadSpotLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 64;
    GpuSpotLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.position = asfloat(buffer.Load3(base + 16));
    l.radius = asfloat(buffer.Load(base + 28));
    l.direction = asfloat(buffer.Load3(base + 32));
    l.cosInner = asfloat(buffer.Load(base + 44));
    l.cosOuter = asfloat(buffer.Load(base + 48));
    return l;
}

// 円錐の減衰係数(1=内角内, 0=外角外, 縁は smooth)。lightDir は面→光源の正規化方向、
// spotDir は円錐の進行方向。光源→面(=-lightDir)と spotDir の角度で判定する。
public float SpotConeAttenuation(float3 spotDir, float3 lightDir, float cosInner, float cosOuter)
{
    const float cd = dot(normalize(spotDir), -lightDir);
    return smoothstep(cosOuter, cosInner, cd);
}

// 直接光の BRDF 評価(GGX スペキュラ + Lambert ディフューズ)。l は光源へ向かう正規化方向。
// 返り値に光源の放射輝度(color × intensity × 減衰)を掛けて加算する。
public float3 EvaluateDirectBrdf(float3 n, float3 v, float3 l, float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    const float nDotL = saturate(dot(n, l));
    if (nDotL <= 0.0)
    {
        return 0.0;
    }
    const float3 h = normalize(v + l);
    const float nDotH = saturate(dot(n, h));
    const float lDotH = saturate(dot(l, h));

    const float3 specular = SpecularD(alpha, nDotH) * SpecularV(alpha, nDotV, nDotL) * SpecularF(f0, lDotH);
    const float3 diffuse = diffuseColor * Diffuse();
    return (diffuse + specular) * nDotL;
}

// 放射照度 SH9 の評価(SkyLightCapture.slang の ShBasis と同一基底)。
// 係数は cosine 畳み込みと 1/π を焼き込み済みなので、この和がそのまま diffuse 係数になる。
public float3 EvaluateIrradianceSh(uint bufferIndex, float3 n)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer sh = handle;

    float y[9];
    y[0] = 0.282095;
    y[1] = 0.488603 * n.y;
    y[2] = 0.488603 * n.z;
    y[3] = 0.488603 * n.x;
    y[4] = 1.092548 * n.x * n.y;
    y[5] = 1.092548 * n.y * n.z;
    y[6] = 0.315392 * (3.0 * n.z * n.z - 1.0);
    y[7] = 1.092548 * n.x * n.z;
    y[8] = 0.546274 * (n.x * n.x - n.y * n.y);

    float3 irradiance = 0.0;
    for (uint i = 0; i < 9; ++i)
    {
        irradiance += asfloat(sh.Load4(i * 16).xyz) * y[i];
    }
    return max(irradiance, 0.0); // L2 近似のリンギングで負になり得る
}
