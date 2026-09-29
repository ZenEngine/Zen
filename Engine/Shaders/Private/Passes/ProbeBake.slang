// 適応プローブボリュームのベイク: ブリック(4×4×4 プローブ)単位の格子から、各プローブ位置で
// インライン RayQuery を球状に撃ち、放射輝度を SH9 へ射影してプールへ焼く(1 グループ = 1 プローブ)。
// プールのレイアウトは 160B/プローブ(SH9 float4×9 = 144B + validity float + pad)。SH は
// SkyLightCapture の放射照度 SH と同一規約(cosine 畳み込み+1/π 込み)。
//
// リーク対策(ベイク側):
//   - virtual offset: ベイク前に短いレイで裏面を探し、壁に埋まったプローブは表面の外側へ押し出す。
//   - validity: メインレイの裏面ヒット率から 1-率 を +144B に書く(サンプル側が重みに使う)。
//
// レイのシェーディング(1 バウンス近似):
//   ヒット(表面): albedo × ( 太陽直接光(シャドウレイ) + 間接光(前回ボリューム or フォールバック SH) )
//   ヒット(裏面): 0(validity 減点のみ)
//   ミス        : 空キューブ(SkyLight のキャプチャ)の放射輝度。
// 前回ボリュームを間接光源に使うので、gi.bakevolume を重ねると多バウンスへ収束する。
//
// プローブレコード(416B。DeferredCommon.SampleProbeVolumeAdaptive / GiProbeDebug と一致):
//   [  0..143] SH9(float4×9)
//   [144]      validity(1-裏面ヒット率)
//   [148]      skyVisibility(空へ抜けたレイの割合)
//   [152..159] virtual offset(half3。ベイク位置 - 格子位置。可視性テストの基準点)
//   [160..415] 深度モーメント 8×8 octahedral(uint = f16(mean) | f16(mean²)<<16。
//              距離は clampMax = spacing×2 で正規化。Chebyshev 可視性テスト用)
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Core.Normal; // OctEncode(深度モーメントの方向→テクセル)
import ZnShaders.Core.Math;   // PI(正典)
import ZnShaders.Core.Sh;     // ShBasis(SH9 基底の正典=読み書き同一順の要)

// パス定数(b2)。C++ は生成ミラー(gProbeBakeCB)を充填する。
struct ProbeBakeConstants
{
    uint tlasIndex;           // シーン TLAS(bindless SRV)
    uint shadeTableIndex;     // ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;    // テーブル先頭バイトオフセット(トランジェント内)
    uint poolUavIndex;        // 出力プローブプール(RWByteAddressBuffer。160B/プローブ)

    uint skyCubeIndex;        // ミス時の空放射輝度(TextureCube)。無効=黒
    uint fallbackShIndex;     // ヒット面の間接光近似(SH9 raw SRV)。無効=無し
    uint raysPerThread;       // 総レイ数 = 256 × これ
    float maxRayDistance;     // レイの TMax(ワールド)

    uint firstProbeIndex;     // このディスパッチが焼く先頭プローブ(タイムスライス)
    uint probeTotalCount;     // 総プローブ数(範囲ガード)
    uint brickMetaIndex;      // ブリックメタ(float4{origin,spacing} 配列 SRV)
    uint brickMetaOffset;     // メタ先頭バイトオフセット(トランジェント内)

    float3 sunDirection;      // 太陽へ向かう方向(ワールド・正規化)。ゼロ=太陽無し
    uint fallbackPoolIndex;   // 前回ボリュームのプール(SRV)。有効なら hit の間接光をこれでサンプル
                              // (=再ベイクごとに多バウンス収束。レイアウトは同一前提)。無効=SH のみ

    float3 sunIlluminance;    // 太陽イルミナンス(色×強度)
    uint indexGridIndex;      // インデックス格子(SRV。フォールバックボリュームのサンプル用)

    float3 gridOriginWs;      // インデックス格子の原点
    float cellSizeWs;         // インデックスセル寸(= 3 × 最小プローブ間隔)

    uint gridCountX;
    uint gridCountY;
    uint gridCountZ;
    uint indexGridOffset;     // 格子先頭バイトオフセット(トランジェント内)
};
ConstantBuffer<ProbeBakeConstants> gProbeBake : register(b2);

// アルベドサンプル用(LinearWrap)と空キューブ用(LinearClamp)の静的サンプラ。
SamplerState gBakeLinearWrap : register(s3);
SamplerState gBakeLinearClamp : register(s2);

static const uint kThreads = 256;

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

// ヒット点の放射輝度(1 バウンス近似)。worldToObject は法線変換用(row-vector 積 = 逆転置。
// 非一様スケールでも正しい)。
float3 ShadeHit(RaytracingAccelerationStructure tlas, uint entryIndex, uint primitiveIndex,
    float2 barycentrics, float3 rayOrigin, float3 rayDir, float hitT, float3x3 worldToObject)
{
    // シェーディングテーブル(32B/エントリ。C++ RayTracingScene::ShadeEntry と一致)。
    DescriptorHandle<ByteAddressBuffer> tableHandle = (DescriptorHandle<ByteAddressBuffer>)gProbeBake.shadeTableIndex;
    ByteAddressBuffer table = tableHandle;
    const uint entryOffset = gProbeBake.shadeTableOffset + entryIndex * 32;
    const uint4 a = table.Load4(entryOffset);      // vertexSrv, vertexOffset, indexSrv, indexOffset
    const uint2 b = table.Load2(entryOffset + 16); // indexIs16bit, albedoSrv

    // ヒットごとのシェードテーブル値 = レーン間で一様でない(nonuniform 必須)。
    DescriptorHandle<ByteAddressBuffer> vbHandle = (DescriptorHandle<ByteAddressBuffer>)a.x;
    ByteAddressBuffer vertices = nonuniform(vbHandle);
    DescriptorHandle<ByteAddressBuffer> ibHandle = (DescriptorHandle<ByteAddressBuffer>)a.z;
    ByteAddressBuffer indices = nonuniform(ibHandle);

    // 三角形の 3 頂点(32B ストライド: pos3 + normal3 + uv2)。
    const uint i0 = LoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 0);
    const uint i1 = LoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 1);
    const uint i2 = LoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 2);
    const MeshVertex v0 = LoadMeshVertex(vertices, a.y + i0 * kMeshVertexStrideBytes);
    const MeshVertex v1 = LoadMeshVertex(vertices, a.y + i1 * kMeshVertexStrideBytes);
    const MeshVertex v2 = LoadMeshVertex(vertices, a.y + i2 * kMeshVertexStrideBytes);
    const float3 p0 = v0.position;
    const float3 p1 = v1.position;
    const float3 p2 = v2.position;
    const float2 uv0 = v0.uv;
    const float2 uv1 = v1.uv;
    const float2 uv2 = v2.uv;

    const float bu = barycentrics.x;
    const float bv = barycentrics.y;
    const float2 uv = uv0 * (1.0 - bu - bv) + uv1 * bu + uv2 * bv;

    // 幾何法線(オブジェクト空間)→ ワールドへ。法線は反変なので WorldToObject の row-vector 積
    // (= 逆転置)で変換する(非一様スケールでも歪まない)。
    const float3 normalOS = cross(p1 - p0, p2 - p0);
    float3 n = mul(normalOS, worldToObject);
    const float normalLength = length(n);
    n = (normalLength > 1.0e-12) ? n / normalLength : float3(0.0, 1.0, 0.0);
    // 面をレイ側へ向ける(裏面ヒットは呼び出し側で 0 になるが、保険で両面扱い)。
    if (dot(n, rayDir) > 0.0)
    {
        n = -n;
    }

    // アルベド(テクスチャ近似。無効は中間グレー)。粗い MIP でエイリアスとコストを抑える。
    float3 albedo = float3(0.5, 0.5, 0.5);
    if (b.y != 0xFFFFFFFF)
    {
        DescriptorHandle<Texture2D<float4>> albedoHandle = (DescriptorHandle<Texture2D<float4>>)b.y;
        Texture2D<float4> albedoTex = nonuniform(albedoHandle);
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
                direct = gProbeBake.sunIlluminance * (nDotL / PI);
            }
        }
    }

    // 間接光近似。前回ボリューム(fallbackPoolIndex)があればヒット点の位置で空間サンプル
    // (=再ベイクごとに床→天井→…の多バウンスへ収束)。無ければフォールバック SH(空)。
    float3 indirect = 0.0;
    if (gProbeBake.fallbackShIndex != 0xFFFFFFFF)
    {
        indirect = EvaluateIrradianceSh(gProbeBake.fallbackShIndex, n);
    }
    if (gProbeBake.fallbackPoolIndex != 0xFFFFFFFF)
    {
        float volumeWeight;
        float volumeSkyVisibility;
        const float3 volumeIndirect = SampleProbeVolumeAdaptive(
            gProbeBake.indexGridIndex, gProbeBake.indexGridOffset,
            gProbeBake.brickMetaIndex, gProbeBake.brickMetaOffset,
            gProbeBake.fallbackPoolIndex,
            gProbeBake.gridOriginWs, gProbeBake.cellSizeWs,
            uint3(gProbeBake.gridCountX, gProbeBake.gridCountY, gProbeBake.gridCountZ),
            hitPos, n, n, /*normalBiasWs=*/0.0, volumeWeight, volumeSkyVisibility); // バイアス 0 なので viewDir は n 代用で無害
        indirect = lerp(indirect, volumeIndirect, volumeWeight);
    }

    return albedo * (direct + indirect);
}

// virtual offset の探索方向(6 軸 + 8 対角・正規化済み)。
static const float3 kOffsetDirs[14] = {
    float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1),
    float3(0.5774, 0.5774, 0.5774), float3(-0.5774, 0.5774, 0.5774),
    float3(0.5774, -0.5774, 0.5774), float3(0.5774, 0.5774, -0.5774),
    float3(-0.5774, -0.5774, 0.5774), float3(-0.5774, 0.5774, -0.5774),
    float3(0.5774, -0.5774, -0.5774), float3(-0.5774, -0.5774, -0.5774),
};

// 壁に埋まったプローブを表面の外側へ押し出す(Unity APV の virtual offset 相当)。
// 短いレイで最も近い裏面ヒットを探し、面を貫通した少し先へ移動する。埋まっていなければそのまま。
float3 VirtualOffsetPosition(RaytracingAccelerationStructure tlas, float3 position, float probeSpacing)
{
    const float searchDistance = probeSpacing * 0.6;
    float bestT = 1.0e9;
    float3 bestDir = float3(0.0, 0.0, 0.0);
    for (uint i = 0; i < 14; ++i)
    {
        RayDesc ray;
        ray.Origin = position;
        ray.Direction = kOffsetDirs[i];
        ray.TMin = 0.0;
        ray.TMax = searchDistance;
        RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
        query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
        query.Proceed();
        if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT
            && !query.CommittedTriangleFrontFace()
            && query.CommittedRayT() < bestT)
        {
            bestT = query.CommittedRayT();
            bestDir = kOffsetDirs[i];
        }
    }
    if (bestT < 1.0e8)
    {
        // 面を貫通して外側へ(+5cm)。ただし合計オフセットは半間隔未満にクランプする(DDGI 同様)。
        // 半間隔を超えるとプローブがトライリニアの自セルの外へ出て、格子位置ベースの補間重みと
        // 実ベイク位置が幾何的に矛盾する。
        const float maxOffset = probeSpacing * 0.45;
        return position + bestDir * min(bestT + 0.05, maxOffset);
    }
    return position;
}

// groupshared 縮約(SH9 × RGB × 256 スレッド = 27KB)+ virtual offset 位置 + 裏面/空ミスカウント
// + 深度モーメント(8×8 oct、16.16 固定小数で InterlockedAdd 集計)。
static const uint kDepthTexels = 64; // 8×8
groupshared float3 gsSh[kThreads * 9];
groupshared float3 gsProbePosition;
groupshared uint gsBackfaceCount;
groupshared uint gsSkyMissCount;
groupshared uint gsDepthSum[kDepthTexels];
groupshared uint gsDepthSqSum[kDepthTexels];
groupshared uint gsDepthCount[kDepthTexels];

// 方向 → 8×8 octahedral テクセル index。OctEncode は既に [0,1] を返す(追加リマップ禁止。
// 二重に *0.5+0.5 すると uv が [0.5,1]² に潰れ、8×8 のうち 4×4 しか使われなくなる)。
// サンプル側(DeferredCommon の Chebyshev 可視性)と同じマッピングであること。
uint DepthTexelIndex(float3 dir)
{
    const float2 uv = OctEncode(dir);
    const uint2 texel = min(uint2(uv * 8.0), uint2(7, 7));
    return texel.x + texel.y * 8;
}

// 1 プローブぶんのベイク(全スレッド参加)。thread0 が outputByteOffset へ SH9+validity(160B)を書く。
void BakeProbe(float3 gridPosition, float probeSpacing, uint threadIndex, uint outputByteOffset)
{
    const uint totalRays = kThreads * gProbeBake.raysPerThread;

    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gProbeBake.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;

    // virtual offset(thread0 が代表で計算し、全スレッドが同じベイク位置を使う)。
    if (threadIndex == 0)
    {
        gsBackfaceCount = 0;
        gsSkyMissCount = 0;
        gsProbePosition = VirtualOffsetPosition(tlas, gridPosition, probeSpacing);
    }
    if (threadIndex < kDepthTexels)
    {
        gsDepthSum[threadIndex] = 0;
        gsDepthSqSum[threadIndex] = 0;
        gsDepthCount[threadIndex] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    const float3 probePosition = gsProbePosition;
    const float depthClampMax = probeSpacing * 2.0; // 深度モーメントの正規化距離(セル近傍だけ見れば足りる)

    float3 sh[9];
    [unroll]
    for (uint i = 0; i < 9; ++i)
    {
        sh[i] = 0.0;
    }
    uint backfaceHits = 0;
    uint skyMisses = 0;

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
            if (!query.CommittedTriangleFrontFace())
            {
                // 裏面ヒット = 壁の中を見ている。放射輝度 0 + validity 減点。
                ++backfaceHits;
                radiance = 0.0;
            }
            else
            {
                const uint entryIndex = query.CommittedInstanceID() + query.CommittedGeometryIndex();
                const float3x3 worldToObject = (float3x3)query.CommittedWorldToObject3x4();
                radiance = ShadeHit(tlas, entryIndex, query.CommittedPrimitiveIndex(),
                    query.CommittedTriangleBarycentrics(), ray.Origin, dir, query.CommittedRayT(), worldToObject);
            }
        }
        else if (gProbeBake.skyCubeIndex != 0xFFFFFFFF)
        {
            DescriptorHandle<TextureCube<float4>> skyHandle = (DescriptorHandle<TextureCube<float4>>)gProbeBake.skyCubeIndex;
            TextureCube<float4> skyCube = skyHandle;
            radiance = skyCube.SampleLevel(gBakeLinearClamp, dir, 0.0).rgb;
            ++skyMisses; // 空へ抜けた=このプローブから空が見える(スペキュラ遮蔽の材料)
        }
        else
        {
            radiance = 0.0;
            ++skyMisses;
        }

        float y[9];
        ShBasis(dir, y);
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            sh[c] += radiance * y[c];
        }

        // 深度モーメント集計(Chebyshev 可視性用)。ミスは clampMax(=正規化 1.0)。16.16 固定小数。
        // 裏面ヒットは距離を 0.2 倍で記録(DDGI 標準)。壁の中方向の平均距離を意図的に引き下げ、
        // その面の向こう側を Chebyshev が強く遮蔽するようにする(等距離記録だと薄壁でリーク)。
        const bool momentBackface = (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            && !query.CommittedTriangleFrontFace();
        const float hitDistance = (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            ? query.CommittedRayT() * (momentBackface ? 0.2 : 1.0) : depthClampMax;
        const float distNorm = saturate(hitDistance / depthClampMax);
        const uint depthTexel = DepthTexelIndex(dir);
        InterlockedAdd(gsDepthSum[depthTexel], uint(distNorm * 65536.0));
        InterlockedAdd(gsDepthSqSum[depthTexel], uint(distNorm * distNorm * 65536.0));
        InterlockedAdd(gsDepthCount[depthTexel], 1);
    }

    if (backfaceHits > 0)
    {
        InterlockedAdd(gsBackfaceCount, backfaceHits);
    }
    if (skyMisses > 0)
    {
        InterlockedAdd(gsSkyMissCount, skyMisses);
    }

    // モンテカルロ重み(一様球サンプル: 4π/N)を掛けて groupshared へ。
    const float weight = (4.0 * PI) / float(totalRays);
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

    // cosine 畳み込み(Â_i/π。SkyLightCapture と同一)を掛けて SH+メタデータを書き出し。
    DescriptorHandle<RWByteAddressBuffer> outputHandle = (DescriptorHandle<RWByteAddressBuffer>)gProbeBake.poolUavIndex;
    RWByteAddressBuffer output = outputHandle;
    if (threadIndex == 0)
    {
        const float bands[9] = { 1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25 };
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            const float3 value = gsSh[c] * bands[c];
            output.Store4(outputByteOffset + c * 16, uint4(asuint(value.x), asuint(value.y), asuint(value.z), 0));
        }
        const float validity = 1.0 - float(gsBackfaceCount) / float(totalRays);
        output.Store(outputByteOffset + 144, asuint(validity));
        // 空可視率(空へ抜けたレイの割合)。屋内≈0・屋外≈0.5。スペキュラ IBL(空キューブ)の遮蔽に使う。
        const float skyVisibility = float(gsSkyMissCount) / float(totalRays);
        output.Store(outputByteOffset + 148, asuint(skyVisibility));
        // virtual offset(可視性テストの基準点 = 実際にレイを撃った位置)。half3 で 8B。
        const float3 probeOffset = probePosition - gridPosition;
        output.Store2(outputByteOffset + 152, uint2(
            f32tof16(probeOffset.x) | (f32tof16(probeOffset.y) << 16),
            f32tof16(probeOffset.z)));
    }
    // 深度モーメント(8×8 oct)。texel ごとに mean / mean² を half2 パックで書く(threads 0..63)。
    if (threadIndex < kDepthTexels)
    {
        const uint count = gsDepthCount[threadIndex];
        float mean = 1.0;   // レイが 1 本も通らなかったテクセルは「遮蔽なし(最遠)」扱い
        float meanSq = 1.0;
        if (count > 0)
        {
            mean = (float(gsDepthSum[threadIndex]) / 65536.0) / float(count);
            meanSq = (float(gsDepthSqSum[threadIndex]) / 65536.0) / float(count);
        }
        output.Store(outputByteOffset + 160 + threadIndex * 4, f32tof16(mean) | (f32tof16(meanSq) << 16));
    }
}

// ボリュームベイク: 1 グループ = 1 プローブ(タイムスライス。CPU が firstProbeIndex とディスパッチ数で範囲指定)。
// プローブ index = brickIndex×64 + x + 4*(y + 4*z)(DeferredCommon.SampleProbeVolumeAdaptive と一致)。
[numthreads(kThreads, 1, 1)]
[shader("compute")]
void CsProbeVolumeBake(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    // 範囲外グループは最終プローブへクランプ(重複ベイクは無害。barrier 参加のため early return はしない)。
    const uint probeIndex = min(gProbeBake.firstProbeIndex + groupId.x, gProbeBake.probeTotalCount - 1);

    const uint brickIndex = probeIndex / 64;
    const uint localIndex = probeIndex % 64;
    const uint3 coord = uint3(localIndex % 4, (localIndex / 4) % 4, localIndex / 16);

    DescriptorHandle<ByteAddressBuffer> metaHandle = (DescriptorHandle<ByteAddressBuffer>)gProbeBake.brickMetaIndex;
    ByteAddressBuffer brickMeta = metaHandle;
    const float4 meta = asfloat(brickMeta.Load4(gProbeBake.brickMetaOffset + brickIndex * 16));

    const float3 gridPosition = meta.xyz + float3(coord) * meta.w;
    BakeProbe(gridPosition, meta.w, groupThreadId.x, probeIndex * 416);
}
