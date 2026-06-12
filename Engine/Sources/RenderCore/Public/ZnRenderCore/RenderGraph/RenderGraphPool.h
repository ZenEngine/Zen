#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <vector>

namespace zen
{
	/**
	* RenderGraphのトランジェントリソース用の永続プール。
	* フレームを跨いで生存し、Descが一致する物理リソースを再利用する。
	* 一定フレーム使われなかったエントリは破棄される。
	*
	* @TODO: RHIにPlacedリソース+サブアロケータが入ったら、Descマッチングではなく
	*        メモリエイリアシング(同一ヒープの時分割)に置き換える。
	*/
	class RenderGraphResourcePool final
	{
	public:
		explicit RenderGraphResourcePool(rhi::Device& device);
		~RenderGraphResourcePool();

		RenderGraphResourcePool(const RenderGraphResourcePool&) = delete;
		RenderGraphResourcePool& operator=(const RenderGraphResourcePool&) = delete;

		struct AcquiredTexture final
		{
			rhi::TextureHandle handle{};
			/** プール返却時点でのアクセス状態。再利用側はここからバリアを張る。 */
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
		};

		struct AcquiredBuffer final
		{
			rhi::BufferHandle handle{};
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
		};

		[[nodiscard]] AcquiredTexture AcquireTexture(const rhi::TextureDesc& desc, const char* name);
		void ReleaseTexture(rhi::TextureHandle handle, rhi::PipelineAccess lastAccess);

		[[nodiscard]] AcquiredBuffer AcquireBuffer(const rhi::BufferDesc& desc, const char* name);
		void ReleaseBuffer(rhi::BufferHandle handle, rhi::PipelineAccess lastAccess);

		/** フレーム終わりに呼ぶ。未使用エントリのエージングと破棄を行う。 */
		void EndFrame();

	private:
		static constexpr uint32_t FramesUntilEviction{ 16 };

		struct TextureEntry final
		{
			rhi::TextureDesc desc{};
			rhi::TextureHandle handle{};
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
			uint32_t framesSinceUse{ 0 };
			bool inUse{ false };
		};

		struct BufferEntry final
		{
			rhi::BufferDesc desc{};
			rhi::BufferHandle handle{};
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
			uint32_t framesSinceUse{ 0 };
			bool inUse{ false };
		};

		rhi::Device& _device;
		std::vector<TextureEntry> _textures{};
		std::vector<BufferEntry> _buffers{};
	};
}
