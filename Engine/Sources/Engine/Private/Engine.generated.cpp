// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Assets/Products/SequenceProduct.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/FogVolumeComponent.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>
#include <ZnEngine/Components/FoliageScatterComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/VolumetricCloudComponent.h>
#include <ZnEngine/Components/VolumetricFogComponent.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Subsystems/EngineSubsystem.h>

static_assert(sizeof(::zen::MaterialProductParameter) == 32, "product layout drift: MaterialProductParameter");
static_assert(alignof(::zen::MaterialProductParameter) == 8, "product layout drift: MaterialProductParameter");
static_assert(offsetof(::zen::MaterialProductParameter, parameterId) == 0, "product layout drift: MaterialProductParameter.parameterId");
static_assert(offsetof(::zen::MaterialProductParameter, name) == 16, "product layout drift: MaterialProductParameter.name");
static_assert(offsetof(::zen::MaterialProductParameter, offsetInBlock) == 24, "product layout drift: MaterialProductParameter.offsetInBlock");
static_assert(offsetof(::zen::MaterialProductParameter, componentCount) == 28, "product layout drift: MaterialProductParameter.componentCount");

static_assert(sizeof(::zen::MaterialProductTexture) == 56, "product layout drift: MaterialProductTexture");
static_assert(alignof(::zen::MaterialProductTexture) == 8, "product layout drift: MaterialProductTexture");
static_assert(offsetof(::zen::MaterialProductTexture, offsetInBlock) == 0, "product layout drift: MaterialProductTexture.offsetInBlock");
static_assert(offsetof(::zen::MaterialProductTexture, texture) == 8, "product layout drift: MaterialProductTexture.texture");
static_assert(offsetof(::zen::MaterialProductTexture, parameterId) == 24, "product layout drift: MaterialProductTexture.parameterId");
static_assert(offsetof(::zen::MaterialProductTexture, name) == 40, "product layout drift: MaterialProductTexture.name");
static_assert(offsetof(::zen::MaterialProductTexture, addressOverride) == 48, "product layout drift: MaterialProductTexture.addressOverride");

static_assert(sizeof(::zen::MaterialProduct) == 68, "product layout drift: MaterialProduct");
static_assert(alignof(::zen::MaterialProduct) == 4, "product layout drift: MaterialProduct");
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

static_assert(sizeof(::zen::PrefabProduct) == 8, "product layout drift: PrefabProduct");
static_assert(alignof(::zen::PrefabProduct) == 4, "product layout drift: PrefabProduct");
static_assert(offsetof(::zen::PrefabProduct, entities) == 0, "product layout drift: PrefabProduct.entities");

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

static_assert(sizeof(::zen::UiLayoutProduct) == 8, "product layout drift: UiLayoutProduct");
static_assert(alignof(::zen::UiLayoutProduct) == 4, "product layout drift: UiLayoutProduct");
static_assert(offsetof(::zen::UiLayoutProduct, markup) == 0, "product layout drift: UiLayoutProduct.markup");

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(AnimationComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_FIELD(_clip)
	ZEN_REFLECT_FIELD(_rate)
	ZEN_REFLECT_FIELD(_loop)
	ZEN_REFLECT_FIELD(_playing)
	ZEN_REFLECT_FIELD(_applyRootMotion)
ZEN_END_REFLECT(AnimationComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(BoxColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_FIELD(_halfExtents)
ZEN_END_REFLECT(BoxColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(CameraComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD_FLAGS(_fieldOfView, ::zen::ReflectedFieldFlags::Keyable)
ZEN_END_REFLECT(CameraComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(CapsuleColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD(_halfHeight)
ZEN_END_REFLECT(CapsuleColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(CharacterControllerComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD(_halfHeight)
	ZEN_REFLECT_FIELD(_maxSlopeDegrees)
	ZEN_REFLECT_FIELD(_massKg)
ZEN_END_REFLECT(CharacterControllerComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ColliderComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
ZEN_END_REFLECT(ColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(DecalComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_albedo)
	ZEN_REFLECT_FIELD(_normal)
	ZEN_REFLECT_FIELD(_orm)
	ZEN_REFLECT_FIELD(_extents)
	ZEN_REFLECT_FIELD(_tint)
	ZEN_REFLECT_FIELD(_opacity)
	ZEN_REFLECT_FIELD(_edgeFade)
	ZEN_REFLECT_FIELD(_angleFadeStart)
	ZEN_REFLECT_FIELD(_angleFadeEnd)
	ZEN_REFLECT_FIELD(_sortOrder)
ZEN_END_REFLECT(DecalComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(DirectionalLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
ZEN_END_REFLECT(DirectionalLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(FogVolumeComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_density)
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
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD(_instanceData)
	ZEN_REFLECT_FIELD(_cullDistance)
	ZEN_REFLECT_FIELD(_fadeWidth)
	ZEN_REFLECT_FIELD(_windStrengthScale)
	ZEN_REFLECT_FIELD(_windSpeedScale)
	ZEN_REFLECT_FIELD(_impostorDistance)
	ZEN_REFLECT_FIELD(_impostorFadeWidth)
ZEN_END_REFLECT(FoliagePaintedComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(FoliageScatterComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD(_density)
	ZEN_REFLECT_FIELD(_seed)
	ZEN_REFLECT_FIELD(_minScale)
	ZEN_REFLECT_FIELD(_maxScale)
	ZEN_REFLECT_FIELD(_randomYaw)
	ZEN_REFLECT_FIELD(_alignToTerrain)
	ZEN_REFLECT_FIELD(_slopeLimitDegrees)
	ZEN_REFLECT_FIELD(_sinkDepth)
	ZEN_REFLECT_FIELD(_maxInstances)
	ZEN_REFLECT_FIELD(_densityMap)
	ZEN_REFLECT_FIELD(_cullDistance)
	ZEN_REFLECT_FIELD(_fadeWidth)
	ZEN_REFLECT_FIELD(_generationRadius)
	ZEN_REFLECT_FIELD(_windStrengthScale)
	ZEN_REFLECT_FIELD(_windSpeedScale)
	ZEN_REFLECT_FIELD(_impostorDistance)
	ZEN_REFLECT_FIELD(_impostorFadeWidth)
ZEN_END_REFLECT(FoliageScatterComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(LightComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD_FLAGS(_color, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_intensity, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_castShadows, ::zen::ReflectedFieldFlags::Keyable)
ZEN_END_REFLECT(LightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MeshComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_overrideMaterials)
ZEN_END_REFLECT(MeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(OceanComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_windSpeed)
	ZEN_REFLECT_FIELD(_windDirectionDegrees)
	ZEN_REFLECT_FIELD(_fetchKm)
	ZEN_REFLECT_FIELD(_swell)
	ZEN_REFLECT_FIELD(_swellWavelengthMeters)
	ZEN_REFLECT_FIELD(_swellDirectionOffsetDegrees)
	ZEN_REFLECT_FIELD(_amplitude)
	ZEN_REFLECT_FIELD(_choppiness)
	ZEN_REFLECT_FIELD(_patchLengthMeters)
	ZEN_REFLECT_FIELD(_resolution)
	ZEN_REFLECT_FIELD(_seed)
	ZEN_REFLECT_FIELD(_foamThreshold)
	ZEN_REFLECT_FIELD(_lodDistanceScale)
	ZEN_REFLECT_FIELD(_deepColorR)
	ZEN_REFLECT_FIELD(_deepColorG)
	ZEN_REFLECT_FIELD(_deepColorB)
	ZEN_REFLECT_FIELD(_roughness)
	ZEN_REFLECT_FIELD(_foamRoughness)
	ZEN_REFLECT_FIELD(_windPreset)
	ZEN_REFLECT_FIELD(_material)
ZEN_END_REFLECT(OceanComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PointLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_FIELD_FLAGS(_attenuationRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_sourceRadius, ::zen::ReflectedFieldFlags::Keyable)
ZEN_END_REFLECT(PointLightComponent)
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
	ZEN_REFLECT_FIELD(_shape)
	ZEN_REFLECT_FIELD(_influenceRadius)
	ZEN_REFLECT_FIELD(_boxExtents)
	ZEN_REFLECT_FIELD(_transitionDistance)
	ZEN_REFLECT_FIELD(_brightness)
	ZEN_REFLECT_FIELD(_captureOffset)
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
	ZEN_REFLECT_FIELD(_motionType)
	ZEN_REFLECT_FIELD(_massKg)
	ZEN_REFLECT_FIELD(_friction)
	ZEN_REFLECT_FIELD(_restitution)
ZEN_END_REFLECT(RigidBodyComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ScriptComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
ZEN_END_REFLECT(ScriptComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SkinnedMeshComponent)
	ZEN_REFLECT_SUPER(MeshComponent)
	ZEN_REFLECT_FIELD(_mesh)
ZEN_END_REFLECT(SkinnedMeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SkyAtmosphereComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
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
ZEN_BEGIN_REFLECT_CLASS(SphereColliderComponent)
	ZEN_REFLECT_SUPER(ColliderComponent)
	ZEN_REFLECT_FIELD(_radius)
ZEN_END_REFLECT(SphereColliderComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SpotLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_FIELD_FLAGS(_attenuationRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_sourceRadius, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_innerConeAngle, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_FLAGS(_outerConeAngle, ::zen::ReflectedFieldFlags::Keyable)
ZEN_END_REFLECT(SpotLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(StaticMeshComponent)
	ZEN_REFLECT_SUPER(MeshComponent)
	ZEN_REFLECT_FIELD(_mesh)
	ZEN_REFLECT_FIELD(_collisionEnabled)
ZEN_END_REFLECT(StaticMeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TerrainComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_terrain)
	ZEN_REFLECT_FIELD(_collisionEnabled)
	ZEN_REFLECT_FIELD(_lodDistanceScale)
ZEN_END_REFLECT(TerrainComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(VolumetricCloudComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_FIELD(_coverageBias)
	ZEN_REFLECT_FIELD(_coverageScale)
	ZEN_REFLECT_FIELD(_typeBias)
	ZEN_REFLECT_FIELD(_bottomTypeBias)
	ZEN_REFLECT_FIELD(_minHeight01)
	ZEN_REFLECT_FIELD(_maxHeight01)
	ZEN_REFLECT_FIELD(_heightVariation)
	ZEN_REFLECT_FIELD(_cirrusCoverage)
	ZEN_REFLECT_FIELD(_cirrusType)
	ZEN_REFLECT_FIELD(_evolutionSpeed)
	ZEN_REFLECT_FIELD(_windSpeedMps)
	ZEN_REFLECT_FIELD(_windDirectionDeg)
	ZEN_REFLECT_FIELD(_precipitation)
	ZEN_REFLECT_FIELD(_weatherBlendSeconds)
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
	ZEN_REFLECT_FIELD(_density)
	ZEN_REFLECT_FIELD(_albedoR)
	ZEN_REFLECT_FIELD(_albedoG)
	ZEN_REFLECT_FIELD(_albedoB)
	ZEN_REFLECT_FIELD(_anisotropy)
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
ZEN_BEGIN_REFLECT_CLASS(EntityComponent)
ZEN_END_REFLECT(EntityComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TransformComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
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

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EngineSubsystem)
ZEN_END_REFLECT(EngineSubsystem)
}
