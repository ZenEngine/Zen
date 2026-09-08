#include "BinderCommon.h"
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/VolumetricCloudComponent.h>
#include <ZnEngine/Components/VolumetricFogComponent.h>
#include <ZnEngine/Components/FogVolumeComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Components/FoliageScatterComponent.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>

namespace zen
{
	void RegisterEngineComponentRenderBinders()
	{
		ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		registry.Register(StaticMeshComponent::StaticTypeInfo(), &CreateStaticMeshRenderBinder);
		registry.Register(SkinnedMeshComponent::StaticTypeInfo(), &CreateSkinnedMeshRenderBinder);
		registry.Register(LightComponent::StaticTypeInfo(), &CreateLightRenderBinder); // Point/Spot/Directional を基底で受ける
		registry.Register(SkyAtmosphereComponent::StaticTypeInfo(), &CreateSkyAtmosphereRenderBinder);
		registry.Register(VolumetricCloudComponent::StaticTypeInfo(), &CreateVolumetricCloudsRenderBinder);
		registry.Register(VolumetricFogComponent::StaticTypeInfo(), &CreateVolumetricFogRenderBinder);
		registry.Register(FogVolumeComponent::StaticTypeInfo(), &CreateFogVolumeRenderBinder);
		registry.Register(ReflectionProbeComponent::StaticTypeInfo(), &CreateReflectionProbeRenderBinder);
		registry.Register(DecalComponent::StaticTypeInfo(), &CreateDecalRenderBinder);
		registry.Register(TerrainComponent::StaticTypeInfo(), &CreateTerrainRenderBinder);
		registry.Register(OceanComponent::StaticTypeInfo(), &CreateOceanRenderBinder);
		registry.Register(FoliageScatterComponent::StaticTypeInfo(), &CreateFoliageScatterRenderBinder); // 植生散布(Foliage.md M7)
		registry.Register(FoliagePaintedComponent::StaticTypeInfo(), &CreateFoliagePaintedRenderBinder); // ペイント植生(同経路)
	}
}
