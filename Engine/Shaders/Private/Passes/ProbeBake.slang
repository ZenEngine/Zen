// プローブベイク: 1 点からインライン RayQuery で球状にレイを撃ち、放射輝度を SH9 へ射影する。
// 出力レイアウトは SkyLightCapture の放射照度 SH と同一(float4×9・cosine 畳み込み+1/π 込み)なので、
// DeferredLighting の skyIrradianceShIndex をそのまま差し替えられる。
//
// レイのシェーディング(1 バウンス近似):
//   ヒット: albedo × ( 太陽直接光(シャドウレイで遮蔽) + フォールバック SH の間接光 )
//           フォールバック SH に前回のベイク結果を渡せば繰り返しで多バウンスへ収束する。
//   ミス  : 空キューブ(SkyLight のキャプチャ)の放射輝度。
// 可視性はレイそのものが正確に運ぶ(=屋内で空の寄与が正しく消える。SH 直採用との本質差)。
import ZnShaders.Shading.DeferredCommon;

// パス定数(b2)。C++ は生成ミラー(gProbeBakeCB)を充填する。
// CsProbeBake(単一プローブ)と CsProbeVolumeBake(グリッド)で共有(SSAO 方式の superset)。
struct ProbeBakeConstants
{
    float3 probePosition;     // 単一ベイクの位置(ワールド)。ボリュームはグリッドから算出
    uint tlasIndex;           // シーン TLAS(bindless SRV)

    uint shadeTableIndex;     // ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;    // テーブル先頭バイトオフセット(トランジェント内)
    uint outputUavIndex;      // 出力 SH9 アトラス(RWByteAddressBuffer。単一=先頭 144B)
    uint skyCubeIndex;        // ミス時の空放射輝度(TextureCube)。無効=黒

    uint fallbackShIndex;     // ヒット面の間接光近似(SH9 raw SRV)。無効=無し
    uint raysPerThread;       // 総レイ数 = 256 × これ
    float maxRayDistance;     // レイの TMax(ワールド)
    uint firstProbeIndex;     // ボリューム: このディスパッチが焼く先頭プローブ(タイムスライス)

    float3 sunDirection;      // 太陽へ向かう方向(ワールド・正規化)。ゼロ=太陽無し
    uint probeTotalCount;     // ボリューム: 総プローブ数(範囲ガード)
    float3 sunIlluminance;    // 太陽イルミナンス(色×強度)
    float pad0;

    float3 gridOriginWs;      // ボリューム: グリッド原点(プローブ(0,0,0) のワールド位置)
    uint gridCountX;
    float3 gridSpacingWs;     // ボリューム: プローブ間隔(軸別)
    uint gridCountY;

    uint gridCountZ;
    uint fallbackVolumeIndex; // ボリューム: 前回ベイクのアトラス(SRV)。有効なら hit の間接光をこれで
                              // サンプル(=再ベイクごとに多バウンス収束。グリッドは同一前提)。無効=SH のみ
    uint pad2;
    uint pad3;
};
ConstantBuffer<ProbeBakeConstants> gProbeBake : register(b2);

// アルベドサンプル用(LinearWrap)と空キューブ用(LinearClamp)の静的サンプラ。
SamplerState gBakeLinearWrap : register(s3);
SamplerState gBakeLinearClamp : register(s2);

static const float kPi = 3.14159265358979;
static const uint kThreads = 256;

// SH9 基底(DeferredCommon.EvaluateIrradianceSh / SkyLightCapture.ShBasis と同一順)。
void ShBasis(float3 n, out float y[9])
{
    y[0] = 0.282095;
    y[1] = 0.488603 * n.y;
    y[2] = 0.488603 * n.z;
    y[3] = 0.488603 * n.x;
    y[4] = 1.092548 * n.x * n.y;
    y[5] = 1.092548 * n.y * n.z;
    y[6] = 0.315392 * (3.0 * n.z * n.z - 1.0);
    y[7] = 1.092548 * n.x * n.z;
    y[8] = 0.546274 * (n.x * n.x - n.y * n.y);
}

// Fibonacci 球(i/N)。均等分布の決定的な方向列。
float3 FibonacciSphere(uint i, uint count)
{
    const float golden = 2.399963229728653; // 2π(1 - 1/φ)
    const float z = 1.0 - (2.0 * float(i) + 1.0) / float(count);
    const float r = sqrt(saturate(1.0 - z * z));
    const float phi = golden * float(i);
    return float3(r * cos(phi), r * sin(phi), z);
}

// 16/32bit インデックスを raw バッファから読む。
uint LoadIndex(ByteAddressBuffer indices, uint offsetBytes, uint indexIs16bit, uint i)
{
    if (indexIs16bit != 0)
    {
        const uint byteAddress = offsetBytes + i * 2;
        const uint word = indices.Load(byteAddress & ~3u);
        return ((byteAddress & 2u) != 0) ? (word >> 16) : (word & 0xFFFF);
    }
    return indices.Load(offsetBytes + i * 4);
}

// ヒット点の放射輝度(1 バウンス近似)。objectToWorld は法線変換用(等方スケール前提の回転部)。
float3 ShadeHit(RaytracingAccelerationStructure tlas, uint entryIndex, uint primitiveIndex,
    float2 barycentrics, float3 rayOrigin, float3 rayDir, float hitT, float3x3 objectToWorld)
{
    // シェーディングテーブル(32B/エントリ。C++ RayTracingScene::ShadeEntry と一致)。
    DescriptorHandle<ByteAddressBuffer> tableHandle = (DescriptorHandle<ByteAddressBuffer>)gProbeBake.shadeTableIndex;
    ByteAddressBuffer table = tableHandle;
    const uint entryOffset = gProbeBake.shadeTableOffset + entryIndex * 32;
    const uint4 a = table.Load4(entryOffset);      // vertexSrv, vertexOffset, indexSrv, indexOffset
    const uint2 b = table.Load2(entryOffset + 16); // indexIs16bit, albedoSrv

    DescriptorHandle<ByteAddressBuffer> vbHandle = (DescriptorHandle<ByteAddressBuffer>)a.x;
    ByteAddressBuffer vertices = vbHandle;
    DescriptorHandle<ByteAddressBuffer> ibHandle = (DescriptorHandle<ByteAddressBuffer>)a.z;
    ByteAddressBuffer indices = ibHandle;

    // 三角形の 3 頂点(32B ストライド: pos3 + normal3 + uv2)。
    const uint i0 = LoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 0);
    const uint i1 = LoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 1);
    const uint i2 = LoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 2);
    const float3 p0 = asfloat(vertices.Load3(a.y + i0 * 32));
    const float3 p1 = asfloat(vertices.Load3(a.y + i1 * 32));
    const float3 p2 = asfloat(vertices.Load3(a.y + i2 * 32));
    const float2 uv0 = asfloat(vertices.Load2(a.y + i0 * 32 + 24));
    const float2 uv1 = asfloat(vertices.Load2(a.y + i1 * 32 + 24));
    const float2 uv2 = asfloat(vertices.Load2(a.y + i2 * 32 + 24));

    const float bu = barycentrics.x;
    const float bv = barycentrics.y;
    const float2 uv = uv0 * (1.0 - bu - bv) + uv1 * bu + uv2 * bv;

    // 幾何法線(オブジェクト空間)→ ワールドへ(等方スケール前提の回転変換)。
    const float3 normalOS = cross(p1 - p0, p2 - p0);
    float3 n = mul(objectToWorld, normalOS);
    const float normalLength = length(n);
    n = (normalLength > 1.0e-12) ? n / normalLength : float3(0.0, 1.0, 0.0);
    // 面をレイ側へ向ける(裏面ヒット対応)。
    if (dot(n, rayDir) > 0.0)
    {
        n = -n;
    }

    // アルベド(テクスチャ近似。無効は中間グレー)。粗い MIP でエイリアスとコストを抑える。
    float3 albedo = float3(0.5, 0.5, 0.5);
    if (b.y != 0xFFFFFFFF)
    {
        DescriptorHandle<Texture2D<float4>> albedoHandle = (DescriptorHandle<Texture2D<float4>>)b.y;
        Texture2D<float4> albedoTex = albedoHandle;
        albedo = albedoTex.SampleLevel(gBakeLinearWrap, uv, 4.0).rgb;
    }

    const float3 hitPos = rayOrigin + rayDir * hitT;

    // 太陽直接光(シャドウレイ)。
    float3 direct = 0.0;
    const float sunLen = length(gProbeBake.sunDirection);
    if (sunLen > 0.5)
    {
        const float3 sunDir = gProbeBake.sunDirection / sunLen;
        const float nDotL = saturate(dot(n, sunDir));
        if (nDotL > 0.0)
        {
            RayDesc shadowRay;
            shadowRay.Origin = hitPos + n * 0.02;
            shadowRay.Direction = sunDir;
            shadowRay.TMin = 0.0;
            shadowRay.TMax = gProbeBake.maxRayDistance;
            RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> shadowQuery;
            shadowQuery.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, shadowRay);
            shadowQuery.Proceed();
            if (shadowQuery.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            {
                direct = gProbeBake.sunIlluminance * (nDotL / kPi);
            }
        }
    }

    // 間接光近似。前回ベイクのボリューム(fallbackVolumeIndex)があればヒット点の位置で空間サンプル
    // (=再ベイクごとに床→天井→…の多バウンスへ収束。天井下面が黒のままにならない)。
    // 無ければフォールバック SH(単一プローブ or 空)。
    float3 indirect = 0.0;
    if (gProbeBake.fallbackShIndex != 0xFFFFFFFF)
    {
        indirect = EvaluateIrradianceSh(gProbeBake.fallbackShIndex, n);
    }
    if (gProbeBake.fallbackVolumeIndex != 0xFFFFFFFF)
    {
        float volumeWeight;
        const float3 volumeIndirect = SampleProbeVolume(gProbeBake.fallbackVolumeIndex,
            gProbeBake.gridOriginWs, gProbeBake.gridSpacingWs,
            uint3(gProbeBake.gridCountX, gProbeBake.gridCountY, gProbeBake.gridCountZ),
            hitPos, n, volumeWeight);
        indirect = lerp(indirect, volumeIndirect, volumeWeight);
    }

    return albedo * (direct + indirect);
}

// groupshared 縮約(SH9 × RGB × 256 スレッド = 27KB)。
groupshared float3 gsSh[kThreads * 9];

// 1 プローブぶんのベイク(全スレッド参加)。thread0 が outputByteOffset へ SH9(144B)を書く。
void BakeProbe(float3 probePosition, uint threadIndex, uint outputByteOffset)
{
    const uint totalRays = kThreads * gProbeBake.raysPerThread;

    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gProbeBake.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;

    float3 sh[9];
    [unroll]
    for (uint i = 0; i < 9; ++i)
    {
        sh[i] = 0.0;
    }

    for (uint rayIndex = 0; rayIndex < gProbeBake.raysPerThread; ++rayIndex)
    {
        const uint globalRay = threadIndex * gProbeBake.raysPerThread + rayIndex;
        const float3 dir = FibonacciSphere(globalRay, totalRays);

        RayDesc ray;
        ray.Origin = probePosition;
        ray.Direction = dir;
        ray.TMin = 0.0;
        ray.TMax = gProbeBake.maxRayDistance;

        RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
        query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
        query.Proceed();

        float3 radiance;
        if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            const uint entryIndex = query.CommittedInstanceID() + query.CommittedGeometryIndex();
            const float3x3 objectToWorld = (float3x3)query.CommittedObjectToWorld3x4();
            radiance = ShadeHit(tlas, entryIndex, query.CommittedPrimitiveIndex(),
                query.CommittedTriangleBarycentrics(), ray.Origin, dir, query.CommittedRayT(), objectToWorld);
        }
        else if (gProbeBake.skyCubeIndex != 0xFFFFFFFF)
        {
            DescriptorHandle<TextureCube<float4>> skyHandle = (DescriptorHandle<TextureCube<float4>>)gProbeBake.skyCubeIndex;
            TextureCube<float4> skyCube = skyHandle;
            radiance = skyCube.SampleLevel(gBakeLinearClamp, dir, 0.0).rgb;
        }
        else
        {
            radiance = 0.0;
        }

        float y[9];
        ShBasis(dir, y);
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            sh[c] += radiance * y[c];
        }
    }

    // モンテカルロ重み(一様球サンプル: 4π/N)を掛けて groupshared へ。
    const float weight = (4.0 * kPi) / float(totalRays);
    [unroll]
    for (uint c = 0; c < 9; ++c)
    {
        gsSh[threadIndex * 9 + c] = sh[c] * weight;
    }
    GroupMemoryBarrierWithGroupSync();

    // ツリー縮約。
    for (uint stride = kThreads / 2; stride > 0; stride >>= 1)
    {
        if (threadIndex < stride)
        {
            [unroll]
            for (uint c = 0; c < 9; ++c)
            {
                gsSh[threadIndex * 9 + c] += gsSh[(threadIndex + stride) * 9 + c];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // cosine 畳み込み(Â_i/π。SkyLightCapture と同一)を掛けて書き出し。
    if (threadIndex == 0)
    {
        const float bands[9] = { 1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25 };
        DescriptorHandle<RWByteAddressBuffer> outputHandle = (DescriptorHandle<RWByteAddressBuffer>)gProbeBake.outputUavIndex;
        RWByteAddressBuffer output = outputHandle;
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            const float3 value = gsSh[c] * bands[c];
            output.Store4(outputByteOffset + c * 16, uint4(asuint(value.x), asuint(value.y), asuint(value.z), 0));
        }
    }
}

[numthreads(kThreads, 1, 1)]
[shader("compute")]
void CsProbeBake(uint3 groupThreadId : SV_GroupThreadID)
{
    BakeProbe(gProbeBake.probePosition, groupThreadId.x, 0);
}

// ボリュームベイク: 1 グループ = 1 プローブ(タイムスライス。CPU が firstProbeIndex とディスパッチ数で範囲指定)。
// プローブ index → グリッド座標は x + Nx*(y + Ny*z)(DeferredCommon.SampleProbeVolume と一致させること)。
[numthreads(kThreads, 1, 1)]
[shader("compute")]
void CsProbeVolumeBake(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    const uint probeIndex = gProbeBake.firstProbeIndex + groupId.x;

    uint3 coord;
    coord.x = probeIndex % gProbeBake.gridCountX;
    coord.y = (probeIndex / gProbeBake.gridCountX) % gProbeBake.gridCountY;
    coord.z = probeIndex / (gProbeBake.gridCountX * gProbeBake.gridCountY);

    const float3 probePosition = gProbeBake.gridOriginWs + float3(coord) * gProbeBake.gridSpacingWs;

    // 範囲外グループはベイクに参加するが書き込まない(barrier 参加のため early return はしない)。
    const uint outputByteOffset = min(probeIndex, gProbeBake.probeTotalCount - 1) * 144;
    BakeProbe(probePosition, groupThreadId.x, outputByteOffset);
}
