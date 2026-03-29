#pragma once
#include "FrameGraphTexture2D.h"
#include "RenderPassContext.h"
#include <fg/FrameGraph.hpp>

namespace zen
{
	/**
	* FrameGraph をラップしたレンダーグラフクラス。
	*
	* 使用例:
	* @code
	* RenderGraph rg;
	* FrameGraphResource backBuffer = rg.ImportTexture2D("BackBuffer", desc, texture);
	*
	* struct ClearPassData { FrameGraphResource output; };
	* rg.AddPass<ClearPassData>(
	*     "ClearPass",
	*     [&](FrameGraph::Builder& builder, ClearPassData& data) {
	*         data.output = builder.write(backBuffer);
	*         builder.setSideEffect();
	*     },
	*     [](const ClearPassData& data, FrameGraphPassResources& resources, void* ctx) {
	*         auto* passCtx = static_cast<RenderPassContext*>(ctx);
	*         auto& tex = resources.get<FrameGraphTexture2D>(data.output);
	*         passCtx->commandList->TransitionBarrier(tex.texture, ResourceState::Present, ResourceState::RenderTarget);
	*         passCtx->commandList->ClearRenderTarget(tex.texture, 0.0f, 0.0f, 0.5f, 1.0f);
	*         passCtx->commandList->TransitionBarrier(tex.texture, ResourceState::RenderTarget, ResourceState::Present);
	*     });
	*
	* rg.Compile();
	* RenderPassContext ctx{ commandList };
	* rg.Execute(&ctx);
	* @endcode
	*/
	class RenderGraph final
	{
	 public:
		RenderGraph() = default;
		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		/**
		* 既存のテクスチャリソースを FrameGraph に登録します。
		* スワップチェーンのバックバッファなど外部リソースを参照する場合に使用します。
		*/
		[[nodiscard]] FrameGraphResource ImportTexture2D(
			const char* name,
			const FrameGraphTexture2D::Desc& desc,
			ITexture* texture);

		/**
		* コールバックパスを追加します。
		* @param name   パスの名前
		* @param setup  設定フェーズのコールバック (FrameGraph::Builder&, Data&) -> void
		* @param exec   実行フェーズのコールバック (const Data&, FrameGraphPassResources&, void*) -> void
		*/
		template<typename Data = FrameGraph::NoData, typename Setup, typename Execute>
		const Data& AddPass(const char* name, Setup&& setup, Execute&& exec)
		{
			return _frameGraph.addCallbackPass<Data>(name, std::forward<Setup>(setup), std::forward<Execute>(exec));
		}

		/// 未使用パスとリソースをカリングします。
		void Compile();

		/**
		* すべてのパスを実行します。
		* @param context RenderPassContext* として渡され、execute ラムダ内でキャストして使用します。
		*/
		void Execute(RenderPassContext* context);

	private:
		FrameGraph _frameGraph;
	};
}
