#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResAnimBlendSpace.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResBiome.h>
#include <ZnEngine/Assets/ResCurve.h>
#include <ZnEngine/Assets/ResGroom.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResMaterialParameterCollection.h>
#include <ZnEngine/Assets/ResPlacedInstances.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResProjectSettings.h>
#include <ZnEngine/Assets/ResScriptData.h>
#include <ZnEngine/Assets/ResSequence.h>
#include <ZnEngine/Assets/ResLevel.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResSubsurfaceProfile.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnEngine/Assets/ResUiLayout.h>

namespace zen
{
	void RegisterEngineResourceTypes(ResourceManager& resources)
	{
		resources.RegisterResourceType<ResMaterial>();
		resources.RegisterResourceType<ResMaterialParameterCollection>();
		resources.RegisterResourceType<ResSubsurfaceProfile>();
		resources.RegisterResourceType<ResGroom>();
		resources.RegisterResourceType<ResTexture>();
		resources.RegisterResourceType<ResTextureCube>();
		resources.RegisterResourceType<ResStaticMesh>();
		resources.RegisterResourceType<ResSkinnedMesh>();
		resources.RegisterResourceType<ResSkeleton>();
		resources.RegisterResourceType<ResAnimClip>();
		resources.RegisterResourceType<ResAnimBlendSpace>();
		resources.RegisterResourceType<ResUiLayout>();
		resources.RegisterResourceType<ResPrefab>();
		resources.RegisterResourceType<ResLevel>();
		resources.RegisterResourceType<ResTerrain>();
		resources.RegisterResourceType<ResPlacedInstances>();
		resources.RegisterResourceType<ResBiome>();
		resources.RegisterResourceType<ResInputMappingContext>();
		resources.RegisterResourceType<ResCurveFloat>();
		resources.RegisterResourceType<ResCurveVector>();
		resources.RegisterResourceType<ResCurveLinearColor>();
		resources.RegisterResourceType<ResSequence>();
		resources.RegisterResourceType<ResEffect>();
		resources.RegisterResourceType<ResScriptData>();
		resources.RegisterResourceType<ResProjectSettings>();
	}
}
