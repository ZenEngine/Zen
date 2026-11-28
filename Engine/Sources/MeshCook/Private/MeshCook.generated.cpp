// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Math/Vector3.h>
#include <type_traits>

static_assert(sizeof(::zen::Vector3f) == 12, "Vector3f は wire 公認型: レイアウト変更不可");
static_assert(alignof(::zen::Vector3f) == 4, "Vector3f は wire 公認型: レイアウト変更不可");
static_assert(std::is_trivially_copyable_v<::zen::Vector3f>, "Vector3f は wire 公認型: トリビアル必須");

static_assert(sizeof(::zen::StaticMeshSubMesh) == 12, "product layout drift: StaticMeshSubMesh");
static_assert(alignof(::zen::StaticMeshSubMesh) == 4, "product layout drift: StaticMeshSubMesh");
static_assert(offsetof(::zen::StaticMeshSubMesh, firstIndex) == 0, "product layout drift: StaticMeshSubMesh.firstIndex");
static_assert(offsetof(::zen::StaticMeshSubMesh, indexCount) == 4, "product layout drift: StaticMeshSubMesh.indexCount");
static_assert(offsetof(::zen::StaticMeshSubMesh, materialSlot) == 8, "product layout drift: StaticMeshSubMesh.materialSlot");

static_assert(sizeof(::zen::CollisionHullRange) == 16, "product layout drift: CollisionHullRange");
static_assert(alignof(::zen::CollisionHullRange) == 4, "product layout drift: CollisionHullRange");
static_assert(offsetof(::zen::CollisionHullRange, pointOffset) == 0, "product layout drift: CollisionHullRange.pointOffset");
static_assert(offsetof(::zen::CollisionHullRange, pointCount) == 4, "product layout drift: CollisionHullRange.pointCount");
static_assert(offsetof(::zen::CollisionHullRange, indexOffset) == 8, "product layout drift: CollisionHullRange.indexOffset");
static_assert(offsetof(::zen::CollisionHullRange, indexCount) == 12, "product layout drift: CollisionHullRange.indexCount");

static_assert(sizeof(::zen::CollisionHullPoint) == 12, "product layout drift: CollisionHullPoint");
static_assert(alignof(::zen::CollisionHullPoint) == 4, "product layout drift: CollisionHullPoint");
static_assert(offsetof(::zen::CollisionHullPoint, x) == 0, "product layout drift: CollisionHullPoint.x");
static_assert(offsetof(::zen::CollisionHullPoint, y) == 4, "product layout drift: CollisionHullPoint.y");
static_assert(offsetof(::zen::CollisionHullPoint, z) == 8, "product layout drift: CollisionHullPoint.z");

static_assert(sizeof(::zen::StaticMeshMeshletLod) == 12, "product layout drift: StaticMeshMeshletLod");
static_assert(alignof(::zen::StaticMeshMeshletLod) == 4, "product layout drift: StaticMeshMeshletLod");
static_assert(offsetof(::zen::StaticMeshMeshletLod, meshletOffset) == 0, "product layout drift: StaticMeshMeshletLod.meshletOffset");
static_assert(offsetof(::zen::StaticMeshMeshletLod, meshletCount) == 4, "product layout drift: StaticMeshMeshletLod.meshletCount");
static_assert(offsetof(::zen::StaticMeshMeshletLod, error) == 8, "product layout drift: StaticMeshMeshletLod.error");

static_assert(sizeof(::zen::MeshStreamingPage) == 40, "product layout drift: MeshStreamingPage");
static_assert(alignof(::zen::MeshStreamingPage) == 4, "product layout drift: MeshStreamingPage");
static_assert(offsetof(::zen::MeshStreamingPage, dataOffset) == 0, "product layout drift: MeshStreamingPage.dataOffset");
static_assert(offsetof(::zen::MeshStreamingPage, dataSize) == 4, "product layout drift: MeshStreamingPage.dataSize");
static_assert(offsetof(::zen::MeshStreamingPage, firstCluster) == 8, "product layout drift: MeshStreamingPage.firstCluster");
static_assert(offsetof(::zen::MeshStreamingPage, clusterCount) == 12, "product layout drift: MeshStreamingPage.clusterCount");
static_assert(offsetof(::zen::MeshStreamingPage, vertexRefCount) == 16, "product layout drift: MeshStreamingPage.vertexRefCount");
static_assert(offsetof(::zen::MeshStreamingPage, triangleCount) == 20, "product layout drift: MeshStreamingPage.triangleCount");
static_assert(offsetof(::zen::MeshStreamingPage, vertexDataOffset) == 24, "product layout drift: MeshStreamingPage.vertexDataOffset");
static_assert(offsetof(::zen::MeshStreamingPage, vertexCount) == 28, "product layout drift: MeshStreamingPage.vertexCount");
static_assert(offsetof(::zen::MeshStreamingPage, firstDependency) == 32, "product layout drift: MeshStreamingPage.firstDependency");
static_assert(offsetof(::zen::MeshStreamingPage, dependencyCount) == 36, "product layout drift: MeshStreamingPage.dependencyCount");

static_assert(sizeof(::zen::MeshStreamingRootLayout) == 28, "product layout drift: MeshStreamingRootLayout");
static_assert(alignof(::zen::MeshStreamingRootLayout) == 4, "product layout drift: MeshStreamingRootLayout");
static_assert(offsetof(::zen::MeshStreamingRootLayout, meshletViewOffset) == 0, "product layout drift: MeshStreamingRootLayout.meshletViewOffset");
static_assert(offsetof(::zen::MeshStreamingRootLayout, lodsOffset) == 4, "product layout drift: MeshStreamingRootLayout.lodsOffset");
static_assert(offsetof(::zen::MeshStreamingRootLayout, cullInfoOffset) == 8, "product layout drift: MeshStreamingRootLayout.cullInfoOffset");
static_assert(offsetof(::zen::MeshStreamingRootLayout, streamHeaderOffset) == 12, "product layout drift: MeshStreamingRootLayout.streamHeaderOffset");
static_assert(offsetof(::zen::MeshStreamingRootLayout, clusterDataOffset) == 16, "product layout drift: MeshStreamingRootLayout.clusterDataOffset");
static_assert(offsetof(::zen::MeshStreamingRootLayout, vertexDataOffset) == 20, "product layout drift: MeshStreamingRootLayout.vertexDataOffset");
static_assert(offsetof(::zen::MeshStreamingRootLayout, vertexCount) == 24, "product layout drift: MeshStreamingRootLayout.vertexCount");

static_assert(sizeof(::zen::MeshProduct) == 320, "product layout drift: MeshProduct");
static_assert(alignof(::zen::MeshProduct) == 8, "product layout drift: MeshProduct");
static_assert(offsetof(::zen::MeshProduct, vertexCount) == 0, "product layout drift: MeshProduct.vertexCount");
static_assert(offsetof(::zen::MeshProduct, indexCount) == 4, "product layout drift: MeshProduct.indexCount");
static_assert(offsetof(::zen::MeshProduct, vertexStride) == 8, "product layout drift: MeshProduct.vertexStride");
static_assert(offsetof(::zen::MeshProduct, boundsMin) == 12, "product layout drift: MeshProduct.boundsMin");
static_assert(offsetof(::zen::MeshProduct, boundsMax) == 24, "product layout drift: MeshProduct.boundsMax");
static_assert(offsetof(::zen::MeshProduct, subMeshes) == 36, "product layout drift: MeshProduct.subMeshes");
static_assert(offsetof(::zen::MeshProduct, meshletLods) == 44, "product layout drift: MeshProduct.meshletLods");
static_assert(offsetof(::zen::MeshProduct, meshletCount) == 52, "product layout drift: MeshProduct.meshletCount");
static_assert(offsetof(::zen::MeshProduct, meshletVertexCount) == 56, "product layout drift: MeshProduct.meshletVertexCount");
static_assert(offsetof(::zen::MeshProduct, meshletTriangleCount) == 60, "product layout drift: MeshProduct.meshletTriangleCount");
static_assert(offsetof(::zen::MeshProduct, meshletCullInfoCount) == 64, "product layout drift: MeshProduct.meshletCullInfoCount");
static_assert(offsetof(::zen::MeshProduct, vertexChunk) == 68, "product layout drift: MeshProduct.vertexChunk");
static_assert(offsetof(::zen::MeshProduct, indexChunk) == 72, "product layout drift: MeshProduct.indexChunk");
static_assert(offsetof(::zen::MeshProduct, meshletChunk) == 76, "product layout drift: MeshProduct.meshletChunk");
static_assert(offsetof(::zen::MeshProduct, meshletVertexChunk) == 80, "product layout drift: MeshProduct.meshletVertexChunk");
static_assert(offsetof(::zen::MeshProduct, meshletTriangleChunk) == 84, "product layout drift: MeshProduct.meshletTriangleChunk");
static_assert(offsetof(::zen::MeshProduct, meshletCullInfoChunk) == 88, "product layout drift: MeshProduct.meshletCullInfoChunk");
static_assert(offsetof(::zen::MeshProduct, defaultMaterials) == 92, "product layout drift: MeshProduct.defaultMaterials");
static_assert(offsetof(::zen::MeshProduct, collisionHulls) == 100, "product layout drift: MeshProduct.collisionHulls");
static_assert(offsetof(::zen::MeshProduct, collisionHullIndices) == 108, "product layout drift: MeshProduct.collisionHullIndices");
static_assert(offsetof(::zen::MeshProduct, collisionFlags) == 116, "product layout drift: MeshProduct.collisionFlags");
static_assert(offsetof(::zen::MeshProduct, complexPositionCount) == 120, "product layout drift: MeshProduct.complexPositionCount");
static_assert(offsetof(::zen::MeshProduct, complexIndexCount) == 124, "product layout drift: MeshProduct.complexIndexCount");
static_assert(offsetof(::zen::MeshProduct, complexPositionChunk) == 128, "product layout drift: MeshProduct.complexPositionChunk");
static_assert(offsetof(::zen::MeshProduct, complexIndexChunk) == 132, "product layout drift: MeshProduct.complexIndexChunk");
static_assert(offsetof(::zen::MeshProduct, foliageVertexCount) == 136, "product layout drift: MeshProduct.foliageVertexCount");
static_assert(offsetof(::zen::MeshProduct, foliageChunk) == 140, "product layout drift: MeshProduct.foliageChunk");
static_assert(offsetof(::zen::MeshProduct, collisionDefault) == 144, "product layout drift: MeshProduct.collisionDefault");
static_assert(offsetof(::zen::MeshProduct, collisionHullPointCount) == 148, "product layout drift: MeshProduct.collisionHullPointCount");
static_assert(offsetof(::zen::MeshProduct, collisionHullPointChunk) == 152, "product layout drift: MeshProduct.collisionHullPointChunk");
static_assert(offsetof(::zen::MeshProduct, collisionHash) == 160, "product layout drift: MeshProduct.collisionHash");
static_assert(offsetof(::zen::MeshProduct, productFlags) == 168, "product layout drift: MeshProduct.productFlags");
static_assert(offsetof(::zen::MeshProduct, subMeshUvDensity) == 172, "product layout drift: MeshProduct.subMeshUvDensity");
static_assert(offsetof(::zen::MeshProduct, subMeshUv1Density) == 180, "product layout drift: MeshProduct.subMeshUv1Density");
static_assert(offsetof(::zen::MeshProduct, subMeshBounds) == 188, "product layout drift: MeshProduct.subMeshBounds");
static_assert(offsetof(::zen::MeshProduct, streamingPages) == 196, "product layout drift: MeshProduct.streamingPages");
static_assert(offsetof(::zen::MeshProduct, streamingDependencies) == 204, "product layout drift: MeshProduct.streamingDependencies");
static_assert(offsetof(::zen::MeshProduct, streamingFallbackRanges) == 212, "product layout drift: MeshProduct.streamingFallbackRanges");
static_assert(offsetof(::zen::MeshProduct, streamingRoot) == 220, "product layout drift: MeshProduct.streamingRoot");
static_assert(offsetof(::zen::MeshProduct, streamingClusterCount) == 248, "product layout drift: MeshProduct.streamingClusterCount");
static_assert(offsetof(::zen::MeshProduct, streamingRootClusterCount) == 252, "product layout drift: MeshProduct.streamingRootClusterCount");
static_assert(offsetof(::zen::MeshProduct, streamingFallbackVertexCount) == 256, "product layout drift: MeshProduct.streamingFallbackVertexCount");
static_assert(offsetof(::zen::MeshProduct, streamingFallbackIndexCount) == 260, "product layout drift: MeshProduct.streamingFallbackIndexCount");
static_assert(offsetof(::zen::MeshProduct, streamingPositionBias) == 264, "product layout drift: MeshProduct.streamingPositionBias");
static_assert(offsetof(::zen::MeshProduct, streamingPositionStep) == 276, "product layout drift: MeshProduct.streamingPositionStep");
static_assert(offsetof(::zen::MeshProduct, streamingRootChunk) == 280, "product layout drift: MeshProduct.streamingRootChunk");
static_assert(offsetof(::zen::MeshProduct, streamingFallbackIndexChunk) == 284, "product layout drift: MeshProduct.streamingFallbackIndexChunk");
static_assert(offsetof(::zen::MeshProduct, streamingPageChunk) == 288, "product layout drift: MeshProduct.streamingPageChunk");
static_assert(offsetof(::zen::MeshProduct, streamingLod0VertexCount) == 292, "product layout drift: MeshProduct.streamingLod0VertexCount");
static_assert(offsetof(::zen::MeshProduct, streamingLod0TriangleCount) == 296, "product layout drift: MeshProduct.streamingLod0TriangleCount");
static_assert(offsetof(::zen::MeshProduct, vertexAttributeCount) == 300, "product layout drift: MeshProduct.vertexAttributeCount");
static_assert(offsetof(::zen::MeshProduct, vertexAttributeChunk) == 304, "product layout drift: MeshProduct.vertexAttributeChunk");
static_assert(offsetof(::zen::MeshProduct, vertexAttributeFlags) == 308, "product layout drift: MeshProduct.vertexAttributeFlags");
static_assert(offsetof(::zen::MeshProduct, meshletHierarchyWordCount) == 312, "product layout drift: MeshProduct.meshletHierarchyWordCount");
static_assert(offsetof(::zen::MeshProduct, meshletHierarchyChunk) == 316, "product layout drift: MeshProduct.meshletHierarchyChunk");

static_assert(sizeof(::zen::SkeletonJointProduct) == 56, "product layout drift: SkeletonJointProduct");
static_assert(alignof(::zen::SkeletonJointProduct) == 8, "product layout drift: SkeletonJointProduct");
static_assert(offsetof(::zen::SkeletonJointProduct, pathHash) == 0, "product layout drift: SkeletonJointProduct.pathHash");
static_assert(offsetof(::zen::SkeletonJointProduct, parentIndex) == 8, "product layout drift: SkeletonJointProduct.parentIndex");
static_assert(offsetof(::zen::SkeletonJointProduct, _reserved) == 12, "product layout drift: SkeletonJointProduct._reserved");
static_assert(offsetof(::zen::SkeletonJointProduct, translationX) == 16, "product layout drift: SkeletonJointProduct.translationX");
static_assert(offsetof(::zen::SkeletonJointProduct, translationY) == 20, "product layout drift: SkeletonJointProduct.translationY");
static_assert(offsetof(::zen::SkeletonJointProduct, translationZ) == 24, "product layout drift: SkeletonJointProduct.translationZ");
static_assert(offsetof(::zen::SkeletonJointProduct, rotationX) == 28, "product layout drift: SkeletonJointProduct.rotationX");
static_assert(offsetof(::zen::SkeletonJointProduct, rotationY) == 32, "product layout drift: SkeletonJointProduct.rotationY");
static_assert(offsetof(::zen::SkeletonJointProduct, rotationZ) == 36, "product layout drift: SkeletonJointProduct.rotationZ");
static_assert(offsetof(::zen::SkeletonJointProduct, rotationW) == 40, "product layout drift: SkeletonJointProduct.rotationW");
static_assert(offsetof(::zen::SkeletonJointProduct, scaleX) == 44, "product layout drift: SkeletonJointProduct.scaleX");
static_assert(offsetof(::zen::SkeletonJointProduct, scaleY) == 48, "product layout drift: SkeletonJointProduct.scaleY");
static_assert(offsetof(::zen::SkeletonJointProduct, scaleZ) == 52, "product layout drift: SkeletonJointProduct.scaleZ");

static_assert(sizeof(::zen::SkeletonProduct) == 20, "product layout drift: SkeletonProduct");
static_assert(alignof(::zen::SkeletonProduct) == 4, "product layout drift: SkeletonProduct");
static_assert(offsetof(::zen::SkeletonProduct, jointCount) == 0, "product layout drift: SkeletonProduct.jointCount");
static_assert(offsetof(::zen::SkeletonProduct, joints) == 4, "product layout drift: SkeletonProduct.joints");
static_assert(offsetof(::zen::SkeletonProduct, jointNames) == 12, "product layout drift: SkeletonProduct.jointNames");

static_assert(sizeof(::zen::SkinnedMeshLodProduct) == 80, "product layout drift: SkinnedMeshLodProduct");
static_assert(alignof(::zen::SkinnedMeshLodProduct) == 4, "product layout drift: SkinnedMeshLodProduct");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, vertexCount) == 0, "product layout drift: SkinnedMeshLodProduct.vertexCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, indexCount) == 4, "product layout drift: SkinnedMeshLodProduct.indexCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletCount) == 8, "product layout drift: SkinnedMeshLodProduct.meshletCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletVertexCount) == 12, "product layout drift: SkinnedMeshLodProduct.meshletVertexCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletTriangleCount) == 16, "product layout drift: SkinnedMeshLodProduct.meshletTriangleCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletCullInfoCount) == 20, "product layout drift: SkinnedMeshLodProduct.meshletCullInfoCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, vertexChunk) == 24, "product layout drift: SkinnedMeshLodProduct.vertexChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, indexChunk) == 28, "product layout drift: SkinnedMeshLodProduct.indexChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletChunk) == 32, "product layout drift: SkinnedMeshLodProduct.meshletChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletVertexChunk) == 36, "product layout drift: SkinnedMeshLodProduct.meshletVertexChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletTriangleChunk) == 40, "product layout drift: SkinnedMeshLodProduct.meshletTriangleChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletCullInfoChunk) == 44, "product layout drift: SkinnedMeshLodProduct.meshletCullInfoChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, skinWeightChunk) == 48, "product layout drift: SkinnedMeshLodProduct.skinWeightChunk");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, skinJointCount) == 52, "product layout drift: SkinnedMeshLodProduct.skinJointCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, skinJointOffset) == 56, "product layout drift: SkinnedMeshLodProduct.skinJointOffset");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, subMeshCount) == 60, "product layout drift: SkinnedMeshLodProduct.subMeshCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, subMeshOffset) == 64, "product layout drift: SkinnedMeshLodProduct.subMeshOffset");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletLodCount) == 68, "product layout drift: SkinnedMeshLodProduct.meshletLodCount");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, meshletLodOffset) == 72, "product layout drift: SkinnedMeshLodProduct.meshletLodOffset");
static_assert(offsetof(::zen::SkinnedMeshLodProduct, screenSize) == 76, "product layout drift: SkinnedMeshLodProduct.screenSize");

static_assert(sizeof(::zen::SkinnedMeshProduct) == 232, "product layout drift: SkinnedMeshProduct");
static_assert(alignof(::zen::SkinnedMeshProduct) == 8, "product layout drift: SkinnedMeshProduct");
static_assert(offsetof(::zen::SkinnedMeshProduct, vertexCount) == 0, "product layout drift: SkinnedMeshProduct.vertexCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, indexCount) == 4, "product layout drift: SkinnedMeshProduct.indexCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, vertexStride) == 8, "product layout drift: SkinnedMeshProduct.vertexStride");
static_assert(offsetof(::zen::SkinnedMeshProduct, boundsMin) == 12, "product layout drift: SkinnedMeshProduct.boundsMin");
static_assert(offsetof(::zen::SkinnedMeshProduct, boundsMax) == 24, "product layout drift: SkinnedMeshProduct.boundsMax");
static_assert(offsetof(::zen::SkinnedMeshProduct, subMeshes) == 36, "product layout drift: SkinnedMeshProduct.subMeshes");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletLods) == 44, "product layout drift: SkinnedMeshProduct.meshletLods");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletCount) == 52, "product layout drift: SkinnedMeshProduct.meshletCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletVertexCount) == 56, "product layout drift: SkinnedMeshProduct.meshletVertexCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletTriangleCount) == 60, "product layout drift: SkinnedMeshProduct.meshletTriangleCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletCullInfoCount) == 64, "product layout drift: SkinnedMeshProduct.meshletCullInfoCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, vertexChunk) == 68, "product layout drift: SkinnedMeshProduct.vertexChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, indexChunk) == 72, "product layout drift: SkinnedMeshProduct.indexChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletChunk) == 76, "product layout drift: SkinnedMeshProduct.meshletChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletVertexChunk) == 80, "product layout drift: SkinnedMeshProduct.meshletVertexChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletTriangleChunk) == 84, "product layout drift: SkinnedMeshProduct.meshletTriangleChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletCullInfoChunk) == 88, "product layout drift: SkinnedMeshProduct.meshletCullInfoChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, skeletonGuid) == 96, "product layout drift: SkinnedMeshProduct.skeletonGuid");
static_assert(offsetof(::zen::SkinnedMeshProduct, skinJointCount) == 112, "product layout drift: SkinnedMeshProduct.skinJointCount");
static_assert(offsetof(::zen::SkinnedMeshProduct, skinJointPathHashes) == 116, "product layout drift: SkinnedMeshProduct.skinJointPathHashes");
static_assert(offsetof(::zen::SkinnedMeshProduct, inverseBind) == 124, "product layout drift: SkinnedMeshProduct.inverseBind");
static_assert(offsetof(::zen::SkinnedMeshProduct, jointBounds) == 132, "product layout drift: SkinnedMeshProduct.jointBounds");
static_assert(offsetof(::zen::SkinnedMeshProduct, quantBoundsMinX) == 140, "product layout drift: SkinnedMeshProduct.quantBoundsMinX");
static_assert(offsetof(::zen::SkinnedMeshProduct, quantBoundsMinY) == 144, "product layout drift: SkinnedMeshProduct.quantBoundsMinY");
static_assert(offsetof(::zen::SkinnedMeshProduct, quantBoundsMinZ) == 148, "product layout drift: SkinnedMeshProduct.quantBoundsMinZ");
static_assert(offsetof(::zen::SkinnedMeshProduct, quantBoundsMaxX) == 152, "product layout drift: SkinnedMeshProduct.quantBoundsMaxX");
static_assert(offsetof(::zen::SkinnedMeshProduct, quantBoundsMaxY) == 156, "product layout drift: SkinnedMeshProduct.quantBoundsMaxY");
static_assert(offsetof(::zen::SkinnedMeshProduct, quantBoundsMaxZ) == 160, "product layout drift: SkinnedMeshProduct.quantBoundsMaxZ");
static_assert(offsetof(::zen::SkinnedMeshProduct, skinWeightChunk) == 164, "product layout drift: SkinnedMeshProduct.skinWeightChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, meshletInfluenceJointChunk) == 168, "product layout drift: SkinnedMeshProduct.meshletInfluenceJointChunk");
static_assert(offsetof(::zen::SkinnedMeshProduct, defaultMaterials) == 172, "product layout drift: SkinnedMeshProduct.defaultMaterials");
static_assert(offsetof(::zen::SkinnedMeshProduct, lods) == 180, "product layout drift: SkinnedMeshProduct.lods");
static_assert(offsetof(::zen::SkinnedMeshProduct, lodSkinJointPathHashes) == 188, "product layout drift: SkinnedMeshProduct.lodSkinJointPathHashes");
static_assert(offsetof(::zen::SkinnedMeshProduct, lodInverseBind) == 196, "product layout drift: SkinnedMeshProduct.lodInverseBind");
static_assert(offsetof(::zen::SkinnedMeshProduct, lodJointBounds) == 204, "product layout drift: SkinnedMeshProduct.lodJointBounds");
static_assert(offsetof(::zen::SkinnedMeshProduct, lodSubMeshes) == 212, "product layout drift: SkinnedMeshProduct.lodSubMeshes");
static_assert(offsetof(::zen::SkinnedMeshProduct, lodMeshletLods) == 220, "product layout drift: SkinnedMeshProduct.lodMeshletLods");

static_assert(sizeof(::zen::AnimRootMotionKey) == 28, "product layout drift: AnimRootMotionKey");
static_assert(alignof(::zen::AnimRootMotionKey) == 4, "product layout drift: AnimRootMotionKey");
static_assert(offsetof(::zen::AnimRootMotionKey, translationX) == 0, "product layout drift: AnimRootMotionKey.translationX");
static_assert(offsetof(::zen::AnimRootMotionKey, translationY) == 4, "product layout drift: AnimRootMotionKey.translationY");
static_assert(offsetof(::zen::AnimRootMotionKey, translationZ) == 8, "product layout drift: AnimRootMotionKey.translationZ");
static_assert(offsetof(::zen::AnimRootMotionKey, rotationX) == 12, "product layout drift: AnimRootMotionKey.rotationX");
static_assert(offsetof(::zen::AnimRootMotionKey, rotationY) == 16, "product layout drift: AnimRootMotionKey.rotationY");
static_assert(offsetof(::zen::AnimRootMotionKey, rotationZ) == 20, "product layout drift: AnimRootMotionKey.rotationZ");
static_assert(offsetof(::zen::AnimRootMotionKey, rotationW) == 24, "product layout drift: AnimRootMotionKey.rotationW");

static_assert(sizeof(::zen::AnimClipMarker) == 16, "product layout drift: AnimClipMarker");
static_assert(alignof(::zen::AnimClipMarker) == 8, "product layout drift: AnimClipMarker");
static_assert(offsetof(::zen::AnimClipMarker, markerHash) == 0, "product layout drift: AnimClipMarker.markerHash");
static_assert(offsetof(::zen::AnimClipMarker, time) == 8, "product layout drift: AnimClipMarker.time");
static_assert(offsetof(::zen::AnimClipMarker, _reserved) == 12, "product layout drift: AnimClipMarker._reserved");

static_assert(sizeof(::zen::AnimClipProduct) == 56, "product layout drift: AnimClipProduct");
static_assert(alignof(::zen::AnimClipProduct) == 4, "product layout drift: AnimClipProduct");
static_assert(offsetof(::zen::AnimClipProduct, jointCount) == 0, "product layout drift: AnimClipProduct.jointCount");
static_assert(offsetof(::zen::AnimClipProduct, frameCount) == 4, "product layout drift: AnimClipProduct.frameCount");
static_assert(offsetof(::zen::AnimClipProduct, frameRate) == 8, "product layout drift: AnimClipProduct.frameRate");
static_assert(offsetof(::zen::AnimClipProduct, duration) == 12, "product layout drift: AnimClipProduct.duration");
static_assert(offsetof(::zen::AnimClipProduct, jointPathHashes) == 16, "product layout drift: AnimClipProduct.jointPathHashes");
static_assert(offsetof(::zen::AnimClipProduct, rootMotion) == 24, "product layout drift: AnimClipProduct.rootMotion");
static_assert(offsetof(::zen::AnimClipProduct, averageLinearVelocity) == 32, "product layout drift: AnimClipProduct.averageLinearVelocity");
static_assert(offsetof(::zen::AnimClipProduct, rotationChunk) == 36, "product layout drift: AnimClipProduct.rotationChunk");
static_assert(offsetof(::zen::AnimClipProduct, translationChunk) == 40, "product layout drift: AnimClipProduct.translationChunk");
static_assert(offsetof(::zen::AnimClipProduct, scaleChunk) == 44, "product layout drift: AnimClipProduct.scaleChunk");
static_assert(offsetof(::zen::AnimClipProduct, markers) == 48, "product layout drift: AnimClipProduct.markers");
