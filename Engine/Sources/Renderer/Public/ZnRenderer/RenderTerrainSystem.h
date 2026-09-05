#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	class MaterialSystem;

	/**
	* 地形 GPU 実体の **renderer 側ランタイム所有者**(RenderMeshSystem と同形。プロセスで 1 個・全シーン共有)。
	* hot-reload: 新世代は新キー、旧世代は Invalidate → DrainRetired(フレーム末)で実破棄。
	*/
	class ZNRENDERER_API RenderTerrainSystem final
	{
	public:
		RenderTerrainSystem(rhi::Device& device, GpuUploadManager& uploads, MaterialSystem& materials);
		~RenderTerrainSystem();

		RenderTerrainSystem(const RenderTerrainSystem&) = delete;
		RenderTerrainSystem& operator=(const RenderTerrainSystem&) = delete;

		/** view から GPU 実体を解決する(常駐済みキーは既存)。生成失敗は nullptr(キャッシュしない)。 */
		[[nodiscard]] const TerrainRenderResource* Resolve(const RenderAssetKey& key, const TerrainRenderView& view);

		/** 常駐済みならその実体(生成しない)。 */
		[[nodiscard]] const TerrainRenderResource* Find(const RenderAssetKey& key) const noexcept;

		bool Invalidate(const Guid& id);
		void DrainRetired();

		[[nodiscard]] size_t Count() const noexcept { return _terrains.size(); }

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialSystem& _materials;
		std::unordered_map<RenderAssetKey, std::unique_ptr<TerrainRenderResource>, RenderAssetKeyHash> _terrains{};
		std::vector<std::unique_ptr<TerrainRenderResource>> _retired{};
	};
}
