// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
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

static_assert(sizeof(::zen::MaterialProduct) == 64, "product layout drift: MaterialProduct");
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

static_assert(sizeof(::zen::PrefabProduct) == 8, "product layout drift: PrefabProduct");
static_assert(alignof(::zen::PrefabProduct) == 4, "product layout drift: PrefabProduct");
static_assert(offsetof(::zen::PrefabProduct, entities) == 0, "product layout drift: PrefabProduct.entities");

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
	ZEN_REFLECT_FIELD(_fieldOfView)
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
ZEN_BEGIN_REFLECT_CLASS(LightComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_FIELD(_color)
	ZEN_REFLECT_FIELD(_intensity)
	ZEN_REFLECT_FIELD(_castShadows)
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
ZEN_BEGIN_REFLECT_CLASS(PointLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_FIELD(_attenuationRadius)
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
	ZEN_REFLECT_FIELD(_attenuationRadius)
	ZEN_REFLECT_FIELD(_innerConeAngle)
	ZEN_REFLECT_FIELD(_outerConeAngle)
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
ZEN_BEGIN_REFLECT_CLASS(EntityComponent)
ZEN_END_REFLECT(EntityComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TransformComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_FIELD(_translation)
	ZEN_REFLECT_FIELD(_rotation)
	ZEN_REFLECT_FIELD(_scale)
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
