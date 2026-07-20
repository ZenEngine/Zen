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
	struct RenderMeshData; // ZnMeshCook/RenderMesh.h(cooked CPU payload)

	/**
	* runtime のメッシュ資産(Resource 層)。identity(基底 Guid)+ ローカル bounds + **CPU データ
	* (cooked `RenderMeshData`)のみ**を持つ。GPU 実体(頂点/インデックスバッファ)はここでは作らない —
	* Guid→GPU 実体の対応はブリッジ層(RenderIntegration の MeshRenderCache)が持つ(Engine は
	* Renderer を知らない。O3DE の ModelAsset/Model 分離と同形)。
	*
	* `Serialize` が `.znasset`(cooked `RenderMeshData`=独自 BinaryReader 形式)を CPU へ復号し保持する。
	* `RenderMeshData` は前方宣言のまま公開ヘッダに実体を出さない(private 境界維持)ため
	* `unique_ptr<RenderMeshData>`(特殊メンバは .cpp で out-of-line)。
	*/
	class ResStaticMesh final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C# `[AssetType(0x4853544Du)]` と一致。 */
		static constexpr uint32_t kTypeId{ 0x4853544Du };

		ZNENGINE_API ResStaticMesh();
		ZNENGINE_API ~ResStaticMesh() override;
		ZNENGINE_API ResStaticMesh(ResStaticMesh&&) noexcept;
		ZNENGINE_API ResStaticMesh& operator=(ResStaticMesh&&) noexcept;
		ResStaticMesh(const ResStaticMesh&) = delete;
		ResStaticMesh& operator=(const ResStaticMesh&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked `.znasset`(`RenderMeshData`)を CPU へ復号する(device 非依存)。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** 復号済み CPU データ(未ロード/復号失敗は null)。GPU 化はブリッジ層(MeshRenderCache)が行う。 */
		[[nodiscard]] const RenderMeshData* MeshData() const noexcept { return _mesh.get(); }

		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

		/**
		* slot 順の既定マテリアル(ヘッダ RegistryMeta.MaterialSlots 由来。未指定 slot は無効 id)。
		* コンポーネント側の上書き(OverrideMaterials)が無い slot に使う。参照先のロード自体は
		* ヘッダ ImportMap(Hard)の fan-out が担うため、ここは対応表だけ持つ。
		*/
		[[nodiscard]] const std::vector<AssetId>& DefaultMaterials() const noexcept { return _defaultMaterials; }

	private:
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		std::vector<AssetId> _defaultMaterials{};
		std::unique_ptr<RenderMeshData> _mesh{}; // 復号済み CPU データ(保持。GPU 化はブリッジ層)
	};
}
