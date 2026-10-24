#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/PipelineDescHash.h>
#include <unordered_map>

namespace zen
{
	/**
	* パス PSO の共有キャッシュ(RenderSystem 所有・device 寿命で1個)。
	*
	* キーは記述の内容ハッシュ(rhi::PipelineDescHash。シェーダ bytecode 内容 + レンダーステート。debugName は除外。
	* RHI の PipelineLibrary と同じ関数)。
	* **同一記述の PSO は 1 個を共有する** —— パスは ctor で GetOrCreate を呼ぶだけでよく、
	* 破棄はキャッシュがまとめて行う(パス側の DestroyPipeline は不要)。将来パイプラインを
	* view ごとにインスタンス化しても、PSO 実体はここで 1 個に畳まれる。
	*
	* 返り値がハンドルなのは非同期コンパイル導入の布石(未完了ハンドルを許す API 形状を維持する)。
	* エントリはセッション中保持する(上限管理/LRU は将来の仕事)。
	* **device 破棄より前に破棄すること**(RenderSystem の宣言順で保証)。
	*/
	class ZNRENDERER_API PsoCache final
	{
	public:
		explicit PsoCache(rhi::Device& device);
		~PsoCache(); // 全 PSO 破棄

		PsoCache(const PsoCache&) = delete;
		PsoCache& operator=(const PsoCache&) = delete;

		[[nodiscard]] rhi::PipelineHandle GetOrCreate(const rhi::GraphicsPipelineDesc& desc);
		[[nodiscard]] rhi::PipelineHandle GetOrCreate(const rhi::MeshPipelineDesc& desc);
		[[nodiscard]] rhi::PipelineHandle GetOrCreate(const rhi::ComputePipelineDesc& desc);

		/** キャッシュ済み PSO 数(テスト/統計用)。 */
		[[nodiscard]] size_t Count() const noexcept { return _pipelines.size(); }

	private:
		rhi::Device& _device;
		std::unordered_map<rhi::PipelineDescHash, rhi::PipelineHandle, rhi::PipelineDescHash::Hasher> _pipelines{};
	};
}
