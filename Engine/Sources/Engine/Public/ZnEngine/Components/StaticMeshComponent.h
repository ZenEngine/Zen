#pragma once
#include "MeshComponent.h"
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr<ResStaticMesh> は kTypeId/基底に完全型が要る

namespace zen
{
	ZNCLASS(AddComponentMenu = "Rendering/Mesh/Static Mesh")
	class ZNENGINE_API StaticMeshComponent : public MeshComponent
	{
		ZEN_REFLECT_BODY()
	public:

		/** メッシュ参照(Guid + 解決済みポインタ)。描画収集が lazy 解決の結果を書き戻すため可変参照も公開。 */
		[[nodiscard]] const TResourcePtr<ResStaticMesh>& Mesh() const noexcept { return _mesh; }
		void SetMesh(TResourcePtr<ResStaticMesh> mesh) noexcept { _mesh = mesh; MarkChanged(); }

		// 旧 _collisionEnabled(bool・既定 true)は削除(Collision.md D4/§3-6)。当たり判定は明示の
		// MeshColliderComponent が担う。旧データはエディタのロード時移行(true → MeshCollider を生やす /
		// false → 何も生やさない)で読み替える。描画コンポーネントは物理を知らない。

	private:
		ZNPROPERTY()
		TResourcePtr<ResStaticMesh> _mesh{ nullptr };
	};
}