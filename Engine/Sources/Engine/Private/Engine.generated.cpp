// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Subsystems/EngineSubsystem.h>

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
	ZEN_REFLECT_FIELD(_color)
	ZEN_REFLECT_FIELD(_intensity)
	ZEN_REFLECT_FIELD(_castShadows)
ZEN_END_REFLECT(LightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MeshComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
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

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ReflectionProbeComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
ZEN_END_REFLECT(ReflectionProbeComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ScriptComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
ZEN_END_REFLECT(ScriptComponent)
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
ZEN_BEGIN_REFLECT_CLASS(EngineSubsystem)
ZEN_END_REFLECT(EngineSubsystem)
}
