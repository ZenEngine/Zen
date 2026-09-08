#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <cstdint>

namespace zen
{
	class MeshletScene;
	class RenderGraph;
	class RenderPipeline;
	class RenderScene;
	class RenderView;
	class RenderViewState;

	/**
	* scene 単位の準備(PrepareScene)の**文脈**。view を持たない = view 依存の処理をここに書けない(型で防ぐ)。
	* frameIndex は device のフレーム番号(エンジン全体で 1 つ)。feature の「同一 frameIndex の再呼び出しは no-op」契約に渡す。
	*/
	struct RenderScenePrepareContext final
	{
		RenderPipeline& pipeline;
		RenderGraph& graph;
		const RenderScene& scene;
		const uint64_t frameIndex;
	};

	/**
	* 1 view の描画 1 回ぶんの**文脈**(寿命 = RenderPipeline::Render 1 回)。
	* 固定情報(graph/scene/view/state/分岐/フレーム番号)と、ノード間の成果(<see cref="RenderPipelineProductStore"/>)から成る。
	* 成果は型付きタグで Read/TryRead/Write する(旧 FrameContext の可変フィールド群と Blackboard の二重管理を廃止)。
	* 誰が何を書くかは各ノードの Describe が唯一の真実で、compile(RenderPipelinePlan)が検証し、
	* 実行時は Requires/Modifies の成果が揃っていないノードを core が飛ばす(fallback)。宣言に無いアクセスは
	* ストアが違反として検出する(RenderPipeline::DeclarationViolations)。
	*/
	struct ZNRENDERER_API RenderPipelineContext final
	{
		RenderPipelineContext(RenderPipeline& pipeline, RenderPipelineProductStore& products, RenderGraph& graph,
			const RenderScene* scene, RenderView& view, RenderViewState& state, RenderBranch branch, uint64_t frameIndex);

		RenderPipelineContext(const RenderPipelineContext&) = delete;
		RenderPipelineContext& operator=(const RenderPipelineContext&) = delete;

		RenderPipeline& pipeline;         // Capability<C>() / FindNode<T>() で他ノードへアクセスする口
		RenderGraph& graph;
		const RenderScene* const scene;   // null = 空シーン(クリアのみ)
		RenderView& view;
		RenderViewState& state;           // view(ViewportId)対応のテンポラル状態(RenderSystem 所有)
		MeshletScene* const meshletScene; // シーン寿命(RenderScene 所有)。null = scene 無し
		const uint32_t width;             // 内部(レンダー)解像度 = view.Width()。シーンを描く全パスはこれで確保する
		const uint32_t height;
		const uint32_t outputWidth;       // 出力解像度 = view.OutputWidth()。Output 段(LDR/オーバーレイ)はこれで確保する
		const uint32_t outputHeight;
		const RenderBranch branch;        // core が view の表示モードから選んだ実行分岐
		const uint64_t frameIndex;        // device のフレーム番号(scene 共有 feature の「1 フレーム 1 回」契約に渡す。view.FrameIndex() は viewport ローカル)
		RGTextureHandle viewportColor{};  // HDR シーンカラー(ライティングの出力先。core が生成)

		/** ノード間の成果(型付き。実行状態(RenderPipelineExecution)所有の固定 slot ストア。値の寿命は Render 1 回)。 */
		RenderPipelineProductStore& products;

		//--- 便宜転送 ---
		template<class Tag> [[nodiscard]] bool Has() const noexcept { return products.Has<Tag>(); }
		template<class Tag> [[nodiscard]] const typename Tag::Type& Read() const { return products.Read<Tag>(); }
		template<class Tag> [[nodiscard]] const typename Tag::Type* TryRead() const noexcept { return products.TryRead<Tag>(); }
		template<class Tag> [[nodiscard]] typename Tag::Type* TryMutable() noexcept { return products.TryMutable<Tag>(); }
		template<class Tag> typename Tag::Type& Write(const typename Tag::Type& value) { return products.Write<Tag>(value); }
	};
}
