#include "BinderCommon.h"
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/SkyLightComponent.h>
#include <ZnEngine/Components/VolumetricCloudComponent.h>
#include <ZnEngine/Components/VolumetricFogComponent.h>
#include <ZnEngine/Components/WindComponent.h>
#include <ZnEngine/Components/FogVolumeComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/GroomComponent.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Components/FoliageScatterComponent.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Components/PlacedInstancesComponent.h>
#include <ZnEngine/Components/BiomeComponent.h>
#include <ZnEngine/Components/PostProcessVolume.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>

namespace zen
{
	void RegisterEngineComponentRenderBinders()
	{
		ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		registry.Register(StaticMeshComponent::StaticTypeInfo(), &CreateStaticMeshRenderBinder);
		registry.Register(SkinnedMeshComponent::StaticTypeInfo(), &CreateSkinnedMeshRenderBinder);
		registry.Register(LightComponent::StaticTypeInfo(), &CreateLightRenderBinder); // Point/Spot/Directional を基底で受ける
		registry.Register(SkyAtmosphereComponent::StaticTypeInfo(), &CreateSkyAtmosphereRenderBinder);
		registry.Register(SkyLightComponent::StaticTypeInfo(), &CreateSkyLightRenderBinder); // 空の環境光の強さ(SkyLight.md)
		registry.Register(WindComponent::StaticTypeInfo(), &CreateWindRenderBinder); // 場面の風(植生の揺れ。Foliage.md M4)
		registry.Register(VolumetricCloudComponent::StaticTypeInfo(), &CreateVolumetricCloudsRenderBinder);
		registry.Register(VolumetricFogComponent::StaticTypeInfo(), &CreateVolumetricFogRenderBinder);
		registry.Register(FogVolumeComponent::StaticTypeInfo(), &CreateFogVolumeRenderBinder);
		registry.Register(ReflectionProbeComponent::StaticTypeInfo(), &CreateReflectionProbeRenderBinder);
		registry.Register(DecalComponent::StaticTypeInfo(), &CreateDecalRenderBinder);
		registry.Register(GroomComponent::StaticTypeInfo(), &CreateGroomRenderBinder);
		registry.Register(EffectComponent::StaticTypeInfo(), &CreateEffectRenderBinder); // GPU パーティクル(EffectSystem.md §7)
		registry.Register(TerrainComponent::StaticTypeInfo(), &CreateTerrainRenderBinder);
		registry.Register(OceanComponent::StaticTypeInfo(), &CreateOceanRenderBinder);
		registry.Register(TerrainSplineComponent::StaticTypeInfo(), &CreateRiverRenderBinder); // 川の水面(TerrainSplineComponent River。River.md)
		registry.Register(FoliageScatterComponent::StaticTypeInfo(), &CreateFoliageScatterRenderBinder); // 植生散布(Foliage.md M7)
		registry.Register(FoliagePaintedComponent::StaticTypeInfo(), &CreateFoliagePaintedRenderBinder); // ペイント植生(同経路)
		registry.Register(PlacedInstancesComponent::StaticTypeInfo(), &CreatePlacedInstancesRenderBinder); // 焼き込み配置(ProceduralLandscape.md §6.6。同経路の 16B レコードモード)
		registry.Register(BiomeComponent::StaticTypeInfo(), &CreateBiomeRuntimeRenderBinder); // 実行時生成(§7 Runtime tier。同経路の viability モード)
		// ポストプロセス(PostProcessRegistry.md §6): Volume / カメラ / Effect(基底で受ける = 派生とプラグインの Effect も同じ)
		registry.Register(PostProcessVolume::StaticTypeInfo(), &CreatePostProcessVolumeRenderBinder);
		registry.Register(CameraComponent::StaticTypeInfo(), &CreatePostProcessCameraRenderBinder);
		registry.Register(PostProcessEffectComponent::StaticTypeInfo(), &CreatePostProcessEffectRenderBinder);
	}
}
