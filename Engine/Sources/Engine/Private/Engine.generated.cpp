// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnEngine/Assets/Products/AnimBlendSpaceProduct.h>
#include <ZnEngine/Assets/Products/CurveProduct.h>
#include <ZnEngine/Assets/Products/EffectProduct.h>
#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnEngine/Assets/Products/InputMappingContextProduct.h>
#include <ZnEngine/Assets/Products/LevelProduct.h>
#include <ZnEngine/Assets/Products/MaterialParameterCollectionProduct.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Assets/Products/ProjectSettingsProduct.h>
#include <ZnEngine/Assets/Products/ScriptDataProduct.h>
#include <ZnEngine/Assets/Products/SequenceProduct.h>
#include <ZnEngine/Assets/Products/SubsurfaceProfileProduct.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>
#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Components/BiomeComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Components/FogVolumeComponent.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>
#include <ZnEngine/Components/FoliageScatterComponent.h>
#include <ZnEngine/Components/GroomComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Components/PlacedInstancesComponent.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/PostProcessVolume.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/SkyLightComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/TerrainPatchComponent.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Components/VolumetricCloudComponent.h>
#include <ZnEngine/Components/VolumetricFogComponent.h>
#include <ZnEngine/Components/WindComponent.h>
#include <ZnEngine/Curves/RuntimeCurve.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Spline/SplinePoint.h>
#include <ZnEngine/Subsystems/EngineSubsystem.h>
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h>
#include <ZnCore/Math/Vector3.h>
#include <type_traits>

static_assert(sizeof(::zen::Vector3f) == 12, "Vector3f は wire 公認型: レイアウト変更不可");
static_assert(alignof(::zen::Vector3f) == 4, "Vector3f は wire 公認型: レイアウト変更不可");
static_assert(std::is_trivially_copyable_v<::zen::Vector3f>, "Vector3f は wire 公認型: トリビアル必須");

static_assert(sizeof(::zen::AnimBlendSpaceSample) == 24, "product layout drift: AnimBlendSpaceSample");
static_assert(alignof(::zen::AnimBlendSpaceSample) == 8, "product layout drift: AnimBlendSpaceSample");
static_assert(offsetof(::zen::AnimBlendSpaceSample, clip) == 0, "product layout drift: AnimBlendSpaceSample.clip");
static_assert(offsetof(::zen::AnimBlendSpaceSample, position) == 16, "product layout drift: AnimBlendSpaceSample.position");
static_assert(offsetof(::zen::AnimBlendSpaceSample, rate) == 20, "product layout drift: AnimBlendSpaceSample.rate");

static_assert(sizeof(::zen::AnimBlendSpaceProduct) == 28, "product layout drift: AnimBlendSpaceProduct");
static_assert(alignof(::zen::AnimBlendSpaceProduct) == 4, "product layout drift: AnimBlendSpaceProduct");
static_assert(offsetof(::zen::AnimBlendSpaceProduct, dimensions) == 0, "product layout drift: AnimBlendSpaceProduct.dimensions");
static_assert(offsetof(::zen::AnimBlendSpaceProduct, parameterSmoothing) == 4, "product layout drift: AnimBlendSpaceProduct.parameterSmoothing");
static_assert(offsetof(::zen::AnimBlendSpaceProduct, flags) == 8, "product layout drift: AnimBlendSpaceProduct.flags");
static_assert(offsetof(::zen::AnimBlendSpaceProduct, rateScaleMin) == 12, "product layout drift: AnimBlendSpaceProduct.rateScaleMin");
static_assert(offsetof(::zen::AnimBlendSpaceProduct, rateScaleMax) == 16, "product layout drift: AnimBlendSpaceProduct.rateScaleMax");
static_assert(offsetof(::zen::AnimBlendSpaceProduct, samples) == 20, "product layout drift: AnimBlendSpaceProduct.samples");

static_assert(sizeof(::zen::CurveProductKey) == 32, "product layout drift: CurveProductKey");
static_assert(alignof(::zen::CurveProductKey) == 8, "product layout drift: CurveProductKey");
static_assert(offsetof(::zen::CurveProductKey, tick) == 0, "product layout drift: CurveProductKey.tick");
static_assert(offsetof(::zen::CurveProductKey, value) == 8, "product layout drift: CurveProductKey.value");
static_assert(offsetof(::zen::CurveProductKey, tanIn) == 12, "product layout drift: CurveProductKey.tanIn");
static_assert(offsetof(::zen::CurveProductKey, tanOut) == 16, "product layout drift: CurveProductKey.tanOut");
static_assert(offsetof(::zen::CurveProductKey, interp) == 20, "product layout drift: CurveProductKey.interp");
static_assert(offsetof(::zen::CurveProductKey, weightMode) == 21, "product layout drift: CurveProductKey.weightMode");
static_assert(offsetof(::zen::CurveProductKey, tanInWeight) == 24, "product layout drift: CurveProductKey.tanInWeight");
static_assert(offsetof(::zen::CurveProductKey, tanOutWeight) == 28, "product layout drift: CurveProductKey.tanOutWeight");

static_assert(sizeof(::zen::CurveProductChannel) == 12, "product layout drift: CurveProductChannel");
static_assert(alignof(::zen::CurveProductChannel) == 4, "product layout drift: CurveProductChannel");
static_assert(offsetof(::zen::CurveProductChannel, keyStart) == 0, "product layout drift: CurveProductChannel.keyStart");
static_assert(offsetof(::zen::CurveProductChannel, keyCount) == 4, "product layout drift: CurveProductChannel.keyCount");
static_assert(offsetof(::zen::CurveProductChannel, preExtrapolation) == 8, "product layout drift: CurveProductChannel.preExtrapolation");
static_assert(offsetof(::zen::CurveProductChannel, postExtrapolation) == 9, "product layout drift: CurveProductChannel.postExtrapolation");

static_assert(sizeof(::zen::CurveProduct) == 24, "product layout drift: CurveProduct");
static_assert(alignof(::zen::CurveProduct) == 4, "product layout drift: CurveProduct");
static_assert(offsetof(::zen::CurveProduct, rateNumerator) == 0, "product layout drift: CurveProduct.rateNumerator");
static_assert(offsetof(::zen::CurveProduct, rateDenominator) == 4, "product layout drift: CurveProduct.rateDenominator");
static_assert(offsetof(::zen::CurveProduct, channels) == 8, "product layout drift: CurveProduct.channels");
static_assert(offsetof(::zen::CurveProduct, keys) == 16, "product layout drift: CurveProduct.keys");

static_assert(sizeof(::zen::EffectProductPart) == 144, "product layout drift: EffectProductPart");
static_assert(alignof(::zen::EffectProductPart) == 8, "product layout drift: EffectProductPart");
static_assert(offsetof(::zen::EffectProductPart, id) == 0, "product layout drift: EffectProductPart.id");
static_assert(offsetof(::zen::EffectProductPart, capacity) == 16, "product layout drift: EffectProductPart.capacity");
static_assert(offsetof(::zen::EffectProductPart, particleBufferBytes) == 20, "product layout drift: EffectProductPart.particleBufferBytes");
static_assert(offsetof(::zen::EffectProductPart, displayBufferBytes) == 24, "product layout drift: EffectProductPart.displayBufferBytes");
static_assert(offsetof(::zen::EffectProductPart, listBufferBytes) == 28, "product layout drift: EffectProductPart.listBufferBytes");
static_assert(offsetof(::zen::EffectProductPart, paramOffset) == 32, "product layout drift: EffectProductPart.paramOffset");
static_assert(offsetof(::zen::EffectProductPart, paramSize) == 36, "product layout drift: EffectProductPart.paramSize");
static_assert(offsetof(::zen::EffectProductPart, updateChunk) == 40, "product layout drift: EffectProductPart.updateChunk");
static_assert(offsetof(::zen::EffectProductPart, initChunk) == 44, "product layout drift: EffectProductPart.initChunk");
static_assert(offsetof(::zen::EffectProductPart, evaluateChunk) == 48, "product layout drift: EffectProductPart.evaluateChunk");
static_assert(offsetof(::zen::EffectProductPart, displayPosition) == 52, "product layout drift: EffectProductPart.displayPosition");
static_assert(offsetof(::zen::EffectProductPart, displayColor) == 56, "product layout drift: EffectProductPart.displayColor");
static_assert(offsetof(::zen::EffectProductPart, displaySize) == 60, "product layout drift: EffectProductPart.displaySize");
static_assert(offsetof(::zen::EffectProductPart, displayRotation) == 64, "product layout drift: EffectProductPart.displayRotation");
static_assert(offsetof(::zen::EffectProductPart, displayVelocity) == 68, "product layout drift: EffectProductPart.displayVelocity");
static_assert(offsetof(::zen::EffectProductPart, displaySubUV) == 72, "product layout drift: EffectProductPart.displaySubUV");
static_assert(offsetof(::zen::EffectProductPart, seedSalt) == 76, "product layout drift: EffectProductPart.seedSalt");
static_assert(offsetof(::zen::EffectProductPart, inputBase) == 80, "product layout drift: EffectProductPart.inputBase");
static_assert(offsetof(::zen::EffectProductPart, placementAxisX) == 84, "product layout drift: EffectProductPart.placementAxisX");
static_assert(offsetof(::zen::EffectProductPart, placementAxisY) == 96, "product layout drift: EffectProductPart.placementAxisY");
static_assert(offsetof(::zen::EffectProductPart, placementAxisZ) == 108, "product layout drift: EffectProductPart.placementAxisZ");
static_assert(offsetof(::zen::EffectProductPart, placementPosition) == 120, "product layout drift: EffectProductPart.placementPosition");
static_assert(offsetof(::zen::EffectProductPart, storedUniqueId) == 132, "product layout drift: EffectProductPart.storedUniqueId");
static_assert(offsetof(::zen::EffectProductPart, storedRibbonId) == 136, "product layout drift: EffectProductPart.storedRibbonId");
static_assert(offsetof(::zen::EffectProductPart, displayLitColor) == 140, "product layout drift: EffectProductPart.displayLitColor");

static_assert(sizeof(::zen::EffectProductRenderer) == 88, "product layout drift: EffectProductRenderer");
static_assert(alignof(::zen::EffectProductRenderer) == 8, "product layout drift: EffectProductRenderer");
static_assert(offsetof(::zen::EffectProductRenderer, part) == 0, "product layout drift: EffectProductRenderer.part");
static_assert(offsetof(::zen::EffectProductRenderer, kind) == 4, "product layout drift: EffectProductRenderer.kind");
static_assert(offsetof(::zen::EffectProductRenderer, facing) == 8, "product layout drift: EffectProductRenderer.facing");
static_assert(offsetof(::zen::EffectProductRenderer, material) == 16, "product layout drift: EffectProductRenderer.material");
static_assert(offsetof(::zen::EffectProductRenderer, softFadeDistance) == 32, "product layout drift: EffectProductRenderer.softFadeDistance");
static_assert(offsetof(::zen::EffectProductRenderer, subUVColumns) == 36, "product layout drift: EffectProductRenderer.subUVColumns");
static_assert(offsetof(::zen::EffectProductRenderer, subUVRows) == 40, "product layout drift: EffectProductRenderer.subUVRows");
static_assert(offsetof(::zen::EffectProductRenderer, sizeScale) == 44, "product layout drift: EffectProductRenderer.sizeScale");
static_assert(offsetof(::zen::EffectProductRenderer, mesh) == 48, "product layout drift: EffectProductRenderer.mesh");
static_assert(offsetof(::zen::EffectProductRenderer, drawSlot) == 64, "product layout drift: EffectProductRenderer.drawSlot");
static_assert(offsetof(::zen::EffectProductRenderer, lit) == 68, "product layout drift: EffectProductRenderer.lit");
static_assert(offsetof(::zen::EffectProductRenderer, uvTiles) == 72, "product layout drift: EffectProductRenderer.uvTiles");
static_assert(offsetof(::zen::EffectProductRenderer, sortByDepth) == 76, "product layout drift: EffectProductRenderer.sortByDepth");
static_assert(offsetof(::zen::EffectProductRenderer, waterFoam) == 80, "product layout drift: EffectProductRenderer.waterFoam");

static_assert(sizeof(::zen::EffectProductInputCopy) == 8, "product layout drift: EffectProductInputCopy");
static_assert(alignof(::zen::EffectProductInputCopy) == 4, "product layout drift: EffectProductInputCopy");
static_assert(offsetof(::zen::EffectProductInputCopy, source) == 0, "product layout drift: EffectProductInputCopy.source");
static_assert(offsetof(::zen::EffectProductInputCopy, destination) == 4, "product layout drift: EffectProductInputCopy.destination");

static_assert(sizeof(::zen::EffectProductInput) == 28, "product layout drift: EffectProductInput");
static_assert(alignof(::zen::EffectProductInput) == 4, "product layout drift: EffectProductInput");
static_assert(offsetof(::zen::EffectProductInput, nameHash) == 0, "product layout drift: EffectProductInput.nameHash");
static_assert(offsetof(::zen::EffectProductInput, type) == 4, "product layout drift: EffectProductInput.type");
static_assert(offsetof(::zen::EffectProductInput, offset) == 8, "product layout drift: EffectProductInput.offset");
static_assert(offsetof(::zen::EffectProductInput, defaultX) == 12, "product layout drift: EffectProductInput.defaultX");
static_assert(offsetof(::zen::EffectProductInput, defaultY) == 16, "product layout drift: EffectProductInput.defaultY");
static_assert(offsetof(::zen::EffectProductInput, defaultZ) == 20, "product layout drift: EffectProductInput.defaultZ");
static_assert(offsetof(::zen::EffectProductInput, defaultW) == 24, "product layout drift: EffectProductInput.defaultW");

static_assert(sizeof(::zen::EffectProduct) == 88, "product layout drift: EffectProduct");
static_assert(alignof(::zen::EffectProduct) == 4, "product layout drift: EffectProduct");
static_assert(offsetof(::zen::EffectProduct, parts) == 0, "product layout drift: EffectProduct.parts");
static_assert(offsetof(::zen::EffectProduct, inputs) == 8, "product layout drift: EffectProduct.inputs");
static_assert(offsetof(::zen::EffectProduct, bytes) == 16, "product layout drift: EffectProduct.bytes");
static_assert(offsetof(::zen::EffectProduct, inputBlockBytes) == 24, "product layout drift: EffectProduct.inputBlockBytes");
static_assert(offsetof(::zen::EffectProduct, boundsMin) == 28, "product layout drift: EffectProduct.boundsMin");
static_assert(offsetof(::zen::EffectProduct, boundsMax) == 40, "product layout drift: EffectProduct.boundsMax");
static_assert(offsetof(::zen::EffectProduct, channelCount) == 52, "product layout drift: EffectProduct.channelCount");
static_assert(offsetof(::zen::EffectProduct, channelCapacity) == 56, "product layout drift: EffectProduct.channelCapacity");
static_assert(offsetof(::zen::EffectProduct, maxGeneration) == 60, "product layout drift: EffectProduct.maxGeneration");
static_assert(offsetof(::zen::EffectProduct, inputInitial) == 64, "product layout drift: EffectProduct.inputInitial");
static_assert(offsetof(::zen::EffectProduct, inputCopies) == 72, "product layout drift: EffectProduct.inputCopies");
static_assert(offsetof(::zen::EffectProduct, renderers) == 80, "product layout drift: EffectProduct.renderers");

static_assert(sizeof(::zen::GroomProductPoint) == 8, "product layout drift: GroomProductPoint");
static_assert(alignof(::zen::GroomProductPoint) == 2, "product layout drift: GroomProductPoint");
static_assert(offsetof(::zen::GroomProductPoint, x) == 0, "product layout drift: GroomProductPoint.x");
static_assert(offsetof(::zen::GroomProductPoint, y) == 2, "product layout drift: GroomProductPoint.y");
static_assert(offsetof(::zen::GroomProductPoint, z) == 4, "product layout drift: GroomProductPoint.z");
static_assert(offsetof(::zen::GroomProductPoint, radius) == 6, "product layout drift: GroomProductPoint.radius");
static_assert(offsetof(::zen::GroomProductPoint, u) == 7, "product layout drift: GroomProductPoint.u");

static_assert(sizeof(::zen::GroomProductStrand) == 40, "product layout drift: GroomProductStrand");
static_assert(alignof(::zen::GroomProductStrand) == 4, "product layout drift: GroomProductStrand");
static_assert(offsetof(::zen::GroomProductStrand, pointOffset0) == 0, "product layout drift: GroomProductStrand.pointOffset0");
static_assert(offsetof(::zen::GroomProductStrand, pointOffset1) == 4, "product layout drift: GroomProductStrand.pointOffset1");
static_assert(offsetof(::zen::GroomProductStrand, pointOffset2) == 8, "product layout drift: GroomProductStrand.pointOffset2");
static_assert(offsetof(::zen::GroomProductStrand, length) == 12, "product layout drift: GroomProductStrand.length");
static_assert(offsetof(::zen::GroomProductStrand, rootU) == 16, "product layout drift: GroomProductStrand.rootU");
static_assert(offsetof(::zen::GroomProductStrand, rootV) == 18, "product layout drift: GroomProductStrand.rootV");
static_assert(offsetof(::zen::GroomProductStrand, cluster) == 20, "product layout drift: GroomProductStrand.cluster");
static_assert(offsetof(::zen::GroomProductStrand, seed) == 22, "product layout drift: GroomProductStrand.seed");
static_assert(offsetof(::zen::GroomProductStrand, guide0) == 24, "product layout drift: GroomProductStrand.guide0");
static_assert(offsetof(::zen::GroomProductStrand, guide1) == 26, "product layout drift: GroomProductStrand.guide1");
static_assert(offsetof(::zen::GroomProductStrand, guide2) == 28, "product layout drift: GroomProductStrand.guide2");
static_assert(offsetof(::zen::GroomProductStrand, guideWeight0) == 30, "product layout drift: GroomProductStrand.guideWeight0");
static_assert(offsetof(::zen::GroomProductStrand, guideWeight1) == 31, "product layout drift: GroomProductStrand.guideWeight1");
static_assert(offsetof(::zen::GroomProductStrand, guideWeight2) == 32, "product layout drift: GroomProductStrand.guideWeight2");
static_assert(offsetof(::zen::GroomProductStrand, pointCount0) == 33, "product layout drift: GroomProductStrand.pointCount0");
static_assert(offsetof(::zen::GroomProductStrand, pointCount1) == 34, "product layout drift: GroomProductStrand.pointCount1");
static_assert(offsetof(::zen::GroomProductStrand, pointCount2) == 35, "product layout drift: GroomProductStrand.pointCount2");
static_assert(offsetof(::zen::GroomProductStrand, group) == 36, "product layout drift: GroomProductStrand.group");
static_assert(offsetof(::zen::GroomProductStrand, reserved0) == 37, "product layout drift: GroomProductStrand.reserved0");
static_assert(offsetof(::zen::GroomProductStrand, reserved1) == 38, "product layout drift: GroomProductStrand.reserved1");
static_assert(offsetof(::zen::GroomProductStrand, reserved2) == 39, "product layout drift: GroomProductStrand.reserved2");

static_assert(sizeof(::zen::GroomProductCluster) == 48, "product layout drift: GroomProductCluster");
static_assert(alignof(::zen::GroomProductCluster) == 4, "product layout drift: GroomProductCluster");
static_assert(offsetof(::zen::GroomProductCluster, boundsMinX) == 0, "product layout drift: GroomProductCluster.boundsMinX");
static_assert(offsetof(::zen::GroomProductCluster, boundsMinY) == 4, "product layout drift: GroomProductCluster.boundsMinY");
static_assert(offsetof(::zen::GroomProductCluster, boundsMinZ) == 8, "product layout drift: GroomProductCluster.boundsMinZ");
static_assert(offsetof(::zen::GroomProductCluster, boundsMaxX) == 12, "product layout drift: GroomProductCluster.boundsMaxX");
static_assert(offsetof(::zen::GroomProductCluster, boundsMaxY) == 16, "product layout drift: GroomProductCluster.boundsMaxY");
static_assert(offsetof(::zen::GroomProductCluster, boundsMaxZ) == 20, "product layout drift: GroomProductCluster.boundsMaxZ");
static_assert(offsetof(::zen::GroomProductCluster, rootCenterX) == 24, "product layout drift: GroomProductCluster.rootCenterX");
static_assert(offsetof(::zen::GroomProductCluster, rootCenterY) == 28, "product layout drift: GroomProductCluster.rootCenterY");
static_assert(offsetof(::zen::GroomProductCluster, rootCenterZ) == 32, "product layout drift: GroomProductCluster.rootCenterZ");
static_assert(offsetof(::zen::GroomProductCluster, maxLength) == 36, "product layout drift: GroomProductCluster.maxLength");
static_assert(offsetof(::zen::GroomProductCluster, firstStrand) == 40, "product layout drift: GroomProductCluster.firstStrand");
static_assert(offsetof(::zen::GroomProductCluster, strandCount) == 44, "product layout drift: GroomProductCluster.strandCount");

static_assert(sizeof(::zen::GroomProduct) == 76, "product layout drift: GroomProduct");
static_assert(alignof(::zen::GroomProduct) == 4, "product layout drift: GroomProduct");
static_assert(offsetof(::zen::GroomProduct, points0) == 0, "product layout drift: GroomProduct.points0");
static_assert(offsetof(::zen::GroomProduct, points1) == 8, "product layout drift: GroomProduct.points1");
static_assert(offsetof(::zen::GroomProduct, points2) == 16, "product layout drift: GroomProduct.points2");
static_assert(offsetof(::zen::GroomProduct, strands) == 24, "product layout drift: GroomProduct.strands");
static_assert(offsetof(::zen::GroomProduct, clusters) == 32, "product layout drift: GroomProduct.clusters");
static_assert(offsetof(::zen::GroomProduct, guides) == 40, "product layout drift: GroomProduct.guides");
static_assert(offsetof(::zen::GroomProduct, maxRadius) == 48, "product layout drift: GroomProduct.maxRadius");
static_assert(offsetof(::zen::GroomProduct, boundsMinX) == 52, "product layout drift: GroomProduct.boundsMinX");
static_assert(offsetof(::zen::GroomProduct, boundsMinY) == 56, "product layout drift: GroomProduct.boundsMinY");
static_assert(offsetof(::zen::GroomProduct, boundsMinZ) == 60, "product layout drift: GroomProduct.boundsMinZ");
static_assert(offsetof(::zen::GroomProduct, boundsMaxX) == 64, "product layout drift: GroomProduct.boundsMaxX");
static_assert(offsetof(::zen::GroomProduct, boundsMaxY) == 68, "product layout drift: GroomProduct.boundsMaxY");
static_assert(offsetof(::zen::GroomProduct, boundsMaxZ) == 72, "product layout drift: GroomProduct.boundsMaxZ");

static_assert(sizeof(::zen::InputProductAction) == 32, "product layout drift: InputProductAction");
static_assert(alignof(::zen::InputProductAction) == 8, "product layout drift: InputProductAction");
static_assert(offsetof(::zen::InputProductAction, id) == 0, "product layout drift: InputProductAction.id");
static_assert(offsetof(::zen::InputProductAction, name) == 16, "product layout drift: InputProductAction.name");
static_assert(offsetof(::zen::InputProductAction, valueType) == 24, "product layout drift: InputProductAction.valueType");

static_assert(sizeof(::zen::InputProductModifier) == 12, "product layout drift: InputProductModifier");
static_assert(alignof(::zen::InputProductModifier) == 4, "product layout drift: InputProductModifier");
static_assert(offsetof(::zen::InputProductModifier, kind) == 0, "product layout drift: InputProductModifier.kind");
static_assert(offsetof(::zen::InputProductModifier, parameter0) == 4, "product layout drift: InputProductModifier.parameter0");
static_assert(offsetof(::zen::InputProductModifier, parameter1) == 8, "product layout drift: InputProductModifier.parameter1");

static_assert(sizeof(::zen::InputProductTrigger) == 12, "product layout drift: InputProductTrigger");
static_assert(alignof(::zen::InputProductTrigger) == 4, "product layout drift: InputProductTrigger");
static_assert(offsetof(::zen::InputProductTrigger, kind) == 0, "product layout drift: InputProductTrigger.kind");
static_assert(offsetof(::zen::InputProductTrigger, actuationThreshold) == 4, "product layout drift: InputProductTrigger.actuationThreshold");
static_assert(offsetof(::zen::InputProductTrigger, durationSeconds) == 8, "product layout drift: InputProductTrigger.durationSeconds");

static_assert(sizeof(::zen::InputProductBinding) == 44, "product layout drift: InputProductBinding");
static_assert(alignof(::zen::InputProductBinding) == 4, "product layout drift: InputProductBinding");
static_assert(offsetof(::zen::InputProductBinding, action) == 0, "product layout drift: InputProductBinding.action");
static_assert(offsetof(::zen::InputProductBinding, control) == 4, "product layout drift: InputProductBinding.control");
static_assert(offsetof(::zen::InputProductBinding, scaleX) == 12, "product layout drift: InputProductBinding.scaleX");
static_assert(offsetof(::zen::InputProductBinding, scaleY) == 16, "product layout drift: InputProductBinding.scaleY");
static_assert(offsetof(::zen::InputProductBinding, scaleZ) == 20, "product layout drift: InputProductBinding.scaleZ");
static_assert(offsetof(::zen::InputProductBinding, modifierStart) == 24, "product layout drift: InputProductBinding.modifierStart");
static_assert(offsetof(::zen::InputProductBinding, modifierCount) == 28, "product layout drift: InputProductBinding.modifierCount");
static_assert(offsetof(::zen::InputProductBinding, triggerStart) == 32, "product layout drift: InputProductBinding.triggerStart");
static_assert(offsetof(::zen::InputProductBinding, triggerCount) == 36, "product layout drift: InputProductBinding.triggerCount");
static_assert(offsetof(::zen::InputProductBinding, consume) == 40, "product layout drift: InputProductBinding.consume");

static_assert(sizeof(::zen::InputMappingContextProduct) == 44, "product layout drift: InputMappingContextProduct");
static_assert(alignof(::zen::InputMappingContextProduct) == 4, "product layout drift: InputMappingContextProduct");
static_assert(offsetof(::zen::InputMappingContextProduct, name) == 0, "product layout drift: InputMappingContextProduct.name");
static_assert(offsetof(::zen::InputMappingContextProduct, priority) == 8, "product layout drift: InputMappingContextProduct.priority");
static_assert(offsetof(::zen::InputMappingContextProduct, actions) == 12, "product layout drift: InputMappingContextProduct.actions");
static_assert(offsetof(::zen::InputMappingContextProduct, bindings) == 20, "product layout drift: InputMappingContextProduct.bindings");
static_assert(offsetof(::zen::InputMappingContextProduct, modifiers) == 28, "product layout drift: InputMappingContextProduct.modifiers");
static_assert(offsetof(::zen::InputMappingContextProduct, triggers) == 36, "product layout drift: InputMappingContextProduct.triggers");

static_assert(sizeof(::zen::LevelProduct) == 40, "product layout drift: LevelProduct");
static_assert(alignof(::zen::LevelProduct) == 8, "product layout drift: LevelProduct");
static_assert(offsetof(::zen::LevelProduct, entities) == 0, "product layout drift: LevelProduct.entities");
static_assert(offsetof(::zen::LevelProduct, defaultExperience) == 8, "product layout drift: LevelProduct.defaultExperience");
static_assert(offsetof(::zen::LevelProduct, defaultExperienceChoice) == 24, "product layout drift: LevelProduct.defaultExperienceChoice");
static_assert(offsetof(::zen::LevelProduct, partition) == 28, "product layout drift: LevelProduct.partition");

static_assert(sizeof(::zen::MaterialParameterCollectionEntry) == 32, "product layout drift: MaterialParameterCollectionEntry");
static_assert(alignof(::zen::MaterialParameterCollectionEntry) == 8, "product layout drift: MaterialParameterCollectionEntry");
static_assert(offsetof(::zen::MaterialParameterCollectionEntry, parameterId) == 0, "product layout drift: MaterialParameterCollectionEntry.parameterId");
static_assert(offsetof(::zen::MaterialParameterCollectionEntry, name) == 16, "product layout drift: MaterialParameterCollectionEntry.name");
static_assert(offsetof(::zen::MaterialParameterCollectionEntry, registerIndex) == 24, "product layout drift: MaterialParameterCollectionEntry.registerIndex");
static_assert(offsetof(::zen::MaterialParameterCollectionEntry, componentCount) == 28, "product layout drift: MaterialParameterCollectionEntry.componentCount");

static_assert(sizeof(::zen::MaterialParameterCollectionProduct) == 16, "product layout drift: MaterialParameterCollectionProduct");
static_assert(alignof(::zen::MaterialParameterCollectionProduct) == 4, "product layout drift: MaterialParameterCollectionProduct");
static_assert(offsetof(::zen::MaterialParameterCollectionProduct, parameters) == 0, "product layout drift: MaterialParameterCollectionProduct.parameters");
static_assert(offsetof(::zen::MaterialParameterCollectionProduct, defaults) == 8, "product layout drift: MaterialParameterCollectionProduct.defaults");

static_assert(sizeof(::zen::MaterialProductParameter) == 32, "product layout drift: MaterialProductParameter");
static_assert(alignof(::zen::MaterialProductParameter) == 8, "product layout drift: MaterialProductParameter");
static_assert(offsetof(::zen::MaterialProductParameter, parameterId) == 0, "product layout drift: MaterialProductParameter.parameterId");
static_assert(offsetof(::zen::MaterialProductParameter, name) == 16, "product layout drift: MaterialProductParameter.name");
static_assert(offsetof(::zen::MaterialProductParameter, offsetInBlock) == 24, "product layout drift: MaterialProductParameter.offsetInBlock");
static_assert(offsetof(::zen::MaterialProductParameter, componentCount) == 28, "product layout drift: MaterialProductParameter.componentCount");

static_assert(sizeof(::zen::MaterialProductTexture) == 64, "product layout drift: MaterialProductTexture");
static_assert(alignof(::zen::MaterialProductTexture) == 8, "product layout drift: MaterialProductTexture");
static_assert(offsetof(::zen::MaterialProductTexture, offsetInBlock) == 0, "product layout drift: MaterialProductTexture.offsetInBlock");
static_assert(offsetof(::zen::MaterialProductTexture, texture) == 8, "product layout drift: MaterialProductTexture.texture");
static_assert(offsetof(::zen::MaterialProductTexture, parameterId) == 24, "product layout drift: MaterialProductTexture.parameterId");
static_assert(offsetof(::zen::MaterialProductTexture, name) == 40, "product layout drift: MaterialProductTexture.name");
static_assert(offsetof(::zen::MaterialProductTexture, addressOverride) == 48, "product layout drift: MaterialProductTexture.addressOverride");
static_assert(offsetof(::zen::MaterialProductTexture, kind) == 49, "product layout drift: MaterialProductTexture.kind");
static_assert(offsetof(::zen::MaterialProductTexture, addressOverrideV) == 50, "product layout drift: MaterialProductTexture.addressOverrideV");
static_assert(offsetof(::zen::MaterialProductTexture, filterOverride) == 51, "product layout drift: MaterialProductTexture.filterOverride");
static_assert(offsetof(::zen::MaterialProductTexture, dimension) == 52, "product layout drift: MaterialProductTexture.dimension");
static_assert(offsetof(::zen::MaterialProductTexture, uvSetMask) == 53, "product layout drift: MaterialProductTexture.uvSetMask");
static_assert(offsetof(::zen::MaterialProductTexture, uvScale) == 56, "product layout drift: MaterialProductTexture.uvScale");
static_assert(offsetof(::zen::MaterialProductTexture, uvScaleParamOffset) == 60, "product layout drift: MaterialProductTexture.uvScaleParamOffset");

static_assert(sizeof(::zen::MaterialProductCollectionRef) == 32, "product layout drift: MaterialProductCollectionRef");
static_assert(alignof(::zen::MaterialProductCollectionRef) == 8, "product layout drift: MaterialProductCollectionRef");
static_assert(offsetof(::zen::MaterialProductCollectionRef, offsetInBlock) == 0, "product layout drift: MaterialProductCollectionRef.offsetInBlock");
static_assert(offsetof(::zen::MaterialProductCollectionRef, collection) == 8, "product layout drift: MaterialProductCollectionRef.collection");
static_assert(offsetof(::zen::MaterialProductCollectionRef, parameterName) == 24, "product layout drift: MaterialProductCollectionRef.parameterName");

static_assert(sizeof(::zen::MaterialProductRtSource) == 48, "product layout drift: MaterialProductRtSource");
static_assert(alignof(::zen::MaterialProductRtSource) == 8, "product layout drift: MaterialProductRtSource");
static_assert(offsetof(::zen::MaterialProductRtSource, status) == 0, "product layout drift: MaterialProductRtSource.status");
static_assert(offsetof(::zen::MaterialProductRtSource, textureIndex) == 1, "product layout drift: MaterialProductRtSource.textureIndex");
static_assert(offsetof(::zen::MaterialProductRtSource, textureChannel) == 2, "product layout drift: MaterialProductRtSource.textureChannel");
static_assert(offsetof(::zen::MaterialProductRtSource, uvSet) == 3, "product layout drift: MaterialProductRtSource.uvSet");
static_assert(offsetof(::zen::MaterialProductRtSource, factorParameterId) == 8, "product layout drift: MaterialProductRtSource.factorParameterId");
static_assert(offsetof(::zen::MaterialProductRtSource, factorComponent) == 24, "product layout drift: MaterialProductRtSource.factorComponent");
static_assert(offsetof(::zen::MaterialProductRtSource, factorComponentCount) == 25, "product layout drift: MaterialProductRtSource.factorComponentCount");
static_assert(offsetof(::zen::MaterialProductRtSource, constantScale) == 28, "product layout drift: MaterialProductRtSource.constantScale");
static_assert(offsetof(::zen::MaterialProductRtSource, vertexColor) == 40, "product layout drift: MaterialProductRtSource.vertexColor");

static_assert(sizeof(::zen::MaterialProductValueOverride) == 40, "product layout drift: MaterialProductValueOverride");
static_assert(alignof(::zen::MaterialProductValueOverride) == 8, "product layout drift: MaterialProductValueOverride");
static_assert(offsetof(::zen::MaterialProductValueOverride, parameterId) == 0, "product layout drift: MaterialProductValueOverride.parameterId");
static_assert(offsetof(::zen::MaterialProductValueOverride, componentCount) == 16, "product layout drift: MaterialProductValueOverride.componentCount");
static_assert(offsetof(::zen::MaterialProductValueOverride, x) == 20, "product layout drift: MaterialProductValueOverride.x");
static_assert(offsetof(::zen::MaterialProductValueOverride, y) == 24, "product layout drift: MaterialProductValueOverride.y");
static_assert(offsetof(::zen::MaterialProductValueOverride, z) == 28, "product layout drift: MaterialProductValueOverride.z");
static_assert(offsetof(::zen::MaterialProductValueOverride, w) == 32, "product layout drift: MaterialProductValueOverride.w");

static_assert(sizeof(::zen::MaterialProductTextureOverride) == 32, "product layout drift: MaterialProductTextureOverride");
static_assert(alignof(::zen::MaterialProductTextureOverride) == 8, "product layout drift: MaterialProductTextureOverride");
static_assert(offsetof(::zen::MaterialProductTextureOverride, parameterId) == 0, "product layout drift: MaterialProductTextureOverride.parameterId");
static_assert(offsetof(::zen::MaterialProductTextureOverride, texture) == 16, "product layout drift: MaterialProductTextureOverride.texture");

static_assert(sizeof(::zen::MaterialProduct) == 152, "product layout drift: MaterialProduct");
static_assert(alignof(::zen::MaterialProduct) == 8, "product layout drift: MaterialProduct");
static_assert(offsetof(::zen::MaterialProduct, sourceHash) == 0, "product layout drift: MaterialProduct.sourceHash");
static_assert(offsetof(::zen::MaterialProduct, paramBlockChunk) == 8, "product layout drift: MaterialProduct.paramBlockChunk");
static_assert(offsetof(::zen::MaterialProduct, pixelShaderChunk) == 12, "product layout drift: MaterialProduct.pixelShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, resolveShaderChunk) == 16, "product layout drift: MaterialProduct.resolveShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, textures) == 20, "product layout drift: MaterialProduct.textures");
static_assert(offsetof(::zen::MaterialProduct, parameters) == 28, "product layout drift: MaterialProduct.parameters");
static_assert(offsetof(::zen::MaterialProduct, blendMode) == 36, "product layout drift: MaterialProduct.blendMode");
static_assert(offsetof(::zen::MaterialProduct, opacityMaskClipValue) == 40, "product layout drift: MaterialProduct.opacityMaskClipValue");
static_assert(offsetof(::zen::MaterialProduct, shadowShaderChunk) == 44, "product layout drift: MaterialProduct.shadowShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, shadowDistanceShaderChunk) == 48, "product layout drift: MaterialProduct.shadowDistanceShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, visBufferMaskShaderChunk) == 52, "product layout drift: MaterialProduct.visBufferMaskShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, vertexShaderChunk) == 56, "product layout drift: MaterialProduct.vertexShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, forwardShaderChunk) == 60, "product layout drift: MaterialProduct.forwardShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, flags) == 64, "product layout drift: MaterialProduct.flags");
static_assert(offsetof(::zen::MaterialProduct, particleShaderChunk) == 68, "product layout drift: MaterialProduct.particleShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, collections) == 72, "product layout drift: MaterialProduct.collections");
static_assert(offsetof(::zen::MaterialProduct, rtSources) == 80, "product layout drift: MaterialProduct.rtSources");
static_assert(offsetof(::zen::MaterialProduct, instanceRoot) == 88, "product layout drift: MaterialProduct.instanceRoot");
static_assert(offsetof(::zen::MaterialProduct, valueOverrides) == 104, "product layout drift: MaterialProduct.valueOverrides");
static_assert(offsetof(::zen::MaterialProduct, textureOverrides) == 112, "product layout drift: MaterialProduct.textureOverrides");
static_assert(offsetof(::zen::MaterialProduct, subsurfaceProfile) == 120, "product layout drift: MaterialProduct.subsurfaceProfile");
static_assert(offsetof(::zen::MaterialProduct, subsurfaceProfileOffsetPlusOne) == 136, "product layout drift: MaterialProduct.subsurfaceProfileOffsetPlusOne");
static_assert(offsetof(::zen::MaterialProduct, surfaceBakeShaderChunk) == 140, "product layout drift: MaterialProduct.surfaceBakeShaderChunk");
static_assert(offsetof(::zen::MaterialProduct, surfaceContextReads) == 144, "product layout drift: MaterialProduct.surfaceContextReads");

static_assert(sizeof(::zen::PrefabProduct) == 8, "product layout drift: PrefabProduct");
static_assert(alignof(::zen::PrefabProduct) == 4, "product layout drift: PrefabProduct");
static_assert(offsetof(::zen::PrefabProduct, entities) == 0, "product layout drift: PrefabProduct.entities");

static_assert(sizeof(::zen::ProjectSettingsCollisionChannel) == 12, "product layout drift: ProjectSettingsCollisionChannel");
static_assert(alignof(::zen::ProjectSettingsCollisionChannel) == 4, "product layout drift: ProjectSettingsCollisionChannel");
static_assert(offsetof(::zen::ProjectSettingsCollisionChannel, name) == 0, "product layout drift: ProjectSettingsCollisionChannel.name");
static_assert(offsetof(::zen::ProjectSettingsCollisionChannel, bit) == 8, "product layout drift: ProjectSettingsCollisionChannel.bit");
static_assert(offsetof(::zen::ProjectSettingsCollisionChannel, defaultResponse) == 9, "product layout drift: ProjectSettingsCollisionChannel.defaultResponse");

static_assert(sizeof(::zen::ProjectSettingsCollisionPreset) == 24, "product layout drift: ProjectSettingsCollisionPreset");
static_assert(alignof(::zen::ProjectSettingsCollisionPreset) == 8, "product layout drift: ProjectSettingsCollisionPreset");
static_assert(offsetof(::zen::ProjectSettingsCollisionPreset, name) == 0, "product layout drift: ProjectSettingsCollisionPreset.name");
static_assert(offsetof(::zen::ProjectSettingsCollisionPreset, responses) == 8, "product layout drift: ProjectSettingsCollisionPreset.responses");
static_assert(offsetof(::zen::ProjectSettingsCollisionPreset, objectChannel) == 16, "product layout drift: ProjectSettingsCollisionPreset.objectChannel");

static_assert(sizeof(::zen::ProjectSettingsProduct) == 40, "product layout drift: ProjectSettingsProduct");
static_assert(alignof(::zen::ProjectSettingsProduct) == 8, "product layout drift: ProjectSettingsProduct");
static_assert(offsetof(::zen::ProjectSettingsProduct, defaultExperience) == 0, "product layout drift: ProjectSettingsProduct.defaultExperience");
static_assert(offsetof(::zen::ProjectSettingsProduct, defaultGameRules) == 16, "product layout drift: ProjectSettingsProduct.defaultGameRules");
static_assert(offsetof(::zen::ProjectSettingsProduct, collisionChannels) == 24, "product layout drift: ProjectSettingsProduct.collisionChannels");
static_assert(offsetof(::zen::ProjectSettingsProduct, collisionPresets) == 32, "product layout drift: ProjectSettingsProduct.collisionPresets");

static_assert(sizeof(::zen::ScriptDataProduct) == 16, "product layout drift: ScriptDataProduct");
static_assert(alignof(::zen::ScriptDataProduct) == 4, "product layout drift: ScriptDataProduct");
static_assert(offsetof(::zen::ScriptDataProduct, typeName) == 0, "product layout drift: ScriptDataProduct.typeName");
static_assert(offsetof(::zen::ScriptDataProduct, values) == 8, "product layout drift: ScriptDataProduct.values");

static_assert(sizeof(::zen::SequenceProductBinding) == 48, "product layout drift: SequenceProductBinding");
static_assert(alignof(::zen::SequenceProductBinding) == 8, "product layout drift: SequenceProductBinding");
static_assert(offsetof(::zen::SequenceProductBinding, bindingGuid) == 0, "product layout drift: SequenceProductBinding.bindingGuid");
static_assert(offsetof(::zen::SequenceProductBinding, prefab) == 16, "product layout drift: SequenceProductBinding.prefab");
static_assert(offsetof(::zen::SequenceProductBinding, name) == 32, "product layout drift: SequenceProductBinding.name");
static_assert(offsetof(::zen::SequenceProductBinding, kind) == 40, "product layout drift: SequenceProductBinding.kind");

static_assert(sizeof(::zen::SequenceProductKey) == 24, "product layout drift: SequenceProductKey");
static_assert(alignof(::zen::SequenceProductKey) == 8, "product layout drift: SequenceProductKey");
static_assert(offsetof(::zen::SequenceProductKey, tick) == 0, "product layout drift: SequenceProductKey.tick");
static_assert(offsetof(::zen::SequenceProductKey, value) == 8, "product layout drift: SequenceProductKey.value");
static_assert(offsetof(::zen::SequenceProductKey, tanIn) == 12, "product layout drift: SequenceProductKey.tanIn");
static_assert(offsetof(::zen::SequenceProductKey, tanOut) == 16, "product layout drift: SequenceProductKey.tanOut");
static_assert(offsetof(::zen::SequenceProductKey, interp) == 20, "product layout drift: SequenceProductKey.interp");

static_assert(sizeof(::zen::SequenceProductCurve) == 12, "product layout drift: SequenceProductCurve");
static_assert(alignof(::zen::SequenceProductCurve) == 4, "product layout drift: SequenceProductCurve");
static_assert(offsetof(::zen::SequenceProductCurve, keyStart) == 0, "product layout drift: SequenceProductCurve.keyStart");
static_assert(offsetof(::zen::SequenceProductCurve, keyCount) == 4, "product layout drift: SequenceProductCurve.keyCount");
static_assert(offsetof(::zen::SequenceProductCurve, preExtrapolation) == 8, "product layout drift: SequenceProductCurve.preExtrapolation");
static_assert(offsetof(::zen::SequenceProductCurve, postExtrapolation) == 9, "product layout drift: SequenceProductCurve.postExtrapolation");

static_assert(sizeof(::zen::SequenceProductCameraCut) == 24, "product layout drift: SequenceProductCameraCut");
static_assert(alignof(::zen::SequenceProductCameraCut) == 8, "product layout drift: SequenceProductCameraCut");
static_assert(offsetof(::zen::SequenceProductCameraCut, start) == 0, "product layout drift: SequenceProductCameraCut.start");
static_assert(offsetof(::zen::SequenceProductCameraCut, end) == 8, "product layout drift: SequenceProductCameraCut.end");
static_assert(offsetof(::zen::SequenceProductCameraCut, slot) == 16, "product layout drift: SequenceProductCameraCut.slot");

static_assert(sizeof(::zen::SequenceProductTransformTrack) == 8, "product layout drift: SequenceProductTransformTrack");
static_assert(alignof(::zen::SequenceProductTransformTrack) == 4, "product layout drift: SequenceProductTransformTrack");
static_assert(offsetof(::zen::SequenceProductTransformTrack, slot) == 0, "product layout drift: SequenceProductTransformTrack.slot");
static_assert(offsetof(::zen::SequenceProductTransformTrack, curveStart) == 4, "product layout drift: SequenceProductTransformTrack.curveStart");

static_assert(sizeof(::zen::SequenceProductPropertyTrack) == 32, "product layout drift: SequenceProductPropertyTrack");
static_assert(alignof(::zen::SequenceProductPropertyTrack) == 4, "product layout drift: SequenceProductPropertyTrack");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, slot) == 0, "product layout drift: SequenceProductPropertyTrack.slot");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, componentTypeId) == 4, "product layout drift: SequenceProductPropertyTrack.componentTypeId");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, fieldId) == 8, "product layout drift: SequenceProductPropertyTrack.fieldId");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, valueKind) == 12, "product layout drift: SequenceProductPropertyTrack.valueKind");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, curveStart) == 16, "product layout drift: SequenceProductPropertyTrack.curveStart");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, curveCount) == 20, "product layout drift: SequenceProductPropertyTrack.curveCount");
static_assert(offsetof(::zen::SequenceProductPropertyTrack, path) == 24, "product layout drift: SequenceProductPropertyTrack.path");

static_assert(sizeof(::zen::SequenceProductAnimClipSection) == 48, "product layout drift: SequenceProductAnimClipSection");
static_assert(alignof(::zen::SequenceProductAnimClipSection) == 8, "product layout drift: SequenceProductAnimClipSection");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, start) == 0, "product layout drift: SequenceProductAnimClipSection.start");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, end) == 8, "product layout drift: SequenceProductAnimClipSection.end");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, clip) == 16, "product layout drift: SequenceProductAnimClipSection.clip");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, clipStartTick) == 32, "product layout drift: SequenceProductAnimClipSection.clipStartTick");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, rate) == 40, "product layout drift: SequenceProductAnimClipSection.rate");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, slot) == 44, "product layout drift: SequenceProductAnimClipSection.slot");
static_assert(offsetof(::zen::SequenceProductAnimClipSection, loop) == 46, "product layout drift: SequenceProductAnimClipSection.loop");

static_assert(sizeof(::zen::SequenceProductEvent) == 24, "product layout drift: SequenceProductEvent");
static_assert(alignof(::zen::SequenceProductEvent) == 8, "product layout drift: SequenceProductEvent");
static_assert(offsetof(::zen::SequenceProductEvent, tick) == 0, "product layout drift: SequenceProductEvent.tick");
static_assert(offsetof(::zen::SequenceProductEvent, nameHash) == 8, "product layout drift: SequenceProductEvent.nameHash");
static_assert(offsetof(::zen::SequenceProductEvent, name) == 12, "product layout drift: SequenceProductEvent.name");
static_assert(offsetof(::zen::SequenceProductEvent, slot) == 20, "product layout drift: SequenceProductEvent.slot");

static_assert(sizeof(::zen::SequenceProductVisibilitySection) == 24, "product layout drift: SequenceProductVisibilitySection");
static_assert(alignof(::zen::SequenceProductVisibilitySection) == 8, "product layout drift: SequenceProductVisibilitySection");
static_assert(offsetof(::zen::SequenceProductVisibilitySection, start) == 0, "product layout drift: SequenceProductVisibilitySection.start");
static_assert(offsetof(::zen::SequenceProductVisibilitySection, end) == 8, "product layout drift: SequenceProductVisibilitySection.end");
static_assert(offsetof(::zen::SequenceProductVisibilitySection, slot) == 16, "product layout drift: SequenceProductVisibilitySection.slot");

static_assert(sizeof(::zen::SequenceProductWriteTarget) == 12, "product layout drift: SequenceProductWriteTarget");
static_assert(alignof(::zen::SequenceProductWriteTarget) == 4, "product layout drift: SequenceProductWriteTarget");
static_assert(offsetof(::zen::SequenceProductWriteTarget, componentTypeId) == 0, "product layout drift: SequenceProductWriteTarget.componentTypeId");
static_assert(offsetof(::zen::SequenceProductWriteTarget, fieldId) == 4, "product layout drift: SequenceProductWriteTarget.fieldId");
static_assert(offsetof(::zen::SequenceProductWriteTarget, slot) == 8, "product layout drift: SequenceProductWriteTarget.slot");
static_assert(offsetof(::zen::SequenceProductWriteTarget, kind) == 10, "product layout drift: SequenceProductWriteTarget.kind");

static_assert(sizeof(::zen::SequenceProduct) == 96, "product layout drift: SequenceProduct");
static_assert(alignof(::zen::SequenceProduct) == 8, "product layout drift: SequenceProduct");
static_assert(offsetof(::zen::SequenceProduct, rateNumerator) == 0, "product layout drift: SequenceProduct.rateNumerator");
static_assert(offsetof(::zen::SequenceProduct, rateDenominator) == 4, "product layout drift: SequenceProduct.rateDenominator");
static_assert(offsetof(::zen::SequenceProduct, duration) == 8, "product layout drift: SequenceProduct.duration");
static_assert(offsetof(::zen::SequenceProduct, bindings) == 16, "product layout drift: SequenceProduct.bindings");
static_assert(offsetof(::zen::SequenceProduct, cameraCuts) == 24, "product layout drift: SequenceProduct.cameraCuts");
static_assert(offsetof(::zen::SequenceProduct, transformTracks) == 32, "product layout drift: SequenceProduct.transformTracks");
static_assert(offsetof(::zen::SequenceProduct, propertyTracks) == 40, "product layout drift: SequenceProduct.propertyTracks");
static_assert(offsetof(::zen::SequenceProduct, animClipSections) == 48, "product layout drift: SequenceProduct.animClipSections");
static_assert(offsetof(::zen::SequenceProduct, events) == 56, "product layout drift: SequenceProduct.events");
static_assert(offsetof(::zen::SequenceProduct, visibilitySections) == 64, "product layout drift: SequenceProduct.visibilitySections");
static_assert(offsetof(::zen::SequenceProduct, curves) == 72, "product layout drift: SequenceProduct.curves");
static_assert(offsetof(::zen::SequenceProduct, keys) == 80, "product layout drift: SequenceProduct.keys");
static_assert(offsetof(::zen::SequenceProduct, writeTargets) == 88, "product layout drift: SequenceProduct.writeTargets");

static_assert(sizeof(::zen::SubsurfaceProfileProduct) == 68, "product layout drift: SubsurfaceProfileProduct");
static_assert(alignof(::zen::SubsurfaceProfileProduct) == 4, "product layout drift: SubsurfaceProfileProduct");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, diffusionDistanceR) == 0, "product layout drift: SubsurfaceProfileProduct.diffusionDistanceR");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, diffusionDistanceG) == 4, "product layout drift: SubsurfaceProfileProduct.diffusionDistanceG");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, diffusionDistanceB) == 8, "product layout drift: SubsurfaceProfileProduct.diffusionDistanceB");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, transmission) == 12, "product layout drift: SubsurfaceProfileProduct.transmission");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, thicknessScale) == 16, "product layout drift: SubsurfaceProfileProduct.thicknessScale");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, shadowThickness) == 20, "product layout drift: SubsurfaceProfileProduct.shadowThickness");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, roughness0) == 24, "product layout drift: SubsurfaceProfileProduct.roughness0");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, roughness1) == 28, "product layout drift: SubsurfaceProfileProduct.roughness1");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, lobeMix) == 32, "product layout drift: SubsurfaceProfileProduct.lobeMix");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, boundaryBleedR) == 36, "product layout drift: SubsurfaceProfileProduct.boundaryBleedR");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, boundaryBleedG) == 40, "product layout drift: SubsurfaceProfileProduct.boundaryBleedG");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, boundaryBleedB) == 44, "product layout drift: SubsurfaceProfileProduct.boundaryBleedB");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, transmissionTintR) == 48, "product layout drift: SubsurfaceProfileProduct.transmissionTintR");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, transmissionTintG) == 52, "product layout drift: SubsurfaceProfileProduct.transmissionTintG");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, transmissionTintB) == 56, "product layout drift: SubsurfaceProfileProduct.transmissionTintB");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, transmissionNormalScale) == 60, "product layout drift: SubsurfaceProfileProduct.transmissionNormalScale");
static_assert(offsetof(::zen::SubsurfaceProfileProduct, albedoMode) == 64, "product layout drift: SubsurfaceProfileProduct.albedoMode");

static_assert(sizeof(::zen::UiLayoutProduct) == 8, "product layout drift: UiLayoutProduct");
static_assert(alignof(::zen::UiLayoutProduct) == 4, "product layout drift: UiLayoutProduct");
static_assert(offsetof(::zen::UiLayoutProduct, markup) == 0, "product layout drift: UiLayoutProduct.markup");

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(WorldPlacedGenerationAdoption)
	ZEN_REFLECT_SUPER(WorldSubsystem)
ZEN_END_REFLECT(WorldPlacedGenerationAdoption)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::CameraProjection, CameraProjection)
	ZEN_REFLECT_ENUM_VALUE(Perspective)
	ZEN_REFLECT_ENUM_VALUE(Orthographic)
ZEN_END_REFLECT_ENUM(::zen::CameraProjection)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(AnimationComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Animation/Animation")
	ZEN_REFLECT_FIELD(_clip)
	ZEN_REFLECT_FIELD_SETTER(_clip, SetClip)
	ZEN_REFLECT_FIELD(_rate)
	ZEN_REFLECT_FIELD(_loop)
	ZEN_REFLECT_FIELD(_playing)
	ZEN_REFLECT_FIELD(_applyRootMotion)
ZEN_END_REFLECT(AnimationComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(BiomeComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Vegetation Set (Runtime)")
	ZEN_REFLECT_FIELD(_biome)
	ZEN_REFLECT_FIELD_SETTER(_biome, SetBiome)
	ZEN_REFLECT_FIELD(_generationRadius)
	ZEN_REFLECT_FIELD_SETTER(_generationRadius, SetGenerationRadius)
	ZEN_REFLECT_FIELD(_cullDistance)
	ZEN_REFLECT_FIELD_SETTER(_cullDistance, SetCullDistance)
	ZEN_REFLECT_FIELD(_fadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_fadeWidth, SetFadeWidth)
	ZEN_REFLECT_FIELD(_maxInstancesPerLayer)
	ZEN_REFLECT_FIELD_SETTER(_maxInstancesPerLayer, SetMaxInstancesPerLayer)
	ZEN_REFLECT_FIELD(_seed)
	ZEN_REFLECT_FIELD_SETTER(_seed, SetSeed)
	ZEN_REFLECT_FIELD(_windStrengthScale)
	ZEN_REFLECT_FIELD(_windSpeedScale)
	ZEN_REFLECT_FIELD(_impostorDistance)
	ZEN_REFLECT_FIELD(_impostorFadeWidth)
ZEN_END_REFLECT(BiomeComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(BoxColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Physics/Box Collider")
	ZEN_REFLECT_FIELD(_halfExtents)
	ZEN_REFLECT_FIELD_SETTER(_halfExtents, SetHalfExtents)
ZEN_END_REFLECT(BoxColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(CameraComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Camera")
	ZEN_REFLECT_FIELD(_projection)
	ZEN_REFLECT_FIELD_SETTER(_projection, SetProjection)
	ZEN_REFLECT_FIELD_FLAGS(_fieldOfView, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_fieldOfView, SetFieldOfView)
	ZEN_REFLECT_FIELD_FLAGS(_orthographicHeight, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_orthographicHeight, SetOrthographicHeight)
	ZEN_REFLECT_FIELD(_orthographicNearPlane)
	ZEN_REFLECT_FIELD_SETTER(_orthographicNearPlane, SetOrthographicNearPlane)
	ZEN_REFLECT_FIELD(_orthographicFarPlane)
	ZEN_REFLECT_FIELD_SETTER(_orthographicFarPlane, SetOrthographicFarPlane)
	ZEN_REFLECT_FIELD_FLAGS(_postProcessWeight, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_postProcessWeight, SetPostProcessWeight)
ZEN_END_REFLECT(CameraComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(CapsuleColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Physics/Capsule Collider")
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD_SETTER(_radius, SetRadius)
	ZEN_REFLECT_FIELD(_halfHeight)
	ZEN_REFLECT_FIELD_SETTER(_halfHeight, SetHalfHeight)
ZEN_END_REFLECT(CapsuleColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(CharacterControllerComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Physics/Character Controller")
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD(_halfHeight)
	ZEN_REFLECT_FIELD(_maxSlopeDegrees)
	ZEN_REFLECT_FIELD(_massKg)
	ZEN_REFLECT_FIELD(_collisionPreset)
	ZEN_REFLECT_FIELD_SETTER(_collisionPreset, SetCollisionPreset)
	ZEN_REFLECT_FIELD(_objectChannel)
	ZEN_REFLECT_FIELD_SETTER(_objectChannel, SetObjectChannel)
	ZEN_REFLECT_FIELD(_collisionResponses)
	ZEN_REFLECT_FIELD_SETTER(_collisionResponses, SetCollisionResponses)
	ZEN_REFLECT_FIELD(_interpolate)
	ZEN_REFLECT_FIELD_SETTER(_interpolate, SetInterpolate)
ZEN_END_REFLECT(CharacterControllerComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ColliderComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_queryOnly)
	ZEN_REFLECT_FIELD_SETTER(_queryOnly, SetQueryOnly)
	ZEN_REFLECT_FIELD(_notifyOverlaps)
	ZEN_REFLECT_FIELD_SETTER(_notifyOverlaps, SetNotifyOverlaps)
	ZEN_REFLECT_FIELD(_collisionPreset)
	ZEN_REFLECT_FIELD_SETTER(_collisionPreset, SetCollisionPreset)
	ZEN_REFLECT_FIELD(_objectChannel)
	ZEN_REFLECT_FIELD_SETTER(_objectChannel, SetObjectChannel)
	ZEN_REFLECT_FIELD(_collisionResponses)
	ZEN_REFLECT_FIELD_SETTER(_collisionResponses, SetCollisionResponses)
ZEN_END_REFLECT(ColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(DecalComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Decal")
	ZEN_REFLECT_FIELD(_material)
	ZEN_REFLECT_FIELD_SETTER(_material, SetMaterial)
	ZEN_REFLECT_FIELD(_extents)
	ZEN_REFLECT_FIELD_SETTER(_extents, SetExtents)
	ZEN_REFLECT_FIELD(_tint)
	ZEN_REFLECT_FIELD_SETTER(_tint, SetTint)
	ZEN_REFLECT_FIELD(_opacity)
	ZEN_REFLECT_FIELD_SETTER(_opacity, SetOpacity)
	ZEN_REFLECT_FIELD(_edgeFade)
	ZEN_REFLECT_FIELD_SETTER(_edgeFade, SetEdgeFade)
	ZEN_REFLECT_FIELD(_angleFadeStart)
	ZEN_REFLECT_FIELD_SETTER(_angleFadeStart, SetAngleFadeStart)
	ZEN_REFLECT_FIELD(_angleFadeEnd)
	ZEN_REFLECT_FIELD_SETTER(_angleFadeEnd, SetAngleFadeEnd)
	ZEN_REFLECT_FIELD(_sortOrder)
	ZEN_REFLECT_FIELD_SETTER(_sortOrder, SetSortOrder)
ZEN_END_REFLECT(DecalComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(DirectionalLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Light/Directional Light")
	ZEN_REFLECT_FIELD_FLAGS(_angularRadiusDegrees, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_angularRadiusDegrees, SetAngularRadiusDegrees)
	ZEN_REFLECT_FIELD(_shadowDistance)
	ZEN_REFLECT_FIELD_SETTER(_shadowDistance, SetShadowDistance)
	ZEN_REFLECT_FIELD(_farShadowDistance)
	ZEN_REFLECT_FIELD_SETTER(_farShadowDistance, SetFarShadowDistance)
	ZEN_REFLECT_FIELD(_farShadowReceiverHeight)
	ZEN_REFLECT_FIELD_SETTER(_farShadowReceiverHeight, SetFarShadowReceiverHeight)
	ZEN_REFLECT_FIELD(_farShadowCasterReach)
	ZEN_REFLECT_FIELD_SETTER(_farShadowCasterReach, SetFarShadowCasterReach)
ZEN_END_REFLECT(DirectionalLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EffectComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Effect")
	ZEN_REFLECT_FIELD(_effect)
	ZEN_REFLECT_FIELD_SETTER(_effect, SetEffect)
	ZEN_REFLECT_FIELD(_seed)
	ZEN_REFLECT_FIELD_SETTER(_seed, SetSeed)
	ZEN_REFLECT_FIELD(_playing)
	ZEN_REFLECT_FIELD_SETTER(_playing, SetPlaying)
ZEN_END_REFLECT(EffectComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(FogVolumeComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Fog Volume")
	ZEN_REFLECT_FIELD(_density)
	ZEN_REFLECT_FIELD_SETTER(_density, SetDensity)
	ZEN_REFLECT_FIELD(_albedoR)
	ZEN_REFLECT_FIELD(_albedoG)
	ZEN_REFLECT_FIELD(_albedoB)
	ZEN_REFLECT_FIELD(_falloff)
ZEN_END_REFLECT(FogVolumeComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(FoliagePaintedComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Foliage Painted")
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD_SETTER(_mesh, SetMesh)
	ZEN_REFLECT_FIELD(_instanceData)
	ZEN_REFLECT_FIELD(_cullDistance)
	ZEN_REFLECT_FIELD_SETTER(_cullDistance, SetCullDistance)
	ZEN_REFLECT_FIELD(_fadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_fadeWidth, SetFadeWidth)
	ZEN_REFLECT_FIELD(_windStrengthScale)
	ZEN_REFLECT_FIELD_SETTER(_windStrengthScale, SetWindStrengthScale)
	ZEN_REFLECT_FIELD(_windSpeedScale)
	ZEN_REFLECT_FIELD_SETTER(_windSpeedScale, SetWindSpeedScale)
	ZEN_REFLECT_FIELD(_impostorDistance)
	ZEN_REFLECT_FIELD_SETTER(_impostorDistance, SetImpostorDistance)
	ZEN_REFLECT_FIELD(_impostorFadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_impostorFadeWidth, SetImpostorFadeWidth)
	ZEN_REFLECT_FIELD(_alignToSlope)
	ZEN_REFLECT_FIELD_SETTER(_alignToSlope, SetAlignToSlope)
ZEN_END_REFLECT(FoliagePaintedComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(FoliageScatterComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Foliage Scatter")
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD_SETTER(_mesh, SetMesh)
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD_SETTER(_radius, SetRadius)
	ZEN_REFLECT_FIELD(_density)
	ZEN_REFLECT_FIELD_SETTER(_density, SetDensity)
	ZEN_REFLECT_FIELD(_seed)
	ZEN_REFLECT_FIELD_SETTER(_seed, SetSeed)
	ZEN_REFLECT_FIELD(_minScale)
	ZEN_REFLECT_FIELD_SETTER(_minScale, SetMinScale)
	ZEN_REFLECT_FIELD(_maxScale)
	ZEN_REFLECT_FIELD_SETTER(_maxScale, SetMaxScale)
	ZEN_REFLECT_FIELD(_randomYaw)
	ZEN_REFLECT_FIELD_SETTER(_randomYaw, SetRandomYaw)
	ZEN_REFLECT_FIELD(_alignToTerrain)
	ZEN_REFLECT_FIELD_SETTER(_alignToTerrain, SetAlignToTerrain)
	ZEN_REFLECT_FIELD(_slopeLimitDegrees)
	ZEN_REFLECT_FIELD_SETTER(_slopeLimitDegrees, SetSlopeLimitDegrees)
	ZEN_REFLECT_FIELD(_sinkDepth)
	ZEN_REFLECT_FIELD_SETTER(_sinkDepth, SetSinkDepth)
	ZEN_REFLECT_FIELD(_maxInstances)
	ZEN_REFLECT_FIELD_SETTER(_maxInstances, SetMaxInstances)
	ZEN_REFLECT_FIELD_FLAGS(_densityMap, ::zen::ReflectedFieldFlags::FullMipResidency)
	ZEN_REFLECT_FIELD_SETTER(_densityMap, SetDensityMap)
	ZEN_REFLECT_FIELD(_cullDistance)
	ZEN_REFLECT_FIELD_SETTER(_cullDistance, SetCullDistance)
	ZEN_REFLECT_FIELD(_fadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_fadeWidth, SetFadeWidth)
	ZEN_REFLECT_FIELD(_generationRadius)
	ZEN_REFLECT_FIELD_SETTER(_generationRadius, SetGenerationRadius)
	ZEN_REFLECT_FIELD(_windStrengthScale)
	ZEN_REFLECT_FIELD_SETTER(_windStrengthScale, SetWindStrengthScale)
	ZEN_REFLECT_FIELD(_windSpeedScale)
	ZEN_REFLECT_FIELD_SETTER(_windSpeedScale, SetWindSpeedScale)
	ZEN_REFLECT_FIELD(_impostorDistance)
	ZEN_REFLECT_FIELD_SETTER(_impostorDistance, SetImpostorDistance)
	ZEN_REFLECT_FIELD(_impostorFadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_impostorFadeWidth, SetImpostorFadeWidth)
ZEN_END_REFLECT(FoliageScatterComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(GroomComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Groom")
	ZEN_REFLECT_FIELD(_groom)
	ZEN_REFLECT_FIELD_SETTER(_groom, SetGroom)
	ZEN_REFLECT_FIELD(_widthScale)
	ZEN_REFLECT_FIELD_SETTER(_widthScale, SetWidthScale)
	ZEN_REFLECT_FIELD(_baseColor)
	ZEN_REFLECT_FIELD_SETTER(_baseColor, SetBaseColor)
	ZEN_REFLECT_FIELD(_roughness)
	ZEN_REFLECT_FIELD_SETTER(_roughness, SetRoughness)
	ZEN_REFLECT_FIELD(_specularScale)
	ZEN_REFLECT_FIELD_SETTER(_specularScale, SetSpecularScale)
	ZEN_REFLECT_FIELD(_shadowStrength)
	ZEN_REFLECT_FIELD_SETTER(_shadowStrength, SetShadowStrength)
	ZEN_REFLECT_FIELD(_scatter)
	ZEN_REFLECT_FIELD_SETTER(_scatter, SetScatter)
ZEN_END_REFLECT(GroomComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(LightComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD_FLAGS(_color, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_color, SetColor)
	ZEN_REFLECT_FIELD_FLAGS(_intensity, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_intensity, SetIntensity)
	ZEN_REFLECT_FIELD_FLAGS(_castShadows, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_castShadows, SetCastShadows)
ZEN_END_REFLECT(LightComponent)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::MeshCollisionMode, MeshCollisionMode)
	ZEN_REFLECT_ENUM_VALUE(AssetDefault)
	ZEN_REFLECT_ENUM_VALUE(None)
	ZEN_REFLECT_ENUM_VALUE(Simple)
	ZEN_REFLECT_ENUM_VALUE(Complex)
ZEN_END_REFLECT_ENUM(::zen::MeshCollisionMode)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MeshColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Physics/Mesh Collider")
	ZEN_REFLECT_FIELD(_shapeSource)
	ZEN_REFLECT_FIELD_SETTER(_shapeSource, SetShapeSource)
	ZEN_REFLECT_FIELD(_mode)
	ZEN_REFLECT_FIELD_SETTER(_mode, SetMode)
ZEN_END_REFLECT(MeshColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MeshComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD_FLAGS(_overrideMaterials, ::zen::ReflectedFieldFlags::FixedSlots)
ZEN_END_REFLECT(MeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(OceanComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Ocean")
	ZEN_REFLECT_FIELD(_windSpeed)
	ZEN_REFLECT_FIELD_SETTER(_windSpeed, SetWindSpeed)
	ZEN_REFLECT_FIELD(_windDirectionDegrees)
	ZEN_REFLECT_FIELD_SETTER(_windDirectionDegrees, SetWindDirectionDegrees)
	ZEN_REFLECT_FIELD(_fetchKm)
	ZEN_REFLECT_FIELD_SETTER(_fetchKm, SetFetchKm)
	ZEN_REFLECT_FIELD(_swell)
	ZEN_REFLECT_FIELD_SETTER(_swell, SetSwell)
	ZEN_REFLECT_FIELD(_swellWavelengthMeters)
	ZEN_REFLECT_FIELD_SETTER(_swellWavelengthMeters, SetSwellWavelengthMeters)
	ZEN_REFLECT_FIELD(_swellDirectionOffsetDegrees)
	ZEN_REFLECT_FIELD_SETTER(_swellDirectionOffsetDegrees, SetSwellDirectionOffsetDegrees)
	ZEN_REFLECT_FIELD(_amplitude)
	ZEN_REFLECT_FIELD_SETTER(_amplitude, SetAmplitude)
	ZEN_REFLECT_FIELD(_choppiness)
	ZEN_REFLECT_FIELD_SETTER(_choppiness, SetChoppiness)
	ZEN_REFLECT_FIELD(_patchLengthMeters)
	ZEN_REFLECT_FIELD_SETTER(_patchLengthMeters, SetPatchLengthMeters)
	ZEN_REFLECT_FIELD(_resolution)
	ZEN_REFLECT_FIELD_SETTER(_resolution, SetResolution)
	ZEN_REFLECT_FIELD(_seed)
	ZEN_REFLECT_FIELD_SETTER(_seed, SetSeed)
	ZEN_REFLECT_FIELD(_foamThreshold)
	ZEN_REFLECT_FIELD_SETTER(_foamThreshold, SetFoamThreshold)
	ZEN_REFLECT_FIELD(_lodDistanceScale)
	ZEN_REFLECT_FIELD_SETTER(_lodDistanceScale, SetLodDistanceScale)
	ZEN_REFLECT_FIELD(_deepColorR)
	ZEN_REFLECT_FIELD(_deepColorG)
	ZEN_REFLECT_FIELD(_deepColorB)
	ZEN_REFLECT_FIELD(_roughness)
	ZEN_REFLECT_FIELD_SETTER(_roughness, SetRoughness)
	ZEN_REFLECT_FIELD(_foamRoughness)
	ZEN_REFLECT_FIELD_SETTER(_foamRoughness, SetFoamRoughness)
	ZEN_REFLECT_FIELD(_windPreset)
	ZEN_REFLECT_FIELD_SETTER(_windPreset, SetWindPreset)
	ZEN_REFLECT_FIELD(_material)
ZEN_END_REFLECT(OceanComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PlacedInstancesComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Placed Instances")
	ZEN_REFLECT_FIELD(_placed)
	ZEN_REFLECT_FIELD_SETTER(_placed, SetPlaced)
	ZEN_REFLECT_FIELD(_qualityTier)
	ZEN_REFLECT_FIELD_SETTER(_qualityTier, SetQualityTier)
	ZEN_REFLECT_FIELD(_cullDistance)
	ZEN_REFLECT_FIELD_SETTER(_cullDistance, SetCullDistance)
	ZEN_REFLECT_FIELD(_fadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_fadeWidth, SetFadeWidth)
	ZEN_REFLECT_FIELD(_impostorDistance)
	ZEN_REFLECT_FIELD_SETTER(_impostorDistance, SetImpostorDistance)
	ZEN_REFLECT_FIELD(_impostorFadeWidth)
	ZEN_REFLECT_FIELD_SETTER(_impostorFadeWidth, SetImpostorFadeWidth)
	ZEN_REFLECT_FIELD(_collisionEnabled)
	ZEN_REFLECT_FIELD_SETTER(_collisionEnabled, SetCollisionEnabled)
ZEN_END_REFLECT(PlacedInstancesComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PlayerInputComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Gameplay/Player Input")
	ZEN_REFLECT_FIELD(_contexts)
ZEN_END_REFLECT(PlayerInputComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PlayerStartComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Gameplay/Player Start")
	ZEN_REFLECT_FIELD(_playerIndex)
	ZEN_REFLECT_FIELD_SETTER(_playerIndex, SetPlayerIndex)
	ZEN_REFLECT_FIELD(_enabled)
	ZEN_REFLECT_FIELD_SETTER(_enabled, SetEnabled)
ZEN_END_REFLECT(PlayerStartComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PointLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Light/Point Light")
	ZEN_REFLECT_FIELD_FLAGS(_attenuationRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_attenuationRadius, SetAttenuationRadius)
	ZEN_REFLECT_FIELD_FLAGS(_sourceRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_sourceRadius, SetSourceRadius)
ZEN_END_REFLECT(PointLightComponent)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::VolumeShapeKind, VolumeShapeKind)
	ZEN_REFLECT_ENUM_VALUE(Sphere)
	ZEN_REFLECT_ENUM_VALUE(Box)
ZEN_END_REFLECT_ENUM(::zen::VolumeShapeKind)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PostProcessVolume)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Post Process Volume")
	ZEN_REFLECT_FIELD(_global)
	ZEN_REFLECT_FIELD_SETTER(_global, SetGlobal)
	ZEN_REFLECT_FIELD(_shape)
	ZEN_REFLECT_FIELD_SETTER(_shape, SetShape)
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD_SETTER(_radius, SetRadius)
	ZEN_REFLECT_FIELD(_halfExtents)
	ZEN_REFLECT_FIELD_SETTER(_halfExtents, SetHalfExtents)
	ZEN_REFLECT_FIELD(_blendDistance)
	ZEN_REFLECT_FIELD_SETTER(_blendDistance, SetBlendDistance)
	ZEN_REFLECT_FIELD_FLAGS(_weight, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_weight, SetWeight)
	ZEN_REFLECT_FIELD(_priority)
	ZEN_REFLECT_FIELD_SETTER(_priority, SetPriority)
ZEN_END_REFLECT(PostProcessVolume)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ReflectionProbeShape, ReflectionProbeShape)
	ZEN_REFLECT_ENUM_VALUE(Sphere)
	ZEN_REFLECT_ENUM_VALUE(Box)
ZEN_END_REFLECT_ENUM(::zen::ReflectionProbeShape)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ReflectionProbeComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Reflection Probe")
	ZEN_REFLECT_FIELD(_shape)
	ZEN_REFLECT_FIELD_SETTER(_shape, SetShape)
	ZEN_REFLECT_FIELD(_influenceRadius)
	ZEN_REFLECT_FIELD_SETTER(_influenceRadius, SetInfluenceRadius)
	ZEN_REFLECT_FIELD(_boxExtents)
	ZEN_REFLECT_FIELD_SETTER(_boxExtents, SetBoxExtents)
	ZEN_REFLECT_FIELD(_transitionDistance)
	ZEN_REFLECT_FIELD_SETTER(_transitionDistance, SetTransitionDistance)
	ZEN_REFLECT_FIELD(_brightness)
	ZEN_REFLECT_FIELD_SETTER(_brightness, SetBrightness)
	ZEN_REFLECT_FIELD(_captureOffset)
	ZEN_REFLECT_FIELD_SETTER(_captureOffset, SetCaptureOffset)
ZEN_END_REFLECT(ReflectionProbeComponent)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::PhysicsBodyMotion, PhysicsBodyMotion)
	ZEN_REFLECT_ENUM_VALUE(Static)
	ZEN_REFLECT_ENUM_VALUE(Kinematic)
	ZEN_REFLECT_ENUM_VALUE(Dynamic)
ZEN_END_REFLECT_ENUM(::zen::PhysicsBodyMotion)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(RigidBodyComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Physics/Rigid Body")
	ZEN_REFLECT_FIELD(_motionType)
	ZEN_REFLECT_FIELD_SETTER(_motionType, SetMotionType)
	ZEN_REFLECT_FIELD(_massKg)
	ZEN_REFLECT_FIELD_SETTER(_massKg, SetMassKg)
	ZEN_REFLECT_FIELD(_friction)
	ZEN_REFLECT_FIELD_SETTER(_friction, SetFriction)
	ZEN_REFLECT_FIELD(_restitution)
	ZEN_REFLECT_FIELD_SETTER(_restitution, SetRestitution)
	ZEN_REFLECT_FIELD(_interpolate)
	ZEN_REFLECT_FIELD_SETTER(_interpolate, SetInterpolate)
ZEN_END_REFLECT(RigidBodyComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ScriptComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Gameplay/Script")
ZEN_END_REFLECT(ScriptComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SkinnedMeshComponent)
	ZEN_REFLECT_SUPER(MeshComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Mesh/Skinned Mesh")
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD_SETTER(_mesh, SetMesh)
ZEN_END_REFLECT(SkinnedMeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SkyAtmosphereComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Sky Atmosphere")
	ZEN_REFLECT_FIELD(_bottomRadiusKm)
	ZEN_REFLECT_FIELD(_topRadiusKm)
	ZEN_REFLECT_FIELD(_rayleighScattering)
	ZEN_REFLECT_FIELD(_rayleighScaleHeightKm)
	ZEN_REFLECT_FIELD(_mieScattering)
	ZEN_REFLECT_FIELD(_mieExtinction)
	ZEN_REFLECT_FIELD(_mieScaleHeightKm)
	ZEN_REFLECT_FIELD(_miePhaseG)
	ZEN_REFLECT_FIELD(_absorptionExtinction)
	ZEN_REFLECT_FIELD(_groundAlbedo)
	ZEN_REFLECT_FIELD(_sunColor)
	ZEN_REFLECT_FIELD(_sunIntensity)
	ZEN_REFLECT_FIELD_SETTER(_sunIntensity, SetSunIntensity)
	ZEN_REFLECT_FIELD(_multipleScatteringFactor)
	ZEN_REFLECT_FIELD(_kilometersPerWorldUnit)
	ZEN_REFLECT_FIELD(_rayMarchMinSpp)
	ZEN_REFLECT_FIELD(_rayMarchMaxSpp)
	ZEN_REFLECT_FIELD(_fastSky)
	ZEN_REFLECT_FIELD(_fastAerialPerspective)
	ZEN_REFLECT_FIELD(_renderSunDisk)
	ZEN_REFLECT_FIELD(_useDirectionalLightAsSun)
ZEN_END_REFLECT(SkyAtmosphereComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SkyLightComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Sky Light")
	ZEN_REFLECT_FIELD(_intensity)
	ZEN_REFLECT_FIELD_SETTER(_intensity, SetIntensity)
	ZEN_REFLECT_FIELD(_color)
	ZEN_REFLECT_FIELD_SETTER(_color, SetColor)
	ZEN_REFLECT_FIELD(_lowerHemisphereBlack)
	ZEN_REFLECT_FIELD_SETTER(_lowerHemisphereBlack, SetLowerHemisphereBlack)
ZEN_END_REFLECT(SkyLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SphereColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Physics/Sphere Collider")
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD_SETTER(_radius, SetRadius)
ZEN_END_REFLECT(SphereColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SplineComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Misc/Spline")
	ZEN_REFLECT_FIELD(_points)
	ZEN_REFLECT_FIELD_SETTER(_points, SetPoints)
	ZEN_REFLECT_FIELD(_closedLoop)
	ZEN_REFLECT_FIELD_SETTER(_closedLoop, SetClosedLoop)
ZEN_END_REFLECT(SplineComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SpotLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Light/Spot Light")
	ZEN_REFLECT_FIELD_FLAGS(_attenuationRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_attenuationRadius, SetAttenuationRadius)
	ZEN_REFLECT_FIELD_FLAGS(_sourceRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_sourceRadius, SetSourceRadius)
	ZEN_REFLECT_FIELD_FLAGS(_innerConeAngle, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_innerConeAngle, SetInnerConeAngle)
	ZEN_REFLECT_FIELD_FLAGS(_outerConeAngle, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_outerConeAngle, SetOuterConeAngle)
ZEN_END_REFLECT(SpotLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(StaticMeshComponent)
	ZEN_REFLECT_SUPER(MeshComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Mesh/Static Mesh")
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD_SETTER(_mesh, SetMesh)
ZEN_END_REFLECT(StaticMeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TerrainComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Terrain")
	ZEN_REFLECT_FIELD(_terrain)
	ZEN_REFLECT_FIELD_SETTER(_terrain, SetTerrain)
	ZEN_REFLECT_FIELD(_collisionEnabled)
	ZEN_REFLECT_FIELD_SETTER(_collisionEnabled, SetCollisionEnabled)
	ZEN_REFLECT_FIELD(_lodDistanceScale)
	ZEN_REFLECT_FIELD_SETTER(_lodDistanceScale, SetLodDistanceScale)
	ZEN_REFLECT_FIELD(_collisionPreset)
	ZEN_REFLECT_FIELD_SETTER(_collisionPreset, SetCollisionPreset)
	ZEN_REFLECT_FIELD(_objectChannel)
	ZEN_REFLECT_FIELD_SETTER(_objectChannel, SetObjectChannel)
	ZEN_REFLECT_FIELD(_collisionResponses)
	ZEN_REFLECT_FIELD_SETTER(_collisionResponses, SetCollisionResponses)
ZEN_END_REFLECT(TerrainComponent)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::TerrainVolumeShape, TerrainVolumeShape)
	ZEN_REFLECT_ENUM_VALUE(Ellipse)
	ZEN_REFLECT_ENUM_VALUE(RoundedRect)
ZEN_END_REFLECT_ENUM(::zen::TerrainVolumeShape)

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::TerrainVolumeBlend, TerrainVolumeBlend)
	ZEN_REFLECT_ENUM_VALUE(Alpha)
	ZEN_REFLECT_ENUM_VALUE(Additive)
	ZEN_REFLECT_ENUM_VALUE(Min)
	ZEN_REFLECT_ENUM_VALUE(Max)
ZEN_END_REFLECT_ENUM(::zen::TerrainVolumeBlend)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TerrainPatchComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Terrain Volume")
	ZEN_REFLECT_FIELD(_shape)
	ZEN_REFLECT_FIELD_SETTER(_shape, SetShape)
	ZEN_REFLECT_FIELD(_halfSizeX)
	ZEN_REFLECT_FIELD_SETTER(_halfSizeX, SetHalfSizeX)
	ZEN_REFLECT_FIELD(_halfSizeZ)
	ZEN_REFLECT_FIELD_SETTER(_halfSizeZ, SetHalfSizeZ)
	ZEN_REFLECT_FIELD(_cornerRadius)
	ZEN_REFLECT_FIELD_SETTER(_cornerRadius, SetCornerRadius)
	ZEN_REFLECT_FIELD(_falloff)
	ZEN_REFLECT_FIELD_SETTER(_falloff, SetFalloff)
	ZEN_REFLECT_FIELD(_priority)
	ZEN_REFLECT_FIELD_SETTER(_priority, SetPriority)
	ZEN_REFLECT_FIELD(_affectHeight)
	ZEN_REFLECT_FIELD(_heightBlend)
	ZEN_REFLECT_FIELD_SETTER(_heightBlend, SetHeightBlend)
	ZEN_REFLECT_FIELD(_heightOffset)
	ZEN_REFLECT_FIELD_SETTER(_heightOffset, SetHeightOffset)
	ZEN_REFLECT_FIELD(_materialId)
	ZEN_REFLECT_FIELD_SETTER(_materialId, SetMaterialId)
	ZEN_REFLECT_FIELD(_weightScale)
	ZEN_REFLECT_FIELD_SETTER(_weightScale, SetWeightScale)
	ZEN_REFLECT_FIELD(_paintAttribute)
	ZEN_REFLECT_FIELD_SETTER(_paintAttribute, SetPaintAttribute)
	ZEN_REFLECT_FIELD(_paintValue)
	ZEN_REFLECT_FIELD_SETTER(_paintValue, SetPaintValue)
	ZEN_REFLECT_FIELD(_paintBlend)
	ZEN_REFLECT_FIELD_SETTER(_paintBlend, SetPaintBlend)
ZEN_END_REFLECT(TerrainPatchComponent)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::TerrainSplineKind, TerrainSplineKind)
	ZEN_REFLECT_ENUM_VALUE(Generic)
	ZEN_REFLECT_ENUM_VALUE(Road)
	ZEN_REFLECT_ENUM_VALUE(River)
ZEN_END_REFLECT_ENUM(::zen::TerrainSplineKind)

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::TerrainSplineBlend, TerrainSplineBlend)
	ZEN_REFLECT_ENUM_VALUE(Auto)
	ZEN_REFLECT_ENUM_VALUE(Alpha)
	ZEN_REFLECT_ENUM_VALUE(Additive)
	ZEN_REFLECT_ENUM_VALUE(Min)
	ZEN_REFLECT_ENUM_VALUE(Max)
ZEN_END_REFLECT_ENUM(::zen::TerrainSplineBlend)

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TerrainSplineComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(SplineComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Landscape/Terrain Spline")
	ZEN_REFLECT_FIELD(_kind)
	ZEN_REFLECT_FIELD_SETTER(_kind, SetKind)
	ZEN_REFLECT_FIELD(_halfWidth)
	ZEN_REFLECT_FIELD_SETTER(_halfWidth, SetHalfWidth)
	ZEN_REFLECT_FIELD(_shoulder)
	ZEN_REFLECT_FIELD_SETTER(_shoulder, SetShoulder)
	ZEN_REFLECT_FIELD(_embankmentDrop)
	ZEN_REFLECT_FIELD_SETTER(_embankmentDrop, SetEmbankmentDrop)
	ZEN_REFLECT_FIELD(_depth)
	ZEN_REFLECT_FIELD_SETTER(_depth, SetDepth)
	ZEN_REFLECT_FIELD(_bankHeight)
	ZEN_REFLECT_FIELD_SETTER(_bankHeight, SetBankHeight)
	ZEN_REFLECT_FIELD(_materialId)
	ZEN_REFLECT_FIELD_SETTER(_materialId, SetMaterialId)
	ZEN_REFLECT_FIELD(_blend)
	ZEN_REFLECT_FIELD_SETTER(_blend, SetBlend)
	ZEN_REFLECT_FIELD(_priority)
	ZEN_REFLECT_FIELD_SETTER(_priority, SetPriority)
	ZEN_REFLECT_FIELD(_affectHeight)
	ZEN_REFLECT_FIELD(_sampleSpacing)
	ZEN_REFLECT_FIELD_SETTER(_sampleSpacing, SetSampleSpacing)
	ZEN_REFLECT_FIELD(_followTerrain)
	ZEN_REFLECT_FIELD(_pointWidthScale)
	ZEN_REFLECT_FIELD(_roadMesh)
	ZEN_REFLECT_FIELD(_roadMaterial)
	ZEN_REFLECT_FIELD(_roadMeshLift)
	ZEN_REFLECT_FIELD(_roadUvTile)
	ZEN_REFLECT_FIELD(_waterSurface)
	ZEN_REFLECT_FIELD(_surfaceDrop)
	ZEN_REFLECT_FIELD(_flowSpeed)
	ZEN_REFLECT_FIELD(_waterColorR)
	ZEN_REFLECT_FIELD(_waterColorG)
	ZEN_REFLECT_FIELD(_waterColorB)
	ZEN_REFLECT_FIELD(_waterRoughness)
	ZEN_REFLECT_FIELD(_absorptionR)
	ZEN_REFLECT_FIELD(_absorptionG)
	ZEN_REFLECT_FIELD(_absorptionB)
	ZEN_REFLECT_FIELD(_rippleScale)
	ZEN_REFLECT_FIELD(_rippleStrength)
	ZEN_REFLECT_FIELD(_foamBankWidth)
	ZEN_REFLECT_FIELD(_foamStrength)
ZEN_END_REFLECT(TerrainSplineComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(VolumetricCloudComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Volumetric Cloud")
	ZEN_REFLECT_FIELD(_coverageBias)
	ZEN_REFLECT_FIELD_SETTER(_coverageBias, SetCoverageBias)
	ZEN_REFLECT_FIELD(_coverageScale)
	ZEN_REFLECT_FIELD_SETTER(_coverageScale, SetCoverageScale)
	ZEN_REFLECT_FIELD(_typeBias)
	ZEN_REFLECT_FIELD_SETTER(_typeBias, SetTypeBias)
	ZEN_REFLECT_FIELD(_bottomTypeBias)
	ZEN_REFLECT_FIELD_SETTER(_bottomTypeBias, SetBottomTypeBias)
	ZEN_REFLECT_FIELD(_minHeight01)
	ZEN_REFLECT_FIELD(_maxHeight01)
	ZEN_REFLECT_FIELD(_heightVariation)
	ZEN_REFLECT_FIELD(_cirrusCoverage)
	ZEN_REFLECT_FIELD(_cirrusType)
	ZEN_REFLECT_FIELD(_evolutionSpeed)
	ZEN_REFLECT_FIELD(_windSpeedMps)
	ZEN_REFLECT_FIELD_SETTER(_windSpeedMps, SetWindSpeedMps)
	ZEN_REFLECT_FIELD(_windDirectionDeg)
	ZEN_REFLECT_FIELD_SETTER(_windDirectionDeg, SetWindDirectionDeg)
	ZEN_REFLECT_FIELD(_precipitation)
	ZEN_REFLECT_FIELD_SETTER(_precipitation, SetPrecipitation)
	ZEN_REFLECT_FIELD(_weatherBlendSeconds)
	ZEN_REFLECT_FIELD_SETTER(_weatherBlendSeconds, SetWeatherBlendSeconds)
	ZEN_REFLECT_FIELD(_layerMinKm)
	ZEN_REFLECT_FIELD(_layerMaxKm)
	ZEN_REFLECT_FIELD(_cirrusAltitudeKm)
	ZEN_REFLECT_FIELD(_ndfExtentKm)
	ZEN_REFLECT_FIELD(_cirrusScaleKm)
	ZEN_REFLECT_FIELD(_noiseScale)
	ZEN_REFLECT_FIELD(_hhfDistanceKm)
	ZEN_REFLECT_FIELD(_mipDistanceScale)
	ZEN_REFLECT_FIELD(_billowyScale)
	ZEN_REFLECT_FIELD(_extinction)
	ZEN_REFLECT_FIELD(_phaseForwardG)
	ZEN_REFLECT_FIELD(_phaseBackwardG)
	ZEN_REFLECT_FIELD(_phaseLobeMix)
	ZEN_REFLECT_FIELD(_msDepthPower)
	ZEN_REFLECT_FIELD(_msHeightPower)
	ZEN_REFLECT_FIELD(_lightEnergyScale)
	ZEN_REFLECT_FIELD(_ambientStrength)
	ZEN_REFLECT_FIELD(_groundAlbedo)
	ZEN_REFLECT_FIELD(_rainAbsorption)
	ZEN_REFLECT_FIELD(_ambientOcclusionScale)
	ZEN_REFLECT_FIELD(_msOctaves)
	ZEN_REFLECT_FIELD(_msAttenuation)
	ZEN_REFLECT_FIELD(_msContribution)
	ZEN_REFLECT_FIELD(_msEccentricity)
	ZEN_REFLECT_FIELD(_stepCountZenith)
	ZEN_REFLECT_FIELD(_stepCountHorizon)
	ZEN_REFLECT_FIELD(_lightSampleCount)
	ZEN_REFLECT_FIELD(_lightMarchKm)
	ZEN_REFLECT_FIELD(_maxMarchKm)
	ZEN_REFLECT_FIELD(_stepLodScale)
	ZEN_REFLECT_FIELD(_temporalBlend)
	ZEN_REFLECT_FIELD(_farFilterStartKm)
	ZEN_REFLECT_FIELD(_farFilterRangeKm)
	ZEN_REFLECT_FIELD(_farFilterStrength)
	ZEN_REFLECT_FIELD(_shadowEnabled)
	ZEN_REFLECT_FIELD(_shadowExtentKm)
	ZEN_REFLECT_FIELD(_shadowResolution)
ZEN_END_REFLECT(VolumetricCloudComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(VolumetricFogComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Volumetric Fog")
	ZEN_REFLECT_FIELD(_density)
	ZEN_REFLECT_FIELD_SETTER(_density, SetDensity)
	ZEN_REFLECT_FIELD(_albedoR)
	ZEN_REFLECT_FIELD(_albedoG)
	ZEN_REFLECT_FIELD(_albedoB)
	ZEN_REFLECT_FIELD(_anisotropy)
	ZEN_REFLECT_FIELD_SETTER(_anisotropy, SetAnisotropy)
	ZEN_REFLECT_FIELD(_baseHeight)
	ZEN_REFLECT_FIELD(_heightFalloff)
	ZEN_REFLECT_FIELD(_maxDistance)
	ZEN_REFLECT_FIELD(_sunScale)
	ZEN_REFLECT_FIELD(_ambientScale)
	ZEN_REFLECT_FIELD(_noiseScale)
	ZEN_REFLECT_FIELD(_noiseStrength)
	ZEN_REFLECT_FIELD(_windX)
	ZEN_REFLECT_FIELD(_windZ)
	ZEN_REFLECT_FIELD(_temporalBlend)
ZEN_END_REFLECT(VolumetricFogComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(WindComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Environment/Wind")
	ZEN_REFLECT_FIELD(_strength)
	ZEN_REFLECT_FIELD_SETTER(_strength, SetStrength)
	ZEN_REFLECT_FIELD(_speed)
	ZEN_REFLECT_FIELD_SETTER(_speed, SetSpeed)
	ZEN_REFLECT_FIELD(_gust)
	ZEN_REFLECT_FIELD_SETTER(_gust, SetGust)
ZEN_END_REFLECT(WindComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(RuntimeCurveKey)
	ZEN_REFLECT_FIELD(tick)
	ZEN_REFLECT_FIELD(value)
	ZEN_REFLECT_FIELD(tanIn)
	ZEN_REFLECT_FIELD(tanOut)
	ZEN_REFLECT_FIELD(interp)
	ZEN_REFLECT_FIELD(weightMode)
	ZEN_REFLECT_FIELD(tanInWeight)
	ZEN_REFLECT_FIELD(tanOutWeight)
	ZEN_REFLECT_FIELD(tangentMode)
ZEN_END_REFLECT(RuntimeCurveKey)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(RuntimeCurveChannel)
	ZEN_REFLECT_FIELD(preExtrapolation)
	ZEN_REFLECT_FIELD(postExtrapolation)
	ZEN_REFLECT_FIELD(keys)
ZEN_END_REFLECT(RuntimeCurveChannel)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(RuntimeFloatCurve)
	ZEN_REFLECT_FIELD(asset)
	ZEN_REFLECT_FIELD(rateNumerator)
	ZEN_REFLECT_FIELD(rateDenominator)
	ZEN_REFLECT_FIELD(channel)
ZEN_END_REFLECT(RuntimeFloatCurve)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(RuntimeVectorCurve)
	ZEN_REFLECT_FIELD(asset)
	ZEN_REFLECT_FIELD(rateNumerator)
	ZEN_REFLECT_FIELD(rateDenominator)
	ZEN_REFLECT_FIELD(x)
	ZEN_REFLECT_FIELD(y)
	ZEN_REFLECT_FIELD(z)
ZEN_END_REFLECT(RuntimeVectorCurve)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(RuntimeLinearColorCurve)
	ZEN_REFLECT_FIELD(asset)
	ZEN_REFLECT_FIELD(rateNumerator)
	ZEN_REFLECT_FIELD(rateDenominator)
	ZEN_REFLECT_FIELD(r)
	ZEN_REFLECT_FIELD(g)
	ZEN_REFLECT_FIELD(b)
	ZEN_REFLECT_FIELD(a)
ZEN_END_REFLECT(RuntimeLinearColorCurve)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EntityComponent)
ZEN_END_REFLECT(EntityComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TransformComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Transform")
	ZEN_REFLECT_FIELD_FLAGS(_translation, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_rotation, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_scale, ::zen::ReflectedFieldFlags::Keyable)
ZEN_END_REFLECT(TransformComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(WorldSubsystem)
ZEN_END_REFLECT(WorldSubsystem)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::SplinePointType, SplinePointType)
	ZEN_REFLECT_ENUM_VALUE(Auto)
	ZEN_REFLECT_ENUM_VALUE(Curve)
	ZEN_REFLECT_ENUM_VALUE(CurveBreak)
	ZEN_REFLECT_ENUM_VALUE(Linear)
	ZEN_REFLECT_ENUM_VALUE(Constant)
ZEN_END_REFLECT_ENUM(::zen::SplinePointType)

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(SplinePoint)
	ZEN_REFLECT_FIELD(position)
	ZEN_REFLECT_FIELD(arriveTangent)
	ZEN_REFLECT_FIELD(leaveTangent)
	ZEN_REFLECT_FIELD(type)
ZEN_END_REFLECT(SplinePoint)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EngineSubsystem)
ZEN_END_REFLECT(EngineSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(WorldTerrainGenerationAdoption)
	ZEN_REFLECT_SUPER(WorldSubsystem)
ZEN_END_REFLECT(WorldTerrainGenerationAdoption)
}
