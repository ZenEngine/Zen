// スカイライト(IBL)キャプチャ CS 群。equirectangular(パノラマ .hdr/.exr)テクスチャから
//   1. CsEquirectToCube   : 環境キューブマップ(ソース)を焼く
//   2. CsSkyIrradianceSh  : ディフューズ放射照度を SH9(L2)へ射影(バッファ 9×float4)
//   3. CsPrefilterEnvMap  : GGX プリフィルタ済みスペキュラキューブマップ(ミップ=roughness)を焼く
// いずれもソース/シーン変更時に一度だけ実行する(SkyLightFeature::CaptureFromEquirect)。
// 消費側: ディフューズ = SH9 評価、スペキュラ = prefiltered.SampleLevel(R, roughness*(mips-1)) ×
// EnvBRDF LUT(EnvBrdfLut.slang)の split-sum。

static const float PI = 3.1415926535897932384626433832795;

// GlobalRootSignature の静的サンプラ。equirect の経度は wrap が正しい(s3)。キューブは clamp(s2)。
SamplerState gCaptureLinearClamp : register(s2);
SamplerState gCaptureLinearWrap : register(s3);

// キューブフェイス(D3D 順: +X -X +Y -Y +Z -Z)の (face, uv[0,1]) → 方向ベクトル。
float3 CubeDirection(uint face, float2 uv)
{
    const float2 st = uv * 2.0 - 1.0; // [-1, 1]
    switch (face)
    {
    case 0: return normalize(float3(1.0, -st.y, -st.x));  // +X
    case 1: return normalize(float3(-1.0, -st.y, st.x));  // -X
    case 2: return normalize(float3(st.x, 1.0, st.y));    // +Y
    case 3: return normalize(float3(st.x, -1.0, -st.y));  // -Y
    case 4: return normalize(float3(st.x, -st.y, 1.0));   // +Z
    default: return normalize(float3(-st.x, -st.y, -1.0)); // -Z
    }
}

// 方向 → equirectangular UV(u = 経度 [0,1]、v = 緯度 [0,1]。+Y を上とする)。
float2 DirectionToEquirectUv(float3 dir)
{
    const float u = atan2(dir.z, dir.x) * (0.5 / PI) + 0.5;
    const float v = acos(clamp(dir.y, -1.0, 1.0)) / PI;
    return float2(u, v);
}

//----------------------------------------------------------------------------------------------------------------
// 1) equirect → 環境キューブマップ(ソース)。Dispatch: (faceSize/8, faceSize/8, 6)

struct EquirectToCubePassConstants
{
    uint equirectSrvIndex; // 入力 equirect(2D、HDR)
    uint outputUavIndex;   // 出力 RWTexture2DArray<float4>(6 スライス)
    uint faceSize;
    uint pad0;
};
ConstantBuffer<EquirectToCubePassConstants> gEquirectToCube : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsEquirectToCube(uint3 threadId : SV_DispatchThreadID)
{
    if (threadId.x >= gEquirectToCube.faceSize || threadId.y >= gEquirectToCube.faceSize)
    {
        return;
    }

    DescriptorHandle<Texture2D<float4>> equirectHandle = (DescriptorHandle<Texture2D<float4>>)gEquirectToCube.equirectSrvIndex;
    Texture2D<float4> equirect = equirectHandle;
    DescriptorHandle<RWTexture2DArray<float4>> outputHandle = (DescriptorHandle<RWTexture2DArray<float4>>)gEquirectToCube.outputUavIndex;
    RWTexture2DArray<float4> output = outputHandle;

    const float2 uv = (float2(threadId.xy) + 0.5) / float(gEquirectToCube.faceSize);
    const float3 dir = CubeDirection(threadId.z, uv);
    // 経度の継ぎ目は wrap サンプラで解決。緯度端(極)は clamp 挙動が欲しいが、v=0/1 近傍は
    // 全方位が同一点に収束するため wrap の折り返し誤差は視認されない。
    const float3 radiance = equirect.SampleLevel(gCaptureLinearWrap, DirectionToEquirectUv(dir), 0).rgb;
    output[threadId] = float4(radiance, 1.0);
}

//----------------------------------------------------------------------------------------------------------------
// 2) ディフューズ放射照度の SH9(L2)射影。Dispatch: (1, 1, 1) — 単一グループで縮約する。
// 出力バッファ(RWByteAddressBuffer): float4 × 9(xyz = 係数 RGB、w = 未使用)。
// 係数には cosine 畳み込み(Â_l = {π, 2π/3, π/4})まで含めるので、消費側は
// irradiance/π = Σ sh[i] * Y_i(N) をそのまま diffuse に使える(除算 π 込み)。

struct IrradianceShPassConstants
{
    uint sourceCubeSrvIndex; // 環境キューブマップ(TextureCube)
    uint outputUavIndex;     // 出力 raw バッファ UAV(144B = float4×9)
    uint pad0;
    uint pad1;
};
ConstantBuffer<IrradianceShPassConstants> gIrradianceSh : register(b2);

static const uint kShThreads = 64;
static const uint kShGridSize = 16; // 6 面 × 16×16 = 1536 方向を kShThreads で分担

groupshared float3 gShScratch[kShThreads][9];

void ShBasis(float3 d, out float y[9])
{
    // 実数 SH 基底(L0..L2)の定数。d は正規化済み。
    y[0] = 0.282095;
    y[1] = 0.488603 * d.y;
    y[2] = 0.488603 * d.z;
    y[3] = 0.488603 * d.x;
    y[4] = 1.092548 * d.x * d.y;
    y[5] = 1.092548 * d.y * d.z;
    y[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
    y[7] = 1.092548 * d.x * d.z;
    y[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}

[numthreads(kShThreads, 1, 1)]
[shader("compute")]
void CsSkyIrradianceSh(uint threadIndex : SV_GroupIndex)
{
    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gIrradianceSh.sourceCubeSrvIndex;
    TextureCube<float4> source = cubeHandle;

    float3 sh[9];
    for (uint i = 0; i < 9; ++i)
    {
        sh[i] = 0.0;
    }

    // 6 面 × kShGridSize² の均一グリッドをスレッドで分担。テクセル立体角で重み付けして球面積分する。
    const uint totalSamples = 6 * kShGridSize * kShGridSize;
    for (uint sample = threadIndex; sample < totalSamples; sample += kShThreads)
    {
        const uint face = sample / (kShGridSize * kShGridSize);
        const uint local = sample % (kShGridSize * kShGridSize);
        const float2 uv = (float2(local % kShGridSize, local / kShGridSize) + 0.5) / float(kShGridSize);

        const float3 dir = CubeDirection(face, uv);
        // キューブ面グリッドの立体角: dω = 4 / (N² (x²+y²+1)^{3/2})、(x,y) は [-1,1] 面座標。
        const float2 st = uv * 2.0 - 1.0;
        const float lenSq = st.x * st.x + st.y * st.y + 1.0;
        const float solidAngle = 4.0 / (float(kShGridSize * kShGridSize) * lenSq * sqrt(lenSq));

        const float3 radiance = source.SampleLevel(gCaptureLinearClamp, dir, 0).rgb;
        float y[9];
        ShBasis(dir, y);
        for (uint c = 0; c < 9; ++c)
        {
            sh[c] += radiance * (y[c] * solidAngle);
        }
    }

    for (uint c = 0; c < 9; ++c)
    {
        gShScratch[threadIndex][c] = sh[c];
    }
    GroupMemoryBarrierWithGroupSync();

    // ツリーリダクション(64 → 1)。
    for (uint stride = kShThreads / 2; stride > 0; stride /= 2)
    {
        if (threadIndex < stride)
        {
            for (uint c = 0; c < 9; ++c)
            {
                gShScratch[threadIndex][c] += gShScratch[threadIndex + stride][c];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (threadIndex == 0)
    {
        DescriptorHandle<RWByteAddressBuffer> outputHandle = (DescriptorHandle<RWByteAddressBuffer>)gIrradianceSh.outputUavIndex;
        RWByteAddressBuffer output = outputHandle;

        // cosine ローブ畳み込み(Â_l)と 1/π(Lambert)を係数へ焼き込む:
        //   diffuse = Σ sh[i] * Y_i(N)  で完結する係数にする。
        //   Â_0 = π, Â_1 = 2π/3, Â_2 = π/4 → /π で {1, 2/3, 1/4}。
        const float bands[9] = { 1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25 };
        for (uint c = 0; c < 9; ++c)
        {
            const float3 coefficient = gShScratch[0][c] * bands[c];
            output.Store4(c * 16, uint4(asuint(coefficient.x), asuint(coefficient.y), asuint(coefficient.z), 0));
        }
    }
}

//----------------------------------------------------------------------------------------------------------------
// 3) GGX プリフィルタ済みスペキュラキューブマップ。ミップごとに 1 dispatch(roughness = mip/(mips-1))。
// Dispatch: (mipSize/8, mipSize/8, 6)。roughness=0(mip0)は素通しコピーになる。
// 注: ソースはミップ無しの環境キューブを mip0 サンプルするため、高 roughness × 高輝度点光源では
// ノイズが残り得る(ソースのミップチェーン+ソリッドアングルベースの LOD 選択は将来の品質改善)。

struct PrefilterEnvMapPassConstants
{
    uint sourceCubeSrvIndex; // 環境キューブマップ(TextureCube)
    uint outputUavIndex;     // このミップの RWTexture2DArray<float4> UAV
    uint mipSize;
    float roughness;
};
ConstantBuffer<PrefilterEnvMapPassConstants> gPrefilterEnvMap : register(b2);

static const uint kPrefilterSampleCount = 512;

float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    bits = ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
    return float(bits) * 2.3283064365386963e-10;
}

float3 ImportanceSampleGGX(float2 xi, float roughness, float3 n)
{
    const float a = roughness * roughness;
    const float phi = 2.0 * PI * xi.x;
    const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    const float sinTheta = sqrt(1.0 - cosTheta * cosTheta);

    const float3 h = float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);

    // 接空間 → n 基準のワールド。
    const float3 up = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    const float3 tangentX = normalize(cross(up, n));
    const float3 tangentY = cross(n, tangentX);
    return tangentX * h.x + tangentY * h.y + n * h.z;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsPrefilterEnvMap(uint3 threadId : SV_DispatchThreadID)
{
    if (threadId.x >= gPrefilterEnvMap.mipSize || threadId.y >= gPrefilterEnvMap.mipSize)
    {
        return;
    }

    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gPrefilterEnvMap.sourceCubeSrvIndex;
    TextureCube<float4> source = cubeHandle;
    DescriptorHandle<RWTexture2DArray<float4>> outputHandle = (DescriptorHandle<RWTexture2DArray<float4>>)gPrefilterEnvMap.outputUavIndex;
    RWTexture2DArray<float4> output = outputHandle;

    const float2 uv = (float2(threadId.xy) + 0.5) / float(gPrefilterEnvMap.mipSize);
    const float3 n = CubeDirection(threadId.z, uv);
    const float roughness = gPrefilterEnvMap.roughness;

    if (roughness <= 0.0)
    {
        // mip0 = 鏡面(そのまま)。
        output[threadId] = float4(source.SampleLevel(gCaptureLinearClamp, n, 0).rgb, 1.0);
        return;
    }

    // split-sum 第 1 項(Karis 2013): N = V = R の近似で GGX 重点サンプリング平均。
    float3 filtered = 0.0;
    float weightSum = 0.0;
    for (uint i = 0; i < kPrefilterSampleCount; ++i)
    {
        const float2 xi = float2(float(i) / float(kPrefilterSampleCount), RadicalInverseVdC(i));
        const float3 h = ImportanceSampleGGX(xi, roughness, n);
        const float3 l = normalize(2.0 * dot(n, h) * h - n);
        const float nDotL = saturate(dot(n, l));
        if (nDotL > 0.0)
        {
            filtered += source.SampleLevel(gCaptureLinearClamp, l, 0).rgb * nDotL;
            weightSum += nDotL;
        }
    }
    output[threadId] = float4(filtered / max(weightSum, 1e-4), 1.0);
}
