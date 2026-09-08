#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h

	/** 所有するテクスチャ GPU 実体(RHI テクスチャ + bindless SRV)。 */
	struct RenderTexture final
	{
		rhi::TextureHandle texture{};
		uint32_t srvIndex{ rhi::InvalidBindlessIndex };
	};

	/**
	* テクスチャの **renderer 側ランタイム所有者**(プロセスで 1 個。RenderSystem 配下)。
	* Engine の Res* は純 CPU データのままで GPU 状態を一切持たず、GPU 実体はここが identity+世代
	* キーで所有し**全シーンが共有**する(per-scene キャッシュではない=シーン間の VRAM 重複と
	* eviction 競合が構造的に無い)。UE の FTextureResource / O3DE の runtime image system と同じ位置。
	*
	* hot-reload: 新世代リソースは新キーで自然に別実体になる。旧世代は Invalidate(reload 経路)で
	* retire → DrainRetired(フレーム末)で実破棄(in-flight は RHI の遅延破棄が守る)。
	* Engine 型は受けない(Desc 渡し)= Renderer→Engine 依存を作らない。
	*/
	class ZNRENDERER_API RenderTextureSystem final
	{
	public:
		RenderTextureSystem(rhi::Device& device, GpuUploadManager& uploads);
		~RenderTextureSystem();

		RenderTextureSystem(const RenderTextureSystem&) = delete;
		RenderTextureSystem& operator=(const RenderTextureSystem&) = delete;

		struct Desc final
		{
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t mipCount{ 1 };         // pixels = mip 0..mipCount-1 の密パック連結(BC は 4 未満も 1 ブロック)
			rhi::TextureFormat format{ rhi::TextureFormat::R8G8B8A8_Unorm };
			bool srgb{ false };
			Span<const std::byte> pixels{}; // 空 = 未常駐なら解決不可(Invalid を返す)
		};

		struct CubeDesc final
		{
			uint32_t faceSize{ 0 };
			uint32_t mipCount{ 1 };
			rhi::TextureFormat format{ rhi::TextureFormat::R16G16B16A16_Float };
			Span<const std::byte> pixels{}; // face-major(+X..-Z 外側 × mip 内側)
		};

		/**
		* 常駐化して bindless SRV を返す(失敗/ピクセル無しは InvalidBindlessIndex)。
		* 常駐済みキーは既存 SRV を返すだけ(アップロードなし)。
		*/
		[[nodiscard]] uint32_t Resolve(const RenderAssetKey& key, const Desc& desc);

		/** キューブ版(6-slice + TextureCube ビュー SRV)。 */
		[[nodiscard]] uint32_t ResolveCube(const RenderAssetKey& key, const CubeDesc& desc);

		/** 指定 identity の全世代を retire する(reload の即時回収。新世代は次の Resolve で常駐)。 */
		void Invalidate(const Guid& id);

		/** retire 済みの実破棄(フレーム末に 1 回。複数回/複数呼び出し元でも安全)。 */
		void DrainRetired();

		[[nodiscard]] size_t Count() const noexcept { return _textures.size(); }

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		std::unordered_map<RenderAssetKey, RenderTexture, RenderAssetKeyHash> _textures{};
		std::vector<RenderTexture> _retired{};
	};
}
