#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/Vector3.h>
#include <memory>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	struct RenderMeshData;  // ZnMeshCook/RenderMesh.h(cooked CPU payload)

	/**
	* runtime のメッシュ資産(Resource 層)。identity(基底 Guid)+ ローカル bounds + per-asset の render resource
	* (`StaticMeshRenderResource`)を束ねる。UE の `UStaticMesh` 相当。
	*
	* 汎用 Load 経路に対応: `Serialize` が `.znasset`(cooked `RenderMeshData`=独自 BinaryReader 形式)を CPU へ
	* 復号(device 非依存・pimpl `_pendingMesh` に保持)、`PostLoad` が GPU render resource を生成する。手続き生成は
	* `FromData`(device で即 GPU 化)。`RenderMeshData` は前方宣言のまま公開ヘッダに実体を出さない(private 境界維持)
	* ため、フェーズ間の保持は `unique_ptr<RenderMeshData>`(特殊メンバは .cpp で out-of-line)。
	* クラスは dll-export せず(非export な StaticMeshRenderResource を内包=C4275 回避)、越境メソッドのみ ZNENGINE_API。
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

		/** in-memory の cooked データから生成する(cube fallback 等・device で即 GPU 化)。 */
		[[nodiscard]] ZNENGINE_API static ResStaticMesh FromData(rhi::Device& device, GpuUploadManager& uploads, const RenderMeshData& data, const Guid& sourceGuid);

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked `.znasset`(`RenderMeshData`)を CPU へ復号する(device 非依存)。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** 復号済み CPU データから GPU render resource を生成し、CPU 側は解放する。 */
		ZNENGINE_API void PostLoad(const ResourceInitContext& ctx) override;

		ZNENGINE_API void Destroy(rhi::Device& device) override;

		[[nodiscard]] const StaticMeshRenderResource& RenderResource() const { return _renderResource; }
		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

	private:
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		std::unique_ptr<RenderMeshData> _pendingMesh{}; // Serialize→PostLoad 間だけ保持(PostLoad で GPU 化後に reset)。
		StaticMeshRenderResource _renderResource{};
	};
}
