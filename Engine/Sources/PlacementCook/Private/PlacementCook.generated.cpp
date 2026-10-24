// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnPlacementCook/PlacementProduct.h>

static_assert(sizeof(::zen::PlacedInstanceProduct) == 16, "product layout drift: PlacedInstanceProduct");
static_assert(alignof(::zen::PlacedInstanceProduct) == 4, "product layout drift: PlacedInstanceProduct");
static_assert(offsetof(::zen::PlacedInstanceProduct, type) == 0, "product layout drift: PlacedInstanceProduct.type");
static_assert(offsetof(::zen::PlacedInstanceProduct, flags) == 1, "product layout drift: PlacedInstanceProduct.flags");
static_assert(offsetof(::zen::PlacedInstanceProduct, px) == 2, "product layout drift: PlacedInstanceProduct.px");
static_assert(offsetof(::zen::PlacedInstanceProduct, py) == 4, "product layout drift: PlacedInstanceProduct.py");
static_assert(offsetof(::zen::PlacedInstanceProduct, pz) == 6, "product layout drift: PlacedInstanceProduct.pz");
static_assert(offsetof(::zen::PlacedInstanceProduct, scaleHalf) == 8, "product layout drift: PlacedInstanceProduct.scaleHalf");
static_assert(offsetof(::zen::PlacedInstanceProduct, seed) == 10, "product layout drift: PlacedInstanceProduct.seed");
static_assert(offsetof(::zen::PlacedInstanceProduct, rotation) == 12, "product layout drift: PlacedInstanceProduct.rotation");

static_assert(sizeof(::zen::PlacedInstanceIdProduct) == 16, "product layout drift: PlacedInstanceIdProduct");
static_assert(alignof(::zen::PlacedInstanceIdProduct) == 8, "product layout drift: PlacedInstanceIdProduct");
static_assert(offsetof(::zen::PlacedInstanceIdProduct, candidateId) == 0, "product layout drift: PlacedInstanceIdProduct.candidateId");
static_assert(offsetof(::zen::PlacedInstanceIdProduct, parentIndex) == 8, "product layout drift: PlacedInstanceIdProduct.parentIndex");
static_assert(offsetof(::zen::PlacedInstanceIdProduct, layerIndex) == 12, "product layout drift: PlacedInstanceIdProduct.layerIndex");
static_assert(offsetof(::zen::PlacedInstanceIdProduct, viability) == 14, "product layout drift: PlacedInstanceIdProduct.viability");

static_assert(sizeof(::zen::PlacedInstanceExactProduct) == 32, "product layout drift: PlacedInstanceExactProduct");
static_assert(alignof(::zen::PlacedInstanceExactProduct) == 8, "product layout drift: PlacedInstanceExactProduct");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, parentId) == 0, "product layout drift: PlacedInstanceExactProduct.parentId");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, x) == 8, "product layout drift: PlacedInstanceExactProduct.x");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, y) == 12, "product layout drift: PlacedInstanceExactProduct.y");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, z) == 16, "product layout drift: PlacedInstanceExactProduct.z");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, scale) == 20, "product layout drift: PlacedInstanceExactProduct.scale");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, speciesIndex) == 24, "product layout drift: PlacedInstanceExactProduct.speciesIndex");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, depth) == 28, "product layout drift: PlacedInstanceExactProduct.depth");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, reserved0) == 29, "product layout drift: PlacedInstanceExactProduct.reserved0");
static_assert(offsetof(::zen::PlacedInstanceExactProduct, reserved1) == 30, "product layout drift: PlacedInstanceExactProduct.reserved1");

static_assert(sizeof(::zen::PlacementTypeRecord) == 32, "product layout drift: PlacementTypeRecord");
static_assert(alignof(::zen::PlacementTypeRecord) == 8, "product layout drift: PlacementTypeRecord");
static_assert(offsetof(::zen::PlacementTypeRecord, meshGuid) == 0, "product layout drift: PlacementTypeRecord.meshGuid");
static_assert(offsetof(::zen::PlacementTypeRecord, layerIndex) == 16, "product layout drift: PlacementTypeRecord.layerIndex");
static_assert(offsetof(::zen::PlacementTypeRecord, speciesIndex) == 20, "product layout drift: PlacementTypeRecord.speciesIndex");
static_assert(offsetof(::zen::PlacementTypeRecord, flags) == 24, "product layout drift: PlacementTypeRecord.flags");
static_assert(offsetof(::zen::PlacementTypeRecord, reserved) == 28, "product layout drift: PlacementTypeRecord.reserved");

static_assert(sizeof(::zen::PlacementSectorRecord) == 64, "product layout drift: PlacementSectorRecord");
static_assert(alignof(::zen::PlacementSectorRecord) == 4, "product layout drift: PlacementSectorRecord");
static_assert(offsetof(::zen::PlacementSectorRecord, sectorX) == 0, "product layout drift: PlacementSectorRecord.sectorX");
static_assert(offsetof(::zen::PlacementSectorRecord, sectorZ) == 4, "product layout drift: PlacementSectorRecord.sectorZ");
static_assert(offsetof(::zen::PlacementSectorRecord, instanceChunk) == 8, "product layout drift: PlacementSectorRecord.instanceChunk");
static_assert(offsetof(::zen::PlacementSectorRecord, idChunk) == 12, "product layout drift: PlacementSectorRecord.idChunk");
static_assert(offsetof(::zen::PlacementSectorRecord, instanceCount) == 16, "product layout drift: PlacementSectorRecord.instanceCount");
static_assert(offsetof(::zen::PlacementSectorRecord, minY) == 20, "product layout drift: PlacementSectorRecord.minY");
static_assert(offsetof(::zen::PlacementSectorRecord, rangeY) == 24, "product layout drift: PlacementSectorRecord.rangeY");
static_assert(offsetof(::zen::PlacementSectorRecord, boundsMinX) == 28, "product layout drift: PlacementSectorRecord.boundsMinX");
static_assert(offsetof(::zen::PlacementSectorRecord, boundsMinY) == 32, "product layout drift: PlacementSectorRecord.boundsMinY");
static_assert(offsetof(::zen::PlacementSectorRecord, boundsMinZ) == 36, "product layout drift: PlacementSectorRecord.boundsMinZ");
static_assert(offsetof(::zen::PlacementSectorRecord, boundsMaxX) == 40, "product layout drift: PlacementSectorRecord.boundsMaxX");
static_assert(offsetof(::zen::PlacementSectorRecord, boundsMaxY) == 44, "product layout drift: PlacementSectorRecord.boundsMaxY");
static_assert(offsetof(::zen::PlacementSectorRecord, boundsMaxZ) == 48, "product layout drift: PlacementSectorRecord.boundsMaxZ");
static_assert(offsetof(::zen::PlacementSectorRecord, inputHashLow) == 52, "product layout drift: PlacementSectorRecord.inputHashLow");
static_assert(offsetof(::zen::PlacementSectorRecord, inputHashHigh) == 56, "product layout drift: PlacementSectorRecord.inputHashHigh");
static_assert(offsetof(::zen::PlacementSectorRecord, exactChunk) == 60, "product layout drift: PlacementSectorRecord.exactChunk");

static_assert(sizeof(::zen::PlacementProduct) == 64, "product layout drift: PlacementProduct");
static_assert(alignof(::zen::PlacementProduct) == 8, "product layout drift: PlacementProduct");
static_assert(offsetof(::zen::PlacementProduct, originX) == 0, "product layout drift: PlacementProduct.originX");
static_assert(offsetof(::zen::PlacementProduct, originY) == 4, "product layout drift: PlacementProduct.originY");
static_assert(offsetof(::zen::PlacementProduct, originZ) == 8, "product layout drift: PlacementProduct.originZ");
static_assert(offsetof(::zen::PlacementProduct, sectorSize) == 12, "product layout drift: PlacementProduct.sectorSize");
static_assert(offsetof(::zen::PlacementProduct, sectorsX) == 16, "product layout drift: PlacementProduct.sectorsX");
static_assert(offsetof(::zen::PlacementProduct, sectorsZ) == 20, "product layout drift: PlacementProduct.sectorsZ");
static_assert(offsetof(::zen::PlacementProduct, types) == 24, "product layout drift: PlacementProduct.types");
static_assert(offsetof(::zen::PlacementProduct, sectors) == 32, "product layout drift: PlacementProduct.sectors");
static_assert(offsetof(::zen::PlacementProduct, terrainGuid) == 40, "product layout drift: PlacementProduct.terrainGuid");
static_assert(offsetof(::zen::PlacementProduct, seed) == 56, "product layout drift: PlacementProduct.seed");
static_assert(offsetof(::zen::PlacementProduct, layerCount) == 60, "product layout drift: PlacementProduct.layerCount");
