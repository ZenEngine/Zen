#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>

namespace zen
{
	class MeshletScene;
	class PsoCache;
	class RenderGraph;
	class ShaderLibrary;
	class ViewState;

	/** 判定の入力(今フレームの Hi-Z と、それを描いたビュー)。 */
	struct MeshletInstanceVisibilityInputs final
	{
		RGTextureHandle hzb{};       // 今フレームの深度から作った Hi-Z(reverse-Z・Min 縮小)。無効 = パスを積まない
		uint32_t hzbWidth{ 0 };
		uint32_t hzbHeight{ 0 };
		uint32_t hzbMipCount{ 0 };
		uint32_t probeFlags{ 0 };    // 判定の粗さの閾値と bit(カリングの occlusionMinHzbTexels と同じ形)
		Matrix44f viewProj{};        // 今フレームのジッタなしの行列
	};

	/**
	* インスタンスごとの可視ビット(主ビュー)。インスタンスの箱(ローカルの AABB を行列で置いたもの。スキンは境界球を包む立方体)を
	* 今フレームの Hi-Z に当て、「箱が隠れているインスタンス」のビット列を GPU で作り、MaxFramesInFlight フレーム遅れで読み戻して
	* ViewState へ展開する(ViewState::instanceVisibility。ビューごと = 分割ビューで混ざらない)。
	*
	* 使い手はテクスチャストリーミングの見積もり: 視錐台の内側でも、箱が隠れているインスタンスの要求を視錐台の外と同じ倍率で粗くする
	* (r.Streaming.HiddenScale。VideoMemoryBudget.md §8.5)。r.Streaming.OcclusionHidden 0 で積まない。
	* 判定しない(= 見えている扱い)もの: 箱の全部が画面の外・カメラの後ろへ回る隅がある・Hi-Z が粗すぎる。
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
		* 結果が無いフレームは何もしない(展開済みのビットは残る)。古さは使う側が resolvedFrame で見る(ViewportRenderer。この関数は
		* VisBuffer 経路を通らないフレームでは呼ばれないので、ここでは捨てられない)。
		*/
		void Resolve(const MeshletScene& scene, ViewState& state, uint64_t frameIndex) const;

		/** 可視ビットを作って読み戻しへ写すパスを積む(今フレームの Hi-Z を書いた後)。 */
		void AddPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletInstanceVisibilityInputs& inputs, ViewState& state,
			uint64_t frameIndex);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _markPipeline{};
	};
}
