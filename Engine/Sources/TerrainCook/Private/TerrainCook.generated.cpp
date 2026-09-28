// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnTerrainCook/TerrainProduct.h>

static_assert(sizeof(::zen::TerrainNodeRecord) == 96, "product layout drift: TerrainNodeRecord");
static_assert(alignof(::zen::TerrainNodeRecord) == 4, "product layout drift: TerrainNodeRecord");
static_assert(offsetof(::zen::TerrainNodeRecord, lod) == 0, "product layout drift: TerrainNodeRecord.lod");
static_assert(offsetof(::zen::TerrainNodeRecord, gridX) == 4, "product layout drift: TerrainNodeRecord.gridX");
static_assert(offsetof(::zen::TerrainNodeRecord, gridZ) == 8, "product layout drift: TerrainNodeRecord.gridZ");
static_assert(offsetof(::zen::TerrainNodeRecord, minHeight) == 12, "product layout drift: TerrainNodeRecord.minHeight");
static_assert(offsetof(::zen::TerrainNodeRecord, maxHeight) == 16, "product layout drift: TerrainNodeRecord.maxHeight");
static_assert(offsetof(::zen::TerrainNodeRecord, heightChunk) == 20, "product layout drift: TerrainNodeRecord.heightChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, materialChunk) == 24, "product layout drift: TerrainNodeRecord.materialChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, childBase) == 28, "product layout drift: TerrainNodeRecord.childBase");
static_assert(offsetof(::zen::TerrainNodeRecord, slopeChunk) == 32, "product layout drift: TerrainNodeRecord.slopeChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, curvatureChunk) == 36, "product layout drift: TerrainNodeRecord.curvatureChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, flowChunk) == 40, "product layout drift: TerrainNodeRecord.flowChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, occlusionChunk) == 44, "product layout drift: TerrainNodeRecord.occlusionChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, distanceWaterChunk) == 48, "product layout drift: TerrainNodeRecord.distanceWaterChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, distanceRoadChunk) == 52, "product layout drift: TerrainNodeRecord.distanceRoadChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, distanceObjectChunk) == 56, "product layout drift: TerrainNodeRecord.distanceObjectChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, occupancyChunk) == 60, "product layout drift: TerrainNodeRecord.occupancyChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, paint0Chunk) == 64, "product layout drift: TerrainNodeRecord.paint0Chunk");
static_assert(offsetof(::zen::TerrainNodeRecord, paint1Chunk) == 68, "product layout drift: TerrainNodeRecord.paint1Chunk");
static_assert(offsetof(::zen::TerrainNodeRecord, paint2Chunk) == 72, "product layout drift: TerrainNodeRecord.paint2Chunk");
static_assert(offsetof(::zen::TerrainNodeRecord, paint3Chunk) == 76, "product layout drift: TerrainNodeRecord.paint3Chunk");
static_assert(offsetof(::zen::TerrainNodeRecord, biomeIdChunk) == 80, "product layout drift: TerrainNodeRecord.biomeIdChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, biomeWeightChunk) == 84, "product layout drift: TerrainNodeRecord.biomeWeightChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, reliefChunk) == 88, "product layout drift: TerrainNodeRecord.reliefChunk");
static_assert(offsetof(::zen::TerrainNodeRecord, sunExposureChunk) == 92, "product layout drift: TerrainNodeRecord.sunExposureChunk");

static_assert(sizeof(::zen::TerrainLayerRecord) == 80, "product layout drift: TerrainLayerRecord");
static_assert(alignof(::zen::TerrainLayerRecord) == 8, "product layout drift: TerrainLayerRecord");
static_assert(offsetof(::zen::TerrainLayerRecord, albedo) == 0, "product layout drift: TerrainLayerRecord.albedo");
static_assert(offsetof(::zen::TerrainLayerRecord, normal) == 16, "product layout drift: TerrainLayerRecord.normal");
static_assert(offsetof(::zen::TerrainLayerRecord, arm) == 32, "product layout drift: TerrainLayerRecord.arm");
static_assert(offsetof(::zen::TerrainLayerRecord, tilingMeters) == 48, "product layout drift: TerrainLayerRecord.tilingMeters");
static_assert(offsetof(::zen::TerrainLayerRecord, heightBlendSharpness) == 52, "product layout drift: TerrainLayerRecord.heightBlendSharpness");
static_assert(offsetof(::zen::TerrainLayerRecord, coverageSlopeStartDeg) == 56, "product layout drift: TerrainLayerRecord.coverageSlopeStartDeg");
static_assert(offsetof(::zen::TerrainLayerRecord, coverageSlopeEndDeg) == 60, "product layout drift: TerrainLayerRecord.coverageSlopeEndDeg");
static_assert(offsetof(::zen::TerrainLayerRecord, coverageHeightStart) == 64, "product layout drift: TerrainLayerRecord.coverageHeightStart");
static_assert(offsetof(::zen::TerrainLayerRecord, coverageHeightEnd) == 68, "product layout drift: TerrainLayerRecord.coverageHeightEnd");
static_assert(offsetof(::zen::TerrainLayerRecord, coverageStrength) == 72, "product layout drift: TerrainLayerRecord.coverageStrength");

static_assert(sizeof(::zen::TerrainProduct) == 64, "product layout drift: TerrainProduct");
static_assert(alignof(::zen::TerrainProduct) == 4, "product layout drift: TerrainProduct");
static_assert(offsetof(::zen::TerrainProduct, originX) == 0, "product layout drift: TerrainProduct.originX");
static_assert(offsetof(::zen::TerrainProduct, originY) == 4, "product layout drift: TerrainProduct.originY");
static_assert(offsetof(::zen::TerrainProduct, originZ) == 8, "product layout drift: TerrainProduct.originZ");
static_assert(offsetof(::zen::TerrainProduct, sampleSpacing) == 12, "product layout drift: TerrainProduct.sampleSpacing");
static_assert(offsetof(::zen::TerrainProduct, samplesPerNode) == 16, "product layout drift: TerrainProduct.samplesPerNode");
static_assert(offsetof(::zen::TerrainProduct, heightOffset) == 20, "product layout drift: TerrainProduct.heightOffset");
static_assert(offsetof(::zen::TerrainProduct, heightScale) == 24, "product layout drift: TerrainProduct.heightScale");
static_assert(offsetof(::zen::TerrainProduct, sectorsX) == 28, "product layout drift: TerrainProduct.sectorsX");
static_assert(offsetof(::zen::TerrainProduct, sectorsZ) == 32, "product layout drift: TerrainProduct.sectorsZ");
static_assert(offsetof(::zen::TerrainProduct, lodCount) == 36, "product layout drift: TerrainProduct.lodCount");
static_assert(offsetof(::zen::TerrainProduct, nodes) == 40, "product layout drift: TerrainProduct.nodes");
static_assert(offsetof(::zen::TerrainProduct, layers) == 48, "product layout drift: TerrainProduct.layers");
static_assert(offsetof(::zen::TerrainProduct, physicsChunk) == 56, "product layout drift: TerrainProduct.physicsChunk");
static_assert(offsetof(::zen::TerrainProduct, rootCount) == 60, "product layout drift: TerrainProduct.rootCount");
