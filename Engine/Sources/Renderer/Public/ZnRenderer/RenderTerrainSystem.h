#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Functional/InplaceFunction.h>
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

		/**
		* id の全世代を retire へ移す(実破棄は DrainRetired)。移す前に**全 retire リスナー**へ通知する =
		* 全シーンの保持者(TerrainFeature インスタンス / 編集セッション / 侵食ベイク)が生ポインタを手放す。
		* 本システムはプロセス 1 個・全シーン共有なので、無効化を起こしたシーン以外の保持者もここで落とす。
		*/
		bool Invalidate(const Guid& id);
		void DrainRetired();

		/** retire 直前通知(resource はまだ生きている。通知内で Invalidate/Resolve を呼ばないこと)。 */
		using RetireListener = InplaceFunction<void(const TerrainRenderResource&), 32>;
		[[nodiscard]] uint32_t AddRetireListener(RetireListener listener);
		void RemoveRetireListener(uint32_t token);

		[[nodiscard]] size_t Count() const noexcept { return _terrains.size(); }
		/**
		* 常駐中の実体 1 ノードの WorldData u8 層を上書きする(TerrainRenderResource::UploadWorldDataLayer)。
		* resource はこのシステムが所有する実体(Resolve/Find の戻り値)。所有外・retire 済みは false。
		*/
		bool UploadWorldDataLayer(const TerrainRenderResource& resource, uint32_t nodeIndex, uint32_t slot, Span<const uint8_t> data);

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialSystem& _materials;
		std::unordered_map<RenderAssetKey, std::unique_ptr<TerrainRenderResource>, RenderAssetKeyHash> _terrains{};
		std::vector<std::unique_ptr<TerrainRenderResource>> _retired{};
		struct ListenerEntry final
		{
			uint32_t token{ 0 };
			RetireListener listener{};
		};
		std::vector<ListenerEntry> _retireListeners{};
		uint32_t _nextListenerToken{ 1 };
	};
}
