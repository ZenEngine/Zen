// インスタンスごとの遮蔽ビット(主ビュー)。インスタンスの箱(ローカルの AABB を行列で置いた 8 隅)を今フレームの Hi-Z に当て、
// 隠れていたインスタンスのビットを立てる(判定していないスロットは 0 = 隠れていない扱い)。結果は MeshletInstanceVisibilityPass(C++)が数フレーム遅れで読み戻し、
// テクスチャストリーミングの見積もりが「視錐台の内側だが箱が遮蔽されているインスタンス」の要求を粗くするのに使う
// (Docs/Design/VideoMemoryBudget.md §8.5)。

import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Cull.MeshletCullMath;

struct MeshletInstanceVisibilityConstants
{
    float4x4 viewProj;       // 今フレームのジッタなしの行列(Hi-Z の元の深度はジッタ付き。ずれは判定の矩形の余白が覆う)

    uint instancesSrv;       // インスタンスレコード
    uint meshesSrv;          // メッシュレコード
    uint hzbSrv;             // 今フレームの Hi-Z(reverse-Z・Min 縮小 = 各テクセルは最遠)
    uint bitsUav;            // uint × wordCount(bit = インスタンスのスロット番号。1 = 判定して隠れていた)

    uint wordCount;
    uint instanceCount;
    uint hzbWidth;
    uint hzbHeight;

    uint hzbMipCount;
    uint probeFlags;         // 判定の粗さの閾値と bit(カリングの occlusionMinHzbTexels と同じ形)
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<MeshletInstanceVisibilityConstants> gMeshletInstanceVisibility : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletInstanceVisibilityClear(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x < gMeshletInstanceVisibility.wordCount)
    {
        RWByteAddressBuffer bits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletInstanceVisibility.bitsUav;
        bits.Store(dtid.x * 4, 0u);
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletInstanceVisibilityMark(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint instanceIndex = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (instanceIndex >= gMeshletInstanceVisibility.instanceCount)
    {
        return;
    }
    const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletInstanceVisibility.instancesSrv,
        gMeshletInstanceVisibility.meshesSrv, instanceIndex);
    if (instance.totalMeshletCount == 0)
    {
        return; // 空きスロット = 判定しない(ビットは 0 のまま = 隠れていない扱い。読む側が後のフレームでここを新しいインスタンスとして引いても粗くしない)
    }
    // 箱: 変形しないメッシュはローカルの AABB。スキンは毎フレームの境界球を包む立方体(AABB は変形前の形)。
    const bool skinned = (instance.flags & kMeshletInstanceFlagSkinned) != 0;
    const float3 center = skinned ? instance.boundsCenterRadius.xyz : instance.aabbCenter;
    const float3 extent = skinned ? instance.boundsCenterRadius.www : instance.aabbExtent;
    ProjectedPointBounds bounds = MakeProjectedPointBounds();
    for (uint corner = 0; corner < 8; ++corner)
    {
        const float3 local = center + extent * float3((corner & 1u) != 0 ? 1.0 : -1.0, (corner & 2u) != 0 ? 1.0 : -1.0,
            (corner & 4u) != 0 ? 1.0 : -1.0);
        AccumulateProjectedPoint(bounds, mul(gMeshletInstanceVisibility.viewProj, float4(TransformPoint(instance, local), 1.0)));
    }
    // 画面にかかる部分だけで判定する(今フレームの Hi-Z なので、画面の中の部分は確かな値)。全部が画面の外・カメラの後ろへ回る隅がある・
    // 粗すぎる mip は「判定しない」= 隠れていない扱い(視錐台の外は CPU の見積もりが別に見る)。
    const HzbProbeSetup setup = ComputeHzbProbeFromPointBounds(bounds, 1u, gMeshletInstanceVisibility.hzbWidth,
        gMeshletInstanceVisibility.hzbHeight, gMeshletInstanceVisibility.hzbMipCount,
        gMeshletInstanceVisibility.probeFlags | kHzbProbeClampToScreen);
    bool occluded = false;
    if (setup.proceed)
    {
        Texture2D<float4> hzb = (DescriptorHandle<Texture2D<float4>>)gMeshletInstanceVisibility.hzbSrv;
        float farthest = 1.0;
        for (int y = setup.texelMin.y; y <= setup.texelMax.y; ++y)
        {
            for (int x = setup.texelMin.x; x <= setup.texelMax.x; ++x)
            {
                farthest = min(farthest, hzb.Load(int3(x, y, (int)setup.mip)).x);
            }
        }
        occluded = setup.nearestDepth < farthest;
    }
    // ビット 1 = 判定して隠れていた。判定していないスロットは 0 = 隠れていない扱い(分からないものを粗くしない)。
    if (occluded)
    {
        RWByteAddressBuffer bits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletInstanceVisibility.bitsUav;
        bits.InterlockedOr((instanceIndex >> 5) * 4, 1u << (instanceIndex & 31u));
    }
}
