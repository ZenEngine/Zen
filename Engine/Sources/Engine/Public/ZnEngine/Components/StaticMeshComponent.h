#pragma once
#include "MeshComponent.h"
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr<ResStaticMesh> は kTypeId/基底に完全型が要る

namespace zen
{
	ZNCLASS()
	class ZNENGINE_API StaticMeshComponent : public MeshComponent
	{
		ZEN_REFLECT_BODY()
	public:

		/** メッシュ参照(Guid + 解決済みポインタ)。描画収集が lazy 解決の結果を書き戻すため可変参照も公開。 */
		[[nodiscard]] const TResourcePtr<ResStaticMesh>& Mesh() const noexcept { return _mesh; }
		void SetMesh(TResourcePtr<ResStaticMesh> mesh) noexcept { _mesh = mesh; MarkChanged(); }

		/**
		* メッシュ内包コリジョンの有効/無効。有効ならこのメッシュのコリジョン(cooked 凸包、無ければ
		* トライメッシュ=Static 限定)で剛体が作られる(明示の Collider コンポーネントがあればそちらが勝つ)。
		*/
		[[nodiscard]] bool IsCollisionEnabled() const noexcept { return _collisionEnabled; }
		void SetCollisionEnabled(bool enabled) noexcept { _collisionEnabled = enabled; MarkChanged(); }

	private:
		ZNPROPERTY()
		TResourcePtr<ResStaticMesh> _mesh{ nullptr };

		ZNPROPERTY()
		bool _collisionEnabled{ true };
	};
}