#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class HzbPass;
	class MeshletCullPass;
	class MeshletStats;
	class RenderGraph;
	class ViewportHistory;
	class VisBufferPass;
	class VisBufferSwRasterPass;
	class VisBufferResolvePass;
	struct MeshletCullOutputs;
	struct MeshletCullViewParams;
	struct GBufferOutput;

	/**
	* G-Buffer 生成(BeforeGBuffer): VisBuffer 経路(メッシュレット GPU カリング → ラスタ → マテリアルリゾルブ、
	* 二相オクルージョン)またはレガシー直描き。成果 = frame.gbuffer / visBufferTexture / meshletCull(Internal)。
	*/
	class GBufferNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"GBuffer")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit GBufferNode(const RenderPipelineBuildContext& context);
		~GBufferNode() override;

		void BuildGraph(RenderFrame& ctx) override;

		[[nodiscard]] HzbPass& Hzb() noexcept { return *_hzbPass; }
		[[nodiscard]] MeshletCullPass& MeshletCull() noexcept { return *_meshletCullPass; }
		/** 描画量の計数(stats.Meshlet。影の CSM も同じものへ数える)。 */
		[[nodiscard]] MeshletStats& Stats() noexcept { return *_meshletStats; }

	private:
		/** occlusion 判定の集計(256B)を readback して 1 行ログする(occlusionDebug 時のみ)。 */
		void AddOcclusionProbeReadback(RenderGraph& graph, const MeshletCullOutputs& cullOutputs, ViewportHistory& state);
		/** 明示要求された Lit フレームだけを変換せず読み戻す診断。通常描画では何も確保しない。 */
		void AddRawDump(RenderFrame& ctx, const GBufferOutput& gbuffer, RGTextureHandle visBuffer,
			const MeshletCullOutputs& cull, const MeshletCullViewParams* cullView);
		void ConsumeRawDump(uint64_t frameIndex);
		struct RawDumpState;

	private:
		rhi::Device& _device;
		std::unique_ptr<HzbPass> _hzbPass;                             // 深度ピラミッド(Hi-Z 可視化 + 履歴 Hi-Z 生成)
		std::unique_ptr<MeshletCullPass> _meshletCullPass;             // VisBuffer: GPU カリング(LOD 選択込み)
		std::unique_ptr<VisBufferPass> _visBufferPass;                 // VisBuffer: HW ラスタ(R32_UINT + 深度)
		std::unique_ptr<VisBufferSwRasterPass> _visBufferSwRasterPass; // VisBuffer: SW ラスタ(要 Int64Atomics。未対応 = null)
		std::unique_ptr<VisBufferResolvePass> _visBufferResolvePass;   // VisBuffer: マテリアルリゾルブ(G-Buffer 書き)
		std::unique_ptr<MeshletStats> _meshletStats;                   // 描画量の計数(stats.Meshlet。0 なら何も積まない)
		std::unique_ptr<RawDumpState> _rawDump;
	};
}
