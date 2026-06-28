#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/Vector3.h>
#include <optional>

namespace zen
{
	struct RenderMeshData; // ZnMeshCook/RenderMesh.h(cooked CPU payload)

	/**
	* runtime のメッシュ資産(Asset 層)。identity(Guid)+ ローカル bounds + per-asset の render resource
	* (`StaticMeshRenderResource`)を束ねる。UE の `UStaticMesh` 相当。アプリ/合成ルートが扱う単位。
	*
	* - 直列化形(Payload)は `RenderMeshData`/`.znasset`(Asset 自体は GPU を持つので直列化しない)。
	* - move-only(render resource を所有)。GPU 解放は `Destroy(device)`(device 破棄前に呼ぶ)。
	* - クラスは dll-export せず(非export な StaticMeshRenderResource を内包=C4275 回避)、
	*   越境する Load/FromData/Destroy のみ ZNENGINE_API で export する。
	*/
	class StaticMeshAsset final
	{
	public:
		StaticMeshAsset() = default;
		StaticMeshAsset(StaticMeshAsset&&) noexcept = default;
		StaticMeshAsset& operator=(StaticMeshAsset&&) noexcept = default;
		StaticMeshAsset(const StaticMeshAsset&) = delete;
		StaticMeshAsset& operator=(const StaticMeshAsset&) = delete;

		/** `.znasset` をロードして render resource を生成する(暫定ローダ。最終形は AssetManager 経由)。失敗で nullopt。 */
		[[nodiscard]] ZNENGINE_API static std::optional<StaticMeshAsset> Load(rhi::Device& device, const char8_t* path);

		/** in-memory の cooked データから生成する(cube fallback 等)。 */
		[[nodiscard]] ZNENGINE_API static StaticMeshAsset FromData(rhi::Device& device, const RenderMeshData& data, const Guid& sourceGuid);

		ZNENGINE_API void Destroy(rhi::Device& device);

		[[nodiscard]] const StaticMeshRenderResource& RenderResource() const { return _renderResource; }
		[[nodiscard]] const Guid& SourceGuid() const { return _sourceGuid; }
		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

	private:
		Guid _sourceGuid{};
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		StaticMeshRenderResource _renderResource{};
	};
}
