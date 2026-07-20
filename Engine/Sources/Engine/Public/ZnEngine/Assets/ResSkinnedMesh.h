#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/AssetId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/Vector3.h>
#include <memory>
#include <vector>

namespace zen
{
	struct SkinnedRenderMeshData; // ZnMeshCook/SkinnedMesh.h(cooked CPU payload)

	/**
	* runtime のスキンメッシュ資産(Resource 層)。ResStaticMesh と同形で、CPU データ
	* (cooked `SkinnedRenderMeshData` = RenderMeshData+SkinBinding)のみを持つ。
	* GPU 実体(頂点/ウェイトバッファ・スキン済みキャッシュ)はブリッジ層(SkinnedMeshRenderCache)。
	*/
	class ResSkinnedMesh final : public Resource
	{
	public:
		/** wire 型 ID('MSKN')。C# `[AssetType(0x4E4B534Du)]` と一致。 */
		static constexpr uint32_t kTypeId{ 0x4E4B534Du };

		ZNENGINE_API ResSkinnedMesh();
		ZNENGINE_API ~ResSkinnedMesh() override;
		ZNENGINE_API ResSkinnedMesh(ResSkinnedMesh&&) noexcept;
		ZNENGINE_API ResSkinnedMesh& operator=(ResSkinnedMesh&&) noexcept;
		ResSkinnedMesh(const ResSkinnedMesh&) = delete;
		ResSkinnedMesh& operator=(const ResSkinnedMesh&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** 復号済み CPU データ(未ロード/失敗は null)。 */
		[[nodiscard]] const SkinnedRenderMeshData* MeshData() const noexcept { return _mesh.get(); }

		/** 参照するアニメ骨格(SkinBinding の結合先)。 */
		[[nodiscard]] const Guid& SkeletonGuid() const noexcept { return _skeletonGuid; }

		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

		/** slot 順の既定マテリアル(product 由来=永続 Materials 順。上書きが無い slot に使う)。 */
		[[nodiscard]] const std::vector<AssetId>& DefaultMaterials() const noexcept { return _defaultMaterials; }

	private:
		Guid _skeletonGuid{};
		std::vector<AssetId> _defaultMaterials{};
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		std::unique_ptr<SkinnedRenderMeshData> _mesh{};
	};
}
