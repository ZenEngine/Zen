// メッシュレット影の SW ラスタ(不透明・CSM の正射影。Docs/Design/MeshletShadowMasked.md §3.7 の 2 段目)。
// HW のメッシュシェーダは画素 1 個程度の三角形で 2×2 画素単位の無駄が大きいので、影のテクセル程度まで LOD を落とした
// クラスタを compute でラスタし、**32bit の最小値アトミック**(標準 Z = 近いほど小さい。asuint は非負の float で単調)で
// 深度だけを書く。結果は全画面パス(PsShadowSwMerge)が SV_Depth で影マップへ合成する(深度テスト Less = HW の描画と
// 順序に依らず同じ結果)。
//
// HW の深度 PSO(MeshletShadowPass)と同じ規則に揃える:
// - 面の扱い: 片面は表(影のライト基底は鏡映 = 固定小数点の符号付き面積が正)だけ、両面は両方(ApplyShadowCulling)。鏡映インスタンスは
//   添字を入れ替えて非鏡映と同じ向きにする(LoadMeshletTriangle)。
// - 被覆: top-left 規則・24.8 固定小数点(主ビューの SW ラスタと同じ VisBufferRasterMath)。
// - 深度: 画面で線形補間 → D32 の深度バイアス(固定 32 × 2^(三角形の最大 z の指数 − 23) + 傾き 2.5 × 最大傾き)→ [0,1] に
//   クランプ(depth clip 無し = パンケーキング)。
// - Masked のスロットは描かない(マスク評価はバケット毎の HW の Masked 影 MS)。
// 出典: REAC 2025 Capcom スライド 32(影の SW ラスタ = 32bit アトミックの深度)、GDC2026 Anvil MicroPoly p52
// (SW の結果を深度へ合成してから HW を描く)。

import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Raster.VisBufferRasterMath;
import ZnShaders.Core.FullscreenTriangle;

struct MeshletShadowSwRasterConstants
{
    float4x4 viewProj;           // world → ライト clip(標準 Z)。cascadeFitSrv が有効ならそちらを使う

    uint visibleListSrv;         // uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;
    uint meshesSrv;
    uint slotsSrv;

    uint hasMaskedBuckets;       // 1 = Masked のスロットを読み飛ばす
    uint hasTwoSidedBuckets;     // 1 = 両面のスロットは裏面も描く
    uint windSrv;                // 植生の風(0xFFFFFFFF = 無し)
    uint visibleMeshletCapacity;

    uint outputWidth;
    uint outputHeight;
    uint swDepthUav;             // raw: uint × width × height(asuint(深度)。クリア = asuint(1.0))
    uint swDepthSrv;             // 合成パスが読む同じバッファ

    uint cascadeFitSrv;          // 真 SDSM(GPU フィット)。0xFFFFFFFF = viewProj 定数
    uint cascadeFitOffsetBytes;
    float depthBias;             // HW の DepthBias(固定。D32 では 2^(e−23) の倍数)
    float slopeScaledDepthBias;  // HW の SlopeScaledDepthBias

    // カリングが可視リストを [HW 担当][SW 担当] の 2 区画に詰めている(ハイブリッド分類)= SW 区画の先頭は counters[byte16]。
    uint countersSrv;
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<MeshletShadowSwRasterConstants> gShadowSw : register(b2);

static const uint kShadowSwClearDepthBits = 0x3F800000u; // asuint(1.0) = 遠(標準 Z)

[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowSwClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint pixel = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (pixel >= gShadowSw.outputWidth * gShadowSw.outputHeight)
    {
        return;
    }
    RWByteAddressBuffer depth = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.swDepthUav;
    depth.Store(pixel * 4, kShadowSwClearDepthBits);
}

// world → clip の行列(列 4 本)。GPU フィットでもグループで 1 回だけバッファから読む(頂点ごとに 4 回読み直さない)。
groupshared float4 gShadowSwClipCols[4];
groupshared int2 gShadowSwFp[kMeshletMaxVertices];
groupshared float gShadowSwZ[kMeshletMaxVertices];

// 三角形 1 枚(投影済み)をラスタする。
void RasterizeShadowTriangle(ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2, bool twoSided,
    int2 screenSize, RWByteAddressBuffer depthBuffer)
{
    const int2 fpMin = min(min(v0.fp, v1.fp), v2.fp);
    const int2 fpMax = max(max(v0.fp, v1.fp), v2.fp);
    const int2 bbMin = max((fpMin - 128 + 255) >> 8, int2(0, 0));
    const int2 bbMax = min((fpMax - 128) >> 8, screenSize - 1);
    if (bbMin.x > bbMax.x || bbMin.y > bbMax.y)
    {
        return; // 画素中心を 1 つも含まない・画面外
    }

    // 影の表は**符号付き面積が正**(ライト基底が鏡映なので主ビューの SW ラスタと逆。ApplyShadowCulling の
    // frontCounterClockwise と同じ規約)。表は頂点 1↔2 を入れ替えて負の面積にそろえ、以降は主ビューと同じ top-left 規則を使う。
    int64_t area2 = EdgeFixed(v0.fp, v1.fp, v2.fp);
    if (area2 < 0 && !twoSided)
    {
        return; // 裏(片面)
    }
    if (area2 > 0)
    {
        const ProjectedVertex swap = v1;
        v1 = v2;
        v2 = swap;
        area2 = -area2;
    }
    if (area2 == 0)
    {
        return; // 退化
    }
    const float invArea = 1.0 / (float)area2;

    // D32 の深度バイアス(D3D の規則): 固定分 = DepthBias × 2^(三角形の最大 z の指数 − 23)、傾き分 = SlopeScaled × 画素あたりの
    // 最大傾き。z の画面勾配は平面の式から求める(画素単位。固定小数点 → 画素 = /256)。
    const float2 p0 = float2(v0.fp) / 256.0;
    const float2 p1 = float2(v1.fp) / 256.0;
    const float2 p2 = float2(v2.fp) / 256.0;
    const float det = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
    const float dzdx = ((v1.z - v0.z) * (p2.y - p0.y) - (v2.z - v0.z) * (p1.y - p0.y)) / det;
    const float dzdy = ((v2.z - v0.z) * (p1.x - p0.x) - (v1.z - v0.z) * (p2.x - p0.x)) / det;
    const float maxZ = max(max(max(v0.z, v1.z), v2.z), 1.0e-30);
    const float r = exp2(floor(log2(maxZ)) - 23.0);
    const float bias = gShadowSw.depthBias * r + gShadowSw.slopeScaledDepthBias * max(abs(dzdx), abs(dzdy));

    const int64_t bias0 = IsTopLeftEdge(v1.fp, v2.fp) ? 0 : 1;
    const int64_t bias1 = IsTopLeftEdge(v2.fp, v0.fp) ? 0 : 1;
    const int64_t bias2 = IsTopLeftEdge(v0.fp, v1.fp) ? 0 : 1;
    for (int y = bbMin.y; y <= bbMax.y; ++y)
    {
        for (int x = bbMin.x; x <= bbMax.x; ++x)
        {
            const int2 p = int2(x, y) * 256 + 128;
            const int64_t e0 = EdgeFixed(v1.fp, v2.fp, p);
            const int64_t e1 = EdgeFixed(v2.fp, v0.fp, p);
            const int64_t e2 = EdgeFixed(v0.fp, v1.fp, p);
            if (e0 + bias0 > 0 || e1 + bias1 > 0 || e2 + bias2 > 0)
            {
                continue;
            }
            const float3 bary = float3((float)e0, (float)e1, (float)e2) * invArea;
            const float depth = saturate(bary.x * v0.z + bary.y * v1.z + bary.z * v2.z + bias);
            uint original;
            depthBuffer.InterlockedMin((uint(y) * gShadowSw.outputWidth + uint(x)) * 4, asuint(depth), original);
        }
    }
}

// 1 グループ = SW 区画の 1 クラスタ(カリングの SW 担当の起動引数 = swDispatchArgs をそのまま compute の起動に使う)。
// 区画の先頭 = counters[byte16](HW 担当の数)。どのクラスタを SW にするかはカリングが 1 回だけ決めている(投影半径 < しきい値・
// Masked は常に HW)= ここで再判定しない(HW と SW で式がずれると穴か二重描画になる)。
[numthreads(128, 1, 1)]
[shader("compute")]
void CsShadowSwRaster(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gShadowSw.countersSrv;
    const uint slot = counters.Load(16) + FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    if (slot >= gShadowSw.visibleMeshletCapacity)
    {
        return;
    }
    const uint2 visible = LoadVisibleListEntry(gShadowSw.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return;
    }
    const MeshletInstanceRecord instance = LoadMeshletInstance(gShadowSw.instancesSrv, gShadowSw.meshesSrv, visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, visible.y);
    if (MeshletSlotIsMasked(gShadowSw.slotsSrv, instance, header, gShadowSw.hasMaskedBuckets))
    {
        return; // Masked はバケット毎の HW の Masked 影 MS が描く
    }
    const bool twoSided = MeshletSlotIsTwoSided(gShadowSw.slotsSrv, instance, header, gShadowSw.hasTwoSidedBuckets);
    const uint vertexCount = MeshletVertexCount(header);
    const uint triangleCount = MeshletTriangleCount(header);
    const int2 screenSize = int2(gShadowSw.outputWidth, gShadowSw.outputHeight);

    if (thread == 0)
    {
        if (gShadowSw.cascadeFitSrv != 0xFFFFFFFFu)
        {
            ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gShadowSw.cascadeFitSrv;
            const uint base = gShadowSw.cascadeFitOffsetBytes;
            gShadowSwClipCols[0] = asfloat(fit.Load4(base + 0));
            gShadowSwClipCols[1] = asfloat(fit.Load4(base + 16));
            gShadowSwClipCols[2] = asfloat(fit.Load4(base + 32));
            gShadowSwClipCols[3] = asfloat(fit.Load4(base + 48));
        }
        else
        {
            // mul(M, v) = M の列の線形結合(Slang の float4x4 は行で持つ = 列 j は M[i][j])。
            const float4x4 m = gShadowSw.viewProj;
            gShadowSwClipCols[0] = float4(m[0][0], m[1][0], m[2][0], m[3][0]);
            gShadowSwClipCols[1] = float4(m[0][1], m[1][1], m[2][1], m[3][1]);
            gShadowSwClipCols[2] = float4(m[0][2], m[1][2], m[2][2], m[3][2]);
            gShadowSwClipCols[3] = float4(m[0][3], m[1][3], m[2][3], m[3][3]);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (thread < vertexCount)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, thread);
        ByteAddressBuffer vertices = instance.VerticesGroupUniform();
        const float3 positionLocal = ApplyFoliageWind(instance, vertices, globalVertex,
            LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gShadowSw.windSrv, true);
        // 正射影(w = 1)なので near クリップは要らない(z < 0 はパンケーキングで 0 に潰れる = HW の depth clip 無しと同じ)。
        const float3 positionWorld = TransformPoint(instance, positionLocal);
        const float4 clip = gShadowSwClipCols[0] * positionWorld.x + gShadowSwClipCols[1] * positionWorld.y
            + gShadowSwClipCols[2] * positionWorld.z + gShadowSwClipCols[3];
        const ProjectedVertex projected = ProjectClip(clip, float2(screenSize));
        gShadowSwFp[thread] = projected.fp;
        gShadowSwZ[thread] = projected.z;
    }
    GroupMemoryBarrierWithGroupSync();

    RWByteAddressBuffer depthBuffer = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.swDepthUav;
    const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
    for (uint t = thread; t < triangleCount; t += 128)
    {
        const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, t, mirrored);
        ProjectedVertex v0;
        v0.fp = gShadowSwFp[tri.x];
        v0.z = gShadowSwZ[tri.x];
        ProjectedVertex v1;
        v1.fp = gShadowSwFp[tri.y];
        v1.z = gShadowSwZ[tri.y];
        ProjectedVertex v2;
        v2.fp = gShadowSwFp[tri.z];
        v2.z = gShadowSwZ[tri.z];
        RasterizeShadowTriangle(v0, v1, v2, twoSided, screenSize, depthBuffer);
    }
}

// ---- 合成: SW の深度を影マップへ(全画面三角形 + SV_Depth。深度テスト Less)。 ----
[shader("vertex")]
FullscreenVsOut VsShadowSwMerge(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float PsShadowSwMerge(FullscreenVsOut input) : SV_Depth
{
    const uint2 pixel = uint2(input.position.xy);
    ByteAddressBuffer depth = (DescriptorHandle<ByteAddressBuffer>)gShadowSw.swDepthSrv;
    const uint bits = depth.Load((pixel.y * gShadowSw.outputWidth + pixel.x) * 4);
    if (bits >= kShadowSwClearDepthBits)
    {
        discard; // SW が何も書かなかった画素(クリア値のまま)
    }
    return asfloat(bits);
}
