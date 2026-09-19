import ZnShaders.Core.Sampling;
import ZnShaders.Core.Sh; // ShBasis(SH9 基底の正典=読み書き同一順の要)
import ZnShaders.SkyAtmosphere.Common;
// スカイライト(IBL)キャプチャ CS 群。任意のソースキューブ(Procedural or cooked TextureCube)から
//   1. CsSkyIrradianceSh  : ディフューズ放射照度を SH9(L2)へ射影(バッファ 9×float4)
//   2. CsPrefilterEnvMap  : GGX プリフィルタ済みスペキュラキューブマップ(ミップ=roughness)を焼く
// いずれもソース/シーン変更時に一度だけ実行する(SkyLightFeature::CaptureFromCube / CaptureFromSkyView)。
// equirect→cube 変換は cook(Zen-TextureCooker --cube = EquirectToCube.cpp)へ移動済み。
// 消費側: ディフューズ = SH9 評価、スペキュラ = prefiltered.SampleLevel(R, roughness*(mips-1)) ×
// EnvBRDF LUT(EnvBrdfLut.slang)の split-sum。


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

// 全キャプチャパス共有のパス定数(b2)。1 ファイルに複数の b2 CB を置くと explicit binding overlap
// になるため、1 つの superset に集約する(各エントリは自分が使う field だけ埋める)。
struct SkyCapturePassConstants
{
    SkyAtmosphereConstants atmosphere; // CsSkyViewToCube のみ(先頭固定=C++ が memcpy する)
    uint equirectSrvIndex;   // 予約(旧 CsEquirectToCube。レイアウト安定のため残置)
    uint sourceCubeSrvIndex; // CsSkyIrradianceSh / CsPrefilterEnvMap 入力(環境キューブ)
    uint skyViewLutIndex;    // CsSkyViewToCube 入力(SkyView LUT)
    uint outputUavIndex;     // 全エントリの出力 UAV
    uint faceSize;           // CsSkyViewToCube
    uint mipSize;            // CsPrefilterEnvMap
    float roughness;         // CsPrefilterEnvMap
    float sourceYaw;         // ソースキューブの Y 軸回転(rad。外部 HDRI の向き合わせ。CsSkyViewToCube は未使用)
    float sourceScale;       // ソース輝度スケール(環境強度 × HDRI 単位換算。C++ は SkyLightFeature::CubeSourceRadianceScale() の実値を必ず充填する)
    float3 pad1;             // 16B 境界合わせ
};
ConstantBuffer<SkyCapturePassConstants> gSkyCapture : register(b2);

//----------------------------------------------------------------------------------------------------------------
// 2) ディフューズ放射照度の SH9(L2)射影。Dispatch: (1, 1, 1) — 単一グループで縮約する。
// 出力バッファ(RWByteAddressBuffer): float4 × 9(xyz = 係数 RGB、w = 未使用)。
// 係数には cosine 畳み込み(Â_l = {π, 2π/3, π/4})まで含めるので、消費側は
// irradiance/π = Σ sh[i] * Y_i(N) をそのまま diffuse に使える(除算 π 込み)。

static const uint kShThreads = 256;
// 積分に使う面サイズの上限。ソースがこれより大きくミップを持つなら、面サイズがこれ以下になる
// ミップを選び(= 全テクセルを箱平均で畳んだもの)、その **全テクセル** を積分する。ミップが無い
//(エンジン内のソースキューブは全て 1 ミップ)場合は、線形フィルタで 2x2 を 1 タップに畳む仮想ミップを
// 1 段だけ使う(下記)。手続きスカイはこのパスを **毎フレーム** 回すので、6×128² の全テクセル点読みは
// 単一グループ(1 CU)に載せるには重い — 4 分の 1 に落とす。
// 以前は 6 面 × 16×16 の点サンプル(128² ソースの 1/64)で、lit プローブの輝点(直射光の
// パッチ等)を拾うか否かで拡散 SH が振れていた。全テクセル積分にすることで入力全エネルギーを
// 過不足なく反映する(SH9 は低周波なので箱平均ミップとの差は無視できる)。
static const uint kShMaxFaceSize = 64;

groupshared float3 gShScratch[kShThreads][9];

// ソースキューブのサンプル方向へ回転を掛ける(Y-up の yaw。背景パス EnvironmentBackground と同じ式)。
float3 RotateSourceDirection(float3 dir)
{
    const float s = sin(gSkyCapture.sourceYaw);
    const float c = cos(gSkyCapture.sourceYaw);
    return float3(c * dir.x + s * dir.z, dir.y, -s * dir.x + c * dir.z);
}

[numthreads(kShThreads, 1, 1)]
[shader("compute")]
void CsSkyIrradianceSh(uint threadIndex : SV_GroupIndex)
{
    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gSkyCapture.sourceCubeSrvIndex;
    TextureCube<float4> source = cubeHandle;

    // 積分ミップと面サイズ(kShMaxFaceSize 以下になる最も細かいミップ。無ければ mip0)。
    uint sourceWidth, sourceHeight, sourceMipCount;
    source.GetDimensions(0, sourceWidth, sourceHeight, sourceMipCount);
    uint mip = 0;
    uint faceSize = max(sourceWidth, 1u);
    while (faceSize > kShMaxFaceSize && mip + 1 < sourceMipCount)
    {
        faceSize = max(faceSize >> 1, 1u);
        ++mip;
    }
    // ミップが尽きてなお上限より大きい(ミップ無しの 128²/256² ソース)ときは、面グリッドをもう 1 段だけ
    // 半分にする。半分グリッドのセル中心 (i+0.5)/(N/2) = (2i+1)/N は元テクセル 2x2 の境界点なので、
    // 線形フィルタの 1 タップがその 2x2 の箱平均に一致する(= もう 1 段のミップと同値・生成不要)。
    // セル中心は面の内側なので 4 テクセルは同一面(隣接面へ跨がない)。
    if (faceSize > kShMaxFaceSize && (faceSize & 1u) == 0u)
    {
        faceSize >>= 1;
    }

    float3 sh[9];
    for (uint i = 0; i < 9; ++i)
    {
        sh[i] = 0.0;
    }

    // 6 面 × faceSize² の全テクセルをスレッドで分担。テクセル立体角で重み付けして球面積分する。
    const uint texelsPerFace = faceSize * faceSize;
    const uint totalSamples = 6 * texelsPerFace;
    for (uint sample = threadIndex; sample < totalSamples; sample += kShThreads)
    {
        const uint face = sample / texelsPerFace;
        const uint local = sample % texelsPerFace;
        const float2 uv = (float2(local % faceSize, local / faceSize) + 0.5) / float(faceSize);

        const float3 dir = CubeDirection(face, uv);
        // キューブ面グリッドの立体角: dω = 4 / (N² (x²+y²+1)^{3/2})、(x,y) は [-1,1] 面座標。
        const float2 st = uv * 2.0 - 1.0;
        const float lenSq = st.x * st.x + st.y * st.y + 1.0;
        const float solidAngle = 4.0 / (float(texelsPerFace) * lenSq * sqrt(lenSq));

        // セル中心の線形タップ: 面サイズ = ミップの実サイズならテクセル中心(線形フィルタは恒等 = テクセル値)、
        // 仮想半分グリッドなら 2x2 境界点(= 4 テクセルの箱平均)。
        const float3 radiance = source.SampleLevel(gSkyLinearClampSampler, RotateSourceDirection(dir), float(mip)).rgb
            * gSkyCapture.sourceScale;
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

    // ツリーリダクション(kShThreads → 1)。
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
        DescriptorHandle<RWByteAddressBuffer> outputHandle = (DescriptorHandle<RWByteAddressBuffer>)gSkyCapture.outputUavIndex;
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

static const uint kPrefilterSampleCount = 512;


// GGX NDF 重点サンプル(接空間 = Core.Sampling)を n 基準のワールドへ(基底も正典の ONB)。
float3 ImportanceSampleGgxWorld(float2 xi, float roughness, float3 n)
{
    const float3 h = SampleGgxNdfHalfVector(xi, roughness);
    float3 t, b;
    BuildOrthonormalBasis(n, t, b);
    return t * h.x + b * h.y + n * h.z;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsPrefilterEnvMap(uint3 threadId : SV_DispatchThreadID)
{
    if (threadId.x >= gSkyCapture.mipSize || threadId.y >= gSkyCapture.mipSize)
    {
        return;
    }

    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gSkyCapture.sourceCubeSrvIndex;
    TextureCube<float4> source = cubeHandle;
    DescriptorHandle<RWTexture2DArray<float4>> outputHandle = (DescriptorHandle<RWTexture2DArray<float4>>)gSkyCapture.outputUavIndex;
    RWTexture2DArray<float4> output = outputHandle;

    const float2 uv = (float2(threadId.xy) + 0.5) / float(gSkyCapture.mipSize);
    const float3 n = CubeDirection(threadId.z, uv);
    const float roughness = gSkyCapture.roughness;

    if (roughness <= 0.0)
    {
        // mip0 = 鏡面(そのまま)。
        output[threadId] = float4(source.SampleLevel(gSkyLinearClampSampler, RotateSourceDirection(n), 0).rgb
            * gSkyCapture.sourceScale, 1.0);
        return;
    }

    // split-sum 第 1 項(Karis 2013): N = V = R の近似で GGX 重点サンプリング平均。
    float3 filtered = 0.0;
    float weightSum = 0.0;
    for (uint i = 0; i < kPrefilterSampleCount; ++i)
    {
        const float2 xi = float2(float(i) / float(kPrefilterSampleCount), RadicalInverseVdC(i));
        const float3 h = ImportanceSampleGgxWorld(xi, roughness, n);
        const float3 l = normalize(2.0 * dot(n, h) * h - n);
        const float nDotL = saturate(dot(n, l));
        if (nDotL > 0.0)
        {
            filtered += source.SampleLevel(gSkyLinearClampSampler, RotateSourceDirection(l), 0).rgb * nDotL;
            weightSum += nDotL;
        }
    }
    output[threadId] = float4(filtered / max(weightSum, 1e-4) * gSkyCapture.sourceScale, 1.0);
}

// ===== 外部キューブ → ソースキューブ(向き・強度を焼き込んだコピー)=====
// 外部 HDRI(cooked TextureCube)を SkyLight のソースキューブ(kEnvCubemapSize²)へ、sourceYaw の回転と
// sourceScale の輝度を掛けて展開する。SH/プリフィルタは回転・強度をサンプル時に掛けるが、**生の放射輝度
// キューブを直接引く消費者**(ReflectionProbe の空補完・gi.bakevolume のミス時の空・パストレーサ)は
// この焼き込み済みキューブを読む = 背景/IBL と向き・明るさが一致する。
// ソースが出力より大きい場合はサイズ比の LOD で箱平均ミップを引く(ミップ無しなら mip0 = 点サンプル)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsCubeTransformCopy(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint faceSize = gSkyCapture.faceSize;
    if (dispatchThreadId.x >= faceSize || dispatchThreadId.y >= faceSize)
    {
        return;
    }
    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gSkyCapture.sourceCubeSrvIndex;
    TextureCube<float4> source = cubeHandle;
    uint sourceWidth, sourceHeight, sourceMipCount;
    source.GetDimensions(0, sourceWidth, sourceHeight, sourceMipCount);
    const float lod = max(log2(float(max(sourceWidth, 1u)) / float(faceSize)), 0.0);

    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) / float(faceSize);
    const float3 dir = CubeDirection(dispatchThreadId.z, uv);
    const float3 radiance = source.SampleLevel(gSkyLinearClampSampler, RotateSourceDirection(dir), lod).rgb
        * gSkyCapture.sourceScale;

    DescriptorHandle<RWTexture2DArray<float4>> outputHandle = (DescriptorHandle<RWTexture2DArray<float4>>)gSkyCapture.outputUavIndex;
    RWTexture2DArray<float4> output = outputHandle;
    output[dispatchThreadId] = float4(radiance, 1.0);
}

// ===== スカイ(SkyView LUT)→ キューブマップ(Procedural SkyLight)=====
// 大気散乱が毎フレーム生成する SkyView LUT をキューブ 6 面へ展開する。太陽ディスクは LUT に
// 含まれない=直接光(DirectionalLight)との二重照明を自然に回避。後段(SH9/プリフィルタ)は共通。

// D3D キューブ面 index(+X,-X,+Y,-Y,+Z,-Z)と面内 uv([-1,1]、v は下向き)→ ワールド方向。
float3 CubeFaceDirection(uint face, float2 uv)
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
void CsSkyViewToCube(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint faceSize = gSkyCapture.faceSize;
    if (dispatchThreadId.x >= faceSize || dispatchThreadId.y >= faceSize)
    {
        return;
    }

    const float2 faceUv = ((float2(dispatchThreadId.xy) + 0.5) / float(faceSize)) * 2.0 - 1.0;
    const float3 worldDir = normalize(CubeFaceDirection(dispatchThreadId.z, faceUv));
    // world(RH Y-up)→ sky 空間(RH Z-up)。RenderPipeline の sunDirection と同じ変換 (x, -z, y)。
    const float3 dir = float3(worldDir.x, -worldDir.z, worldDir.y);

    const SkyAtmosphereConstants constants = gSkyCapture.atmosphere;
    const AtmosphereParameters atmosphere = GetAtmosphereParameters(constants);
    const float3 worldPos = GetClampedCameraPosKm(constants);
    const float viewHeight = length(worldPos);
    const float3 upVector = normalize(worldPos);
    const float viewZenithCosAngle = dot(dir, upVector);

    // SkyRayMarching の FastSky と同じ水平基準の構築(天頂付近の退化ガード込み)。
    const float3 sideRaw = cross(upVector, dir);
    const float sideLen = length(sideRaw);
    const float3 sideFallback = normalize(cross(upVector, abs(upVector.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0)));
    const float3 sideVector = sideLen > 0.0001 ? sideRaw / sideLen : sideFallback;
    const float3 forwardVector = normalize(cross(sideVector, upVector));
    const float2 lightOnPlane = float2(dot(constants.sunDirection, forwardVector), dot(constants.sunDirection, sideVector));
    const float lightPlaneLen = length(lightOnPlane);
    const float lightViewCosAngle = lightPlaneLen > 0.0001 ? lightOnPlane.x / lightPlaneLen : 1.0;

    const bool intersectGround = RaySphereIntersectNearest(worldPos, dir, float3(0.0, 0.0, 0.0), atmosphere.BottomRadius) >= 0.0;

    float2 lutUv;
    SkyViewLutParamsToUv(atmosphere, intersectGround, viewZenithCosAngle, lightViewCosAngle, viewHeight, lutUv, constants.skyViewLutSize);

    DescriptorHandle<Texture2D<float4>> skyViewHandle = (DescriptorHandle<Texture2D<float4>>)gSkyCapture.skyViewLutIndex;
    Texture2D<float4> skyViewLut = skyViewHandle;
    const float3 luminance = skyViewLut.SampleLevel(gSkyLinearClampSampler, lutUv, 0).rgb;

    DescriptorHandle<RWTexture2DArray<float4>> outputHandle = (DescriptorHandle<RWTexture2DArray<float4>>)gSkyCapture.outputUavIndex;
    RWTexture2DArray<float4> output = outputHandle;
    output[dispatchThreadId] = float4(luminance, 1.0);
}