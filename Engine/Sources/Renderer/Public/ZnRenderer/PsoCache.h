#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <unordered_map>

namespace zen
{
	/**
	* パス PSO の共有キャッシュ(RenderSystem 所有・device 寿命で1個)。
	*
	* キーは記述の内容ハッシュ(シェーダ bytecode 内容 + レンダーステート。debugName は除外)。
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
		/** 128bit 内容ハッシュ(FNV-1a 64 ×2 シード。衝突は実用上無視できる)。 */
		struct Key final
		{
			uint64_t lo{ 0 };
			uint64_t hi{ 0 };
			[[nodiscard]] bool operator==(const Key&) const = default;
		};
		struct KeyHash final
		{
			[[nodiscard]] size_t operator()(const Key& key) const noexcept
			{
				return static_cast<size_t>(key.lo ^ (key.hi * 0x9E3779B97F4A7C15ull));
			}
		};

		rhi::Device& _device;
		std::unordered_map<Key, rhi::PipelineHandle, KeyHash> _pipelines{};
	};
}
