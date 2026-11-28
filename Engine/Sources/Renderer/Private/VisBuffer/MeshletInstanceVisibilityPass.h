#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class MeshletScene;
	class PsoCache;
	class RenderGraph;
	class ShaderLibrary;
	class ViewState;
	struct MeshletCullOutputs;

	/**
	* インスタンスごとの可視ビット(主ビュー)。カリング結果の可視リスト(相 1 + 相 2 = 視錐台・LOD・遮蔽を通って実際に描かれるクラスタ)から
	* 「クラスタが 1 つでも描かれたインスタンス」のビット列を GPU で作り、MaxFramesInFlight フレーム遅れで読み戻して ViewState へ展開する
	* (ViewState::instanceVisibility。ビューごと = 分割ビューで混ざらない)。
	*
	* 使い手はテクスチャストリーミングの見積もり: 視錐台の内側でも、描かれなかった(= 他の物に隠れている)インスタンスの要求を
	* 視錐台の外と同じ倍率で粗くする(r.Streaming.HiddenScale。VideoMemoryBudget.md §8.5)。r.Streaming.OcclusionHidden 0 で積まない。
	*
	* 遅れ: 見えるようになってから数フレームは「隠れている」扱いのまま(粗くするだけで、要求は残る)。スロットの使い回し: 読み戻しの間に
	* 解放されて別のインスタンスへ渡ったスロットは、数フレームだけ前の持ち主のビットを読む(同じく 1 段のずれで済む)。
	*/
	class ZNRENDERER_API MeshletInstanceVisibilityPass final
	{
	public:
		MeshletInstanceVisibilityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);

		/**
		* MaxFramesInFlight 前に写した結果を state.instanceVisibility へ展開する(フレームごと・AddPasses より前に 1 回)。
		* 結果が無いフレームが続いたら(VisBuffer 経路を通らない・無効にした)、展開済みのビットを捨てる(= 全部見えている扱い)。
		*/
		void Resolve(const MeshletScene& scene, ViewState& state, uint64_t frameIndex) const;

		/** 可視ビットを作って読み戻しへ写すパスを積む(カリングの出力が決まった後)。 */
		void AddPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull, ViewState& state, uint64_t frameIndex);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _markPipeline{};
	};
}
