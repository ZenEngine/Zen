#pragma once
#include "MeshComponent.h"
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h> // TResourcePtr<ResSkinnedMesh> は kTypeId/基底に完全型が要る

namespace zen
{
	/**
	* スキンメッシュ描画コンポーネント。参照はメッシュ 1 本のみ — アニメ骨格(ResSkeleton)は
	* メッシュ側の skeletonGuid から解決する(冗長参照を持たせない)。ポーズ供給は
	* AnimationComponent + WorldAnimationAttachment(未添付ならバインドポーズ相当で描画)。
	*/
	ZNCLASS(AddComponentMenu = "Rendering/Mesh/Skinned Mesh")
	class ZNENGINE_API SkinnedMeshComponent : public MeshComponent
	{
		ZEN_REFLECT_BODY()
	public:

		[[nodiscard]] const TResourcePtr<ResSkinnedMesh>& Mesh() const noexcept { return _mesh; }
		void SetMesh(TResourcePtr<ResSkinnedMesh> mesh) noexcept { _mesh = mesh; MarkChanged(); }

	private:
		ZNPROPERTY()
		TResourcePtr<ResSkinnedMesh> _mesh{ nullptr };
	};
}
