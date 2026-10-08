// 適応プローブボリュームのベイク: ブリック(4×4×4 プローブ)単位の格子から、各プローブ位置で
// インライン RayQuery を球状に撃ち、放射輝度を SH9 へ射影してプールへ焼く(1 グループ = 1 プローブ)。
// プールのレイアウトは 416B/プローブ(下のプローブレコード表)。SH は
// SkyLightCapture の放射照度 SH と同一規約(cosine 畳み込み+1/π 込み)。
//
// リーク対策(ベイク側):
//   - virtual offset: ベイク前に短いレイで裏面を探し、壁に埋まったプローブは表面の外側へ押し出す。
//   - validity: メインレイの「壁の中」(片面マテリアルの裏面)ヒット率から 1-率 を +144B に書く(サンプル側が重みに使う)。
//     両面マテリアル(布・葉)の裏面は表として照明し、減点しない(RtHitIsInsideGeometry)。
//
// レイのシェーディング(1 バウンス近似):
//   ヒット(表面): albedo × ( 太陽・点光源・スポットライトの直接光(シャドウレイ) + 間接光(前回ボリューム × その重み) )
//                 前回ボリュームが無い / 重み 0 の場所の間接光は 0。無遮蔽の空 SH は足さない(屋内の面が空に照らされた扱いになり、
//                 再帰の入力へ届いていない光が入るため)。空の光はミスしたレイからだけ入る。
//   ヒット(壁の中 = 片面の裏面): 0(validity 減点のみ)
//   ミス        : 空キューブ(SkyLight のキャプチャ)の放射輝度。
// 前回ボリュームを間接光源に使うので、スイープを重ねると多バウンスへ収束する(1 スイープ目 = 直接光の反射と空だけ)。
//
// プローブレコード(416B。DeferredCommon.SampleProbeVolumeAdaptive / GiProbeDebug と一致):
//   [  0..143] SH9(float4×9。w は SH に使わない = プローブごとの状態を置く: [3].w = 準備度(0..1)。
//              動的更新はさらに [0].w = 実更新回数、[1].w/[2].w = 観測済みテクセルのマスク)
//   [144]      validity(1-裏面ヒット率)
//   [148]      skyVisibility(空へ抜けたレイの割合)
//   [152..159] virtual offset(half3。ベイク位置 - 格子位置。可視性テストの基準点)
//   [160..415] 深度モーメント 8×8 octahedral(uint = f16(mean) | f16(mean²)<<16。
//              距離は clampMax = spacing×2 で正規化。Chebyshev 可視性テスト用)
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.RayTracing; // トレース(候補ループ + マスクのアルファテスト)とレイからのテクスチャ読み(正典)
import ZnShaders.Core.Normal; // OctEncode(深度モーメントの方向→テクセル)
import ZnShaders.Core.Math;   // PI(正典)
import ZnShaders.Core.Sh;     // ShBasis(SH9 基底の正典=読み書き同一順の要)
import ZnShaders.Core.Sampling; // PcgHash(動的更新のレイ方向の回転)

// パス定数(b2)。C++ は生成ミラー(gProbeBakeCB)を充填する。
struct ProbeBakeConstants
{
    uint tlasIndex;           // シーン TLAS(bindless SRV)
    uint shadeTableIndex;     // ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;    // テーブル先頭バイトオフセット(トランジェント内)
    uint poolUavIndex;        // 出力プローブプール(RWByteAddressBuffer。416B/プローブ)

    uint skyCubeIndex;        // ミス時の空放射輝度(TextureCube)。無効=黒
    uint spotLightCount;      // ヒット面を照らすスポットライトの件数(下の spotLightBufferIndex)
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

    uint materialParamsIndex; // 共有マテリアルパラメータバッファ(raw SRV。ヒットのベースカラー・マスクの所在の読み先)。無効 = 灰・不透明
    uint pointLightBufferIndex; // ヒット面を照らす点光源(PointLightFeature のバッファ。GpuPointLight 48B)
    uint pointLightCount;       // 評価する件数(C++ が kMaxLocalLightsPerHit で頭打ちにして渡す)
    uint spotLightBufferIndex;  // 同スポットライト(GpuSpotLight 64B。件数は上の spotLightCount)

    // ---- 動的更新(CsProbeVolumeUpdate / Commit)だけが使う。静的ベイクでは未使用。 ----
    uint stagingIndex;        // ステージング(生の結果)。Update は UAV(書き先)、Commit は SRV(読み元)
    uint taskCount;           // このフレームに更新するプローブ数(firstProbeIndex から巡回)
    float hysteresisMin;      // SH・validity・skyVisibility の移動平均の係数の下限
    float momentBlend;        // 距離モーメントの 2 回目以降の係数

    uint warmupUpdates;       // 準備度が 1 になる実更新回数
    uint3 pad0;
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

RtShadeTable BakeShadeTable()
{
    RtShadeTable table;
    table.srvIndex = gProbeBake.shadeTableIndex;
    table.offsetBytes = gProbeBake.shadeTableOffset;
    table.materialParamsSrv = gProbeBake.materialParamsIndex;
    return table;
}

// ヒット点が点光源・スポットライトから受ける拡散の出射寄与(反射率を掛ける前。Lambert の 1/π 込み = 太陽の項と同じ形)。
// 減衰はラスタ・パストレーサと同じ正典の関数(DeferredCommon の PointAttenuation / SpotConeAttenuation)。
// ライトごとにシャドウレイを 1 本撃つ(件数の上限は C++ 側 = GiProbeVolume::kMaxLocalLightsPerHit)。
float3 ShadeLocalLightsDiffuse(RaytracingAccelerationStructure tlas, float3 hitPos, float3 n)
{
    float3 direct = 0.0;
    const float3 shadowOrigin = hitPos + n * 0.02;
    for (uint pointIndex = 0; pointIndex < gProbeBake.pointLightCount; ++pointIndex)
    {
        const GpuPointLight light = LoadPointLight(gProbeBake.pointLightBufferIndex, pointIndex);
        const float3 toLight = light.position - hitPos;
        const float dist = length(toLight);
        if (dist <= 1.0e-4)
        {
            continue;
        }
        const float3 l = toLight / dist;
        const float nDotL = dot(n, l);
        const float attenuation = PointAttenuation(dist, light.radius);
        if (nDotL <= 0.0 || attenuation <= 0.0)
        {
            continue;
        }
        RayDesc shadowRay;
        shadowRay.Origin = shadowOrigin;
        shadowRay.Direction = l;
        shadowRay.TMin = 0.0;
        shadowRay.TMax = max(dist - 0.04, 0.0);
        if (!RtTraceOcclusion(tlas, shadowRay, 0xFF, BakeShadeTable(), gBakeLinearWrap))
        {
            direct += light.color * (light.intensity * attenuation * nDotL / PI);
        }
    }
    for (uint spotIndex = 0; spotIndex < gProbeBake.spotLightCount; ++spotIndex)
    {
        const GpuSpotLight light = LoadSpotLight(gProbeBake.spotLightBufferIndex, spotIndex);
        const float3 toLight = light.position - hitPos;
        const float dist = length(toLight);
        if (dist <= 1.0e-4)
        {
            continue;
        }
        const float3 l = toLight / dist;
        const float nDotL = dot(n, l);
        const float attenuation = PointAttenuation(dist, light.radius)
            * SpotConeAttenuation(light.direction, l, light.cosInner, light.cosOuter);
        if (nDotL <= 0.0 || attenuation <= 0.0)
        {
            continue;
        }
        RayDesc shadowRay;
        shadowRay.Origin = shadowOrigin;
        shadowRay.Direction = l;
        shadowRay.TMin = 0.0;
        shadowRay.TMax = max(dist - 0.04, 0.0);
        if (!RtTraceOcclusion(tlas, shadowRay, 0xFF, BakeShadeTable(), gBakeLinearWrap))
        {
            direct += light.color * (light.intensity * attenuation * nDotL / PI);
        }
    }
    return direct;
}

// ヒット点の放射輝度(1 バウンス近似)。worldToObject は法線変換用(row-vector 積 = 逆転置。
// 非一様スケールでも正しい)。
float3 ShadeHit(RaytracingAccelerationStructure tlas, uint entryIndex, uint primitiveIndex,
    float2 barycentrics, float3 rayOrigin, float3 rayDir, float hitT, float3x3 worldToObject)
{
    // シェーディングテーブル(80B/エントリ。正典 = ZnShaders.Scene.RayTracing)。
    const RtShadeTable shadeTable = BakeShadeTable();
    const RtShadeEntry entry = LoadRtShadeEntry(shadeTable, entryIndex);

    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();

    // 三角形の 3 頂点(量子化 16B ストライド。デコードは Scene.MeshVertex)。
    const uint i0 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 0);
    const uint i1 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 1);
    const uint i2 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 2);
    const MeshVertex v0 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i0 * kMeshVertexStrideBytes);
    const MeshVertex v1 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i1 * kMeshVertexStrideBytes);
    const MeshVertex v2 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i2 * kMeshVertexStrideBytes);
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

    // アルベド(所在から読む。無ければ中間グレー)。粗い MIP でエイリアスとコストを抑える。
    const float3 albedo = RtEvaluateBaseColor(shadeTable, entry, primitiveIndex, barycentrics, uv, gBakeLinearWrap, 4.0);
    // マテリアルのヒット面を焼いた発光(Docs/Design/RtSurfaceBake.md。焼いていなければ 0)。
    const float3 emissive = RtEvaluateEmissive(entry, primitiveIndex, barycentrics, uv, gBakeLinearWrap, 4.0);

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
            if (!RtTraceOcclusion(tlas, shadowRay, 0xFF, BakeShadeTable(), gBakeLinearWrap))
            {
                direct = gProbeBake.sunIlluminance * (nDotL / PI);
            }
        }
    }

    // 点光源・スポットライトの直接光(シャドウレイ)。
    direct += ShadeLocalLightsDiffuse(tlas, hitPos, n);

    // 間接光。前回ボリューム(fallbackPoolIndex)があればヒット点の位置で空間サンプル
    // (=スイープごとに床→天井→…の多バウンスへ収束)。無い / 重み 0 なら 0(空 SH で埋めない。冒頭の説明)。
    float3 indirect = 0.0;
    if (gProbeBake.fallbackPoolIndex != 0xFFFFFFFF)
    {
        // サンプル点はレイ側の法線方向へ、画面のライティングと同じ量(最小間隔 × 0.25 = セル寸 / 12。GiProbeVolume::NormalBiasWs)だけ
        // ずらす。面の上そのもの(バイアス 0)で引くと、厚さ 0 の面(両面の布)では反対側のプローブまでの距離が深度モーメントの平均と
        // 同じになり、Chebyshev が遮らない = 布の向こうの明るさがヒット面へ入り、多バウンスで布越しに漏れる。
        // viewDir は法線と同じ向きを渡す(ずらしが法線方向だけになる)。
        float volumeWeight;
        float volumeSkyVisibility;
        const float normalBiasWs = gProbeBake.cellSizeWs / 12.0;
        const float3 volumeIndirect = SampleProbeVolumeAdaptive(
            gProbeBake.indexGridIndex, gProbeBake.indexGridOffset,
            gProbeBake.brickMetaIndex, gProbeBake.brickMetaOffset,
            gProbeBake.fallbackPoolIndex,
            gProbeBake.gridOriginWs, gProbeBake.cellSizeWs,
            uint3(gProbeBake.gridCountX, gProbeBake.gridCountY, gProbeBake.gridCountZ),
            hitPos, n, n, normalBiasWs, volumeWeight, volumeSkyVisibility);
        indirect = volumeIndirect * volumeWeight;
    }

    return albedo * (direct + indirect) + emissive;
}

// virtual offset の探索方向(6 軸 + 8 対角・正規化済み)。
static const float kOffsetSearchScale = 0.6; // 探索距離 = プローブ間隔 × これ
static const float3 kOffsetDirs[14] = {
    float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1),
    float3(0.5774, 0.5774, 0.5774), float3(-0.5774, 0.5774, 0.5774),
    float3(0.5774, -0.5774, 0.5774), float3(0.5774, 0.5774, -0.5774),
    float3(-0.5774, -0.5774, 0.5774), float3(-0.5774, 0.5774, -0.5774),
    float3(0.5774, -0.5774, -0.5774), float3(-0.5774, -0.5774, -0.5774),
};

// 最寄りの裏面ヒット(距離 bestT・方向 bestDir。無ければ bestT ≥ 1e8)から、押し出した後の位置を決める。
// 面を貫通して外側へ(+5cm)。ただし合計オフセットは半間隔未満にクランプする([Majercik 2019] と同じ)。
// 半間隔を超えるとプローブがトライリニアの自セルの外へ出て、格子位置ベースの補間重みと実ベイク位置が幾何的に矛盾する。
float3 ApplyVirtualOffset(float3 position, float probeSpacing, float bestT, float3 bestDir)
{
    if (bestT < 1.0e8)
    {
        const float maxOffset = probeSpacing * 0.45;
        return position + bestDir * min(bestT + 0.05, maxOffset);
    }
    return position;
}

// 壁に埋まったプローブを表面の外側へ押し出す(virtual offset)。
// 短いレイで最も近い「壁の中」のヒット(片面の裏面)を探し、面を貫通した少し先へ移動する。埋まっていなければそのまま。
float3 VirtualOffsetPosition(RaytracingAccelerationStructure tlas, float3 position, float probeSpacing)
{
    const float searchDistance = probeSpacing * kOffsetSearchScale;
    float bestT = 1.0e9;
    float3 bestDir = float3(0.0, 0.0, 0.0);
    for (uint i = 0; i < 14; ++i)
    {
        RayDesc ray;
        ray.Origin = position;
        ray.Direction = kOffsetDirs[i];
        ray.TMin = 0.0;
        ray.TMax = searchDistance;
        const RtHit hit = RtTraceClosest(tlas, ray, 0xFF, BakeShadeTable(), gBakeLinearWrap);
        if (RtHitIsInsideGeometry(BakeShadeTable(), hit) && hit.t < bestT) // 両面(布)の裏は壁ではない = 押し出さない
        {
            bestT = hit.t;
            bestDir = kOffsetDirs[i];
        }
    }
    return ApplyVirtualOffset(position, probeSpacing, bestT, bestDir);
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

// プローブから 1 本のレイを撃ち、その方向の放射輝度を返す(静的ベイクと動的更新が共有する)。
// 裏面ヒット・空ミスの数え上げと、深度モーメントの集計(groupshared。Chebyshev 可視性用)もここで行う。
float3 TraceProbeRay(RaytracingAccelerationStructure tlas, float3 probePosition, float3 dir, float depthClampMax,
    inout uint backfaceHits, inout uint skyMisses)
{
    RayDesc ray;
    ray.Origin = probePosition;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = gProbeBake.maxRayDistance;

    const RtHit hit = RtTraceClosest(tlas, ray, 0xFF, BakeShadeTable(), gBakeLinearWrap);

    // 「壁の中」= 片面マテリアルの裏面。両面(布・葉)の裏面は表として照明する(ShadeHit が法線をレイ側へ向ける)。
    const bool insideGeometry = RtHitIsInsideGeometry(BakeShadeTable(), hit);
    float3 radiance;
    if (hit.hit)
    {
        if (insideGeometry)
        {
            // 壁の中を見ている。放射輝度 0 + validity 減点。
            ++backfaceHits;
            radiance = 0.0;
        }
        else
        {
            const uint entryIndex = hit.instanceId + hit.geometryIndex;
            const float3x3 worldToObject = (float3x3)hit.worldToObject;
            radiance = ShadeHit(tlas, entryIndex, hit.primitiveIndex,
                hit.barycentrics, ray.Origin, dir, hit.t, worldToObject);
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

    // 深度モーメント集計(Chebyshev 可視性用)。ミスは clampMax(=正規化 1.0)。16.16 固定小数。
    // 壁の中のヒットは距離を 0.2 倍で記録する。壁の中方向の平均距離を意図的に引き下げ、
    // その面の向こう側を Chebyshev が強く遮蔽するようにする(等距離記録だと薄壁でリーク)。
    const bool momentBackface = insideGeometry;
    const float hitDistance = hit.hit
        ? hit.t * (momentBackface ? 0.2 : 1.0) : depthClampMax;
    const float distNorm = saturate(hitDistance / depthClampMax);
    const uint depthTexel = DepthTexelIndex(dir);
    InterlockedAdd(gsDepthSum[depthTexel], uint(distNorm * 65536.0));
    InterlockedAdd(gsDepthSqSum[depthTexel], uint(distNorm * distNorm * 65536.0));
    InterlockedAdd(gsDepthCount[depthTexel], 1);
    return radiance;
}

// 1 プローブぶんのベイク(全スレッド参加)。thread0 が outputByteOffset へ SH9+validity+skyVisibility+virtual offset(先頭 160B)を書き、深度モーメントは全スレッドで書く。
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

        const float3 radiance = TraceProbeRay(tlas, probePosition, dir, depthClampMax, backfaceHits, skyMisses);

        float y[9];
        ShBasis(dir, y);
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            sh[c] += radiance * y[c];
        }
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
            // w = プローブの状態の置き場。[3].w = 準備度: 静的ベイクは焼き上がり = 1(消費側が重みに掛ける)。
            output.Store4(outputByteOffset + c * 16,
                uint4(asuint(value.x), asuint(value.y), asuint(value.z), c == 3 ? asuint(1.0) : 0u));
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
// ======================================================================
// 動的更新(r.GI.Dynamic。Docs/Design/DynamicGlobalIlluminationPlan.md D3〜D5)。
//   CsProbeVolumeClear : 確保した直後の正本をゼロで埋める(ゼロのレコード = 更新回数 0・準備度 0 = 消費側が寄与させない)。
//   CsProbeVolumeUpdate: 1 グループ = 1 プローブ(64 スレッド)。正本(前フレームまでの状態)を読み、今回のレイの**生の結果**を
//                        ステージングへ書く。同じディスパッチで正本を書かない。
//   CsProbeVolumeCommit: ステージングの生の結果を、正本の前の値と混ぜて書く(指数移動平均。1 スレッド = 1 プローブ)。
// プローブごとの状態は正本のレコードの空き(SH9 の float4 の w。SH の評価は xyz だけを読む)に持つ。
// ======================================================================
static const uint kUpdateThreads = 64;
static const uint kProbeRecordBytes = 416;
static const uint kMetaUpdateCount = 12;   // SH[0].w: 実更新回数(uint)
static const uint kMetaMaskLo = 28;        // SH[1].w: 観測済みテクセルのマスク 下位 32
static const uint kMetaMaskHi = 44;        // SH[2].w: 同 上位 32
static const uint kMetaReadiness = 60;     // SH[3].w: 準備度(float 0..1。DeferredCommon.SampleProbeVolumeAdaptive が読む)
static const uint kStagingProbeIndex = 12; // ステージングのレコードでは SH[0].w = 宛先のプローブ index
static const uint kMomentUnobserved = 0xFFFFFFFF; // ステージングの深度モーメント: 今回レイが通らなかったテクセル

groupshared float gsOffsetHitT[14]; // 位置補正の探索(初回だけ)。方向ごとの最寄りの裏面ヒット距離

// 更新ごとにレイの方向列へ掛ける回転。(プローブ index, そのプローブの実更新回数)だけで決まる = 同じ更新履歴なら同じ結果
// (壁時計・フレーム番号を使わない)。一様乱数 3 つから一様な回転を作る([Shoemake 1992])。
float3x3 ProbeRayRotation(uint probeIndex, uint updateCount)
{
    uint h = PcgHash(probeIndex ^ PcgHash(updateCount + 0x9E3779B9u));
    const float u1 = float(h & 0xFFFFu) / 65536.0;
    h = PcgHash(h);
    const float u2 = float(h & 0xFFFFu) / 65536.0;
    h = PcgHash(h);
    const float u3 = float(h & 0xFFFFu) / 65536.0;
    const float a = sqrt(1.0 - u1);
    const float b = sqrt(u1);
    const float x = a * sin(2.0 * PI * u2);
    const float y = a * cos(2.0 * PI * u2);
    const float z = b * sin(2.0 * PI * u3);
    const float w = b * cos(2.0 * PI * u3);
    return float3x3(
        1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - z * w), 2.0 * (x * z + y * w),
        2.0 * (x * y + z * w), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z - x * w),
        2.0 * (x * z - y * w), 2.0 * (y * z + x * w), 1.0 - 2.0 * (x * x + y * y));
}

float2 UnpackMoments(uint packed)
{
    return float2(f16tof32(packed & 0xFFFF), f16tof32(packed >> 16));
}

uint PackMoments(float2 moments)
{
    return f32tof16(moments.x) | (f32tof16(moments.y) << 16);
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsProbeVolumeClear(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint probeIndex = dispatchThreadId.x;
    if (probeIndex >= gProbeBake.probeTotalCount)
    {
        return;
    }
    DescriptorHandle<RWByteAddressBuffer> poolHandle = (DescriptorHandle<RWByteAddressBuffer>)gProbeBake.poolUavIndex;
    RWByteAddressBuffer pool = poolHandle;
    const uint base = probeIndex * kProbeRecordBytes;
    for (uint offset = 0; offset < kProbeRecordBytes; offset += 4)
    {
        pool.Store(base + offset, 0u);
    }
}

[numthreads(kUpdateThreads, 1, 1)]
[shader("compute")]
void CsProbeVolumeUpdate(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    const uint threadIndex = groupThreadId.x;
    const uint taskIndex = groupId.x;
    // このフレームの対象 = firstProbeIndex から taskCount 個(末尾で先頭へ折り返す巡回)。
    const uint probeIndex = (gProbeBake.firstProbeIndex + taskIndex) % gProbeBake.probeTotalCount;

    const uint brickIndex = probeIndex / 64;
    const uint localIndex = probeIndex % 64;
    const uint3 coord = uint3(localIndex % 4, (localIndex / 4) % 4, localIndex / 16);
    DescriptorHandle<ByteAddressBuffer> metaHandle = (DescriptorHandle<ByteAddressBuffer>)gProbeBake.brickMetaIndex;
    ByteAddressBuffer brickMeta = metaHandle;
    const float4 meta = asfloat(brickMeta.Load4(gProbeBake.brickMetaOffset + brickIndex * 16));
    const float3 gridPosition = meta.xyz + float3(coord) * meta.w;
    const float probeSpacing = meta.w;

    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gProbeBake.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;

    // 正本(前フレームまでの状態)。実更新回数と位置補正を読む。
    DescriptorHandle<ByteAddressBuffer> poolHandle = (DescriptorHandle<ByteAddressBuffer>)gProbeBake.fallbackPoolIndex;
    ByteAddressBuffer pool = poolHandle;
    const uint recordAddress = probeIndex * kProbeRecordBytes;
    const uint updateCount = pool.Load(recordAddress + kMetaUpdateCount);

    // 位置補正は初回の更新だけ探す(14 スレッドが 1 方向ずつ)。2 回目以降は正本に保存した位置を使う。
    if (threadIndex < 14)
    {
        float hitT = 1.0e9;
        if (updateCount == 0)
        {
            RayDesc offsetRay;
            offsetRay.Origin = gridPosition;
            offsetRay.Direction = kOffsetDirs[threadIndex];
            offsetRay.TMin = 0.0;
            offsetRay.TMax = probeSpacing * kOffsetSearchScale;
            const RtHit offsetHit = RtTraceClosest(tlas, offsetRay, 0xFF, BakeShadeTable(), gBakeLinearWrap);
            if (RtHitIsInsideGeometry(BakeShadeTable(), offsetHit)) // 両面(布)の裏は壁ではない = 押し出さない
            {
                hitT = offsetHit.t;
            }
        }
        gsOffsetHitT[threadIndex] = hitT;
    }
    if (threadIndex == 0)
    {
        gsBackfaceCount = 0;
        gsSkyMissCount = 0;
    }
    if (threadIndex < kDepthTexels)
    {
        gsDepthSum[threadIndex] = 0;
        gsDepthSqSum[threadIndex] = 0;
        gsDepthCount[threadIndex] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadIndex == 0)
    {
        float3 position;
        if (updateCount == 0)
        {
            float bestT = 1.0e9;
            float3 bestDir = float3(0.0, 0.0, 0.0);
            for (uint i = 0; i < 14; ++i)
            {
                if (gsOffsetHitT[i] < bestT)
                {
                    bestT = gsOffsetHitT[i];
                    bestDir = kOffsetDirs[i];
                }
            }
            position = ApplyVirtualOffset(gridPosition, probeSpacing, bestT, bestDir);
        }
        else
        {
            const uint2 packedOffset = pool.Load2(recordAddress + 152);
            position = gridPosition + float3(
                f16tof32(packedOffset.x & 0xFFFF), f16tof32(packedOffset.x >> 16), f16tof32(packedOffset.y & 0xFFFF));
        }
        gsProbePosition = position;
    }
    GroupMemoryBarrierWithGroupSync();
    const float3 probePosition = gsProbePosition;
    const float depthClampMax = probeSpacing * 2.0;

    const uint totalRays = kUpdateThreads * gProbeBake.raysPerThread;
    const float3x3 rotation = ProbeRayRotation(probeIndex, updateCount);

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
        // SH の射影と深度モーメントのテクセル選択には、回転後のワールド方向を使う。
        const float3 dir = normalize(mul(rotation, FibonacciSphere(globalRay, totalRays)));
        const float3 radiance = TraceProbeRay(tlas, probePosition, dir, depthClampMax, backfaceHits, skyMisses);

        float y[9];
        ShBasis(dir, y);
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            sh[c] += radiance * y[c];
        }
    }
    if (backfaceHits > 0)
    {
        InterlockedAdd(gsBackfaceCount, backfaceHits);
    }
    if (skyMisses > 0)
    {
        InterlockedAdd(gsSkyMissCount, skyMisses);
    }

    const float weight = (4.0 * PI) / float(totalRays);
    [unroll]
    for (uint c = 0; c < 9; ++c)
    {
        gsSh[threadIndex * 9 + c] = sh[c] * weight;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = kUpdateThreads / 2; stride > 0; stride >>= 1)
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

    // ステージングへ生の結果を書く(1 タスク = 1 レコード。正本と同じ並び)。
    DescriptorHandle<RWByteAddressBuffer> stagingHandle = (DescriptorHandle<RWByteAddressBuffer>)gProbeBake.stagingIndex;
    RWByteAddressBuffer staging = stagingHandle;
    const uint stagingAddress = taskIndex * kProbeRecordBytes;
    if (threadIndex == 0)
    {
        const float bands[9] = { 1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25 };
        [unroll]
        for (uint c = 0; c < 9; ++c)
        {
            const float3 value = gsSh[c] * bands[c];
            staging.Store4(stagingAddress + c * 16,
                uint4(asuint(value.x), asuint(value.y), asuint(value.z), c == 0 ? probeIndex : 0u));
        }
        staging.Store(stagingAddress + 144, asuint(1.0 - float(gsBackfaceCount) / float(totalRays)));
        staging.Store(stagingAddress + 148, asuint(float(gsSkyMissCount) / float(totalRays)));
        const float3 probeOffset = probePosition - gridPosition;
        staging.Store2(stagingAddress + 152, uint2(
            f32tof16(probeOffset.x) | (f32tof16(probeOffset.y) << 16),
            f32tof16(probeOffset.z)));
    }
    if (threadIndex < kDepthTexels)
    {
        const uint count = gsDepthCount[threadIndex];
        uint packed = kMomentUnobserved;
        if (count > 0)
        {
            packed = PackMoments(float2(
                (float(gsDepthSum[threadIndex]) / 65536.0) / float(count),
                (float(gsDepthSqSum[threadIndex]) / 65536.0) / float(count)));
        }
        staging.Store(stagingAddress + 160 + threadIndex * 4, packed);
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsProbeVolumeCommit(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint taskIndex = dispatchThreadId.x;
    if (taskIndex >= gProbeBake.taskCount)
    {
        return;
    }
    DescriptorHandle<ByteAddressBuffer> stagingHandle = (DescriptorHandle<ByteAddressBuffer>)gProbeBake.stagingIndex;
    ByteAddressBuffer staging = stagingHandle;
    DescriptorHandle<RWByteAddressBuffer> poolHandle = (DescriptorHandle<RWByteAddressBuffer>)gProbeBake.poolUavIndex;
    RWByteAddressBuffer pool = poolHandle;

    const uint src = taskIndex * kProbeRecordBytes;
    const uint probeIndex = staging.Load(src + kStagingProbeIndex);
    const uint dst = probeIndex * kProbeRecordBytes;

    const uint updateCount = pool.Load(dst + kMetaUpdateCount);
    uint maskLo = pool.Load(dst + kMetaMaskLo);
    uint maskHi = pool.Load(dst + kMetaMaskHi);
    const float readiness = asfloat(pool.Load(dst + kMetaReadiness));

    // SH・validity・skyVisibility: 同じ係数の指数移動平均(どれも「今回の全レイ」の統計。別々に動くと拡散の採否と鏡面の遮蔽がずれる)。
    // 係数は 1/(n+1)(最初の数回は単純平均)と下限の大きい方。
    const float alpha = max(1.0 / float(updateCount + 1), gProbeBake.hysteresisMin);
    float3 blendedSh[9];
    [unroll]
    for (uint c = 0; c < 9; ++c)
    {
        const float3 previous = asfloat(pool.Load3(dst + c * 16));
        const float3 current = asfloat(staging.Load3(src + c * 16));
        blendedSh[c] = lerp(previous, current, alpha);
    }
    const float validity = lerp(asfloat(pool.Load(dst + 144)), asfloat(staging.Load(src + 144)), alpha);
    const float skyVisibility = lerp(asfloat(pool.Load(dst + 148)), asfloat(staging.Load(src + 148)), alpha);
    if (updateCount == 0)
    {
        pool.Store2(dst + 152, staging.Load2(src + 152)); // 位置補正は初回に決めた位置を保つ
    }

    // 距離モーメント: テクセル単位。今回観測したテクセルだけ混ぜる(初観測 = そのまま、2 回目以降 = 固定係数)。観測しなかったテクセルは保持。
    float2 observedSum = float2(0.0, 0.0);
    uint observedCount = 0;
    for (uint texel = 0; texel < 64; ++texel)
    {
        const bool high = texel >= 32;
        const uint bit = 1u << (texel & 31u);
        const bool seenBefore = ((high ? maskHi : maskLo) & bit) != 0;
        const uint packedNew = staging.Load(src + 160 + texel * 4);
        float2 value = float2(0.0, 0.0);
        bool has = seenBefore;
        if (seenBefore)
        {
            value = UnpackMoments(pool.Load(dst + 160 + texel * 4));
        }
        if (packedNew != kMomentUnobserved)
        {
            const float2 current = UnpackMoments(packedNew);
            value = seenBefore ? lerp(value, current, gProbeBake.momentBlend) : current;
            pool.Store(dst + 160 + texel * 4, PackMoments(value));
            if (high) { maskHi |= bit; } else { maskLo |= bit; }
            has = true;
        }
        if (has)
        {
            observedSum += value;
            ++observedCount;
        }
    }
    // まだ一度も観測していないテクセルは「遮蔽なし」で埋めず、そのプローブの観測済みテクセルの平均で埋める
    // (マスクは立てない = 次の実観測がそのまま上書きする)。
    if (observedCount > 0 && observedCount < 64)
    {
        const uint packedAverage = PackMoments(observedSum / float(observedCount));
        for (uint texel = 0; texel < 64; ++texel)
        {
            const bool high = texel >= 32;
            const uint bit = 1u << (texel & 31u);
            if (((high ? maskHi : maskLo) & bit) == 0)
            {
                pool.Store(dst + 160 + texel * 4, packedAverage);
            }
        }
    }

    // 準備度は実更新回数とは別に持ち、増えるだけ(下げるのは配置の作り直しとクリア = ゼロ埋めだけ)。
    const uint newCount = updateCount + 1;
    const float newReadiness = max(readiness, saturate(float(newCount) / float(max(gProbeBake.warmupUpdates, 1u))));
    [unroll]
    for (uint c = 0; c < 9; ++c)
    {
        uint metaValue = 0u; // 整数はビット列のまま書く(SH の移動平均に混ぜない)
        if (c == 0) { metaValue = newCount; }
        else if (c == 1) { metaValue = maskLo; }
        else if (c == 2) { metaValue = maskHi; }
        else if (c == 3) { metaValue = asuint(newReadiness); }
        pool.Store4(dst + c * 16, uint4(asuint(blendedSh[c].x), asuint(blendedSh[c].y), asuint(blendedSh[c].z), metaValue));
    }
    pool.Store(dst + 144, asuint(validity));
    pool.Store(dst + 148, asuint(skyVisibility));
}
