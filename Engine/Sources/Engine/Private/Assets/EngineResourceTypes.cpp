#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResUiLayout.h>

namespace zen
{
	void RegisterEngineResourceTypes(ResourceManager& resources)
	{
		resources.RegisterResourceType<ResMaterial>();
		resources.RegisterResourceType<ResTexture>();
		resources.RegisterResourceType<ResStaticMesh>();
		resources.RegisterResourceType<ResUiLayout>();
		resources.RegisterResourceType<ResPrefab>();
	}
}
