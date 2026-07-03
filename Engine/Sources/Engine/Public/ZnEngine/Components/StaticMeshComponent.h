#pragma once
#include "MeshComponent.h"
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr<ResStaticMesh> は kTypeId/基底に完全型が要る

namespace zen
{
	ZNCLASS()
	class StaticMeshComponent : public MeshComponent
	{
		ZEN_REFLECT_BODY();
	public:

	private:
		ZNPROPERTY()
		TResourcePtr<ResStaticMesh> _mesh{ nullptr };
	};
}